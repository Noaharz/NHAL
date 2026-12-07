/*
 * fs.nworld – plattformunabhängig über fs.async_read (Lesen) und fs.file
 * (Schreiben). Format und Regeln: include/nhal/features/fs/nworld.h.
 *
 * Lesen ist eine kleine Zustandsmaschine (Kopf laden → Index laden →
 * bereit), die status() vorantreibt; so blockiert nichts, auch nicht im Web
 * bei URLs. Jeder read() merkt sich Prüfsumme, Größe und Ziel, damit result()
 * die Daten prüfen kann.
 */
#include "nhal/features/fs/nworld.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#define HEAD 40u
#define ENTRY 32u
#define ALIGN 16u
#define NO_NAME 0xFFFFFFFFu
#define MAX_INDEX (1ull << 30) /* 1 GiB Index ist schon absurd groß */
#define MAX_NAME 4096u

static const nhal_allocator* g_alloc;
static uint32_t g_crc[256];

/* ── Hilfen ────────────────────────────────────────────────────────────── */

static uint32_t crc32c(uint32_t crc, const void* data, size_t size) {
    const uint8_t* p = (const uint8_t*)data;
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = g_crc[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

static uint64_t fnv1a(const char* name) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const unsigned char* p = (const unsigned char*)name; p && *p; ++p) {
        h ^= *p;
        h *= 0x100000001b3ull;
    }
    return h;
}

static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t rd64(const uint8_t* p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
static void wr64(uint8_t* p, uint64_t v) {
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static void* alloc(size_t size) { return size ? g_alloc->alloc(g_alloc->user, size, 16) : NULL; }
static void release(void* p, size_t size) {
    if (p) g_alloc->free(g_alloc->user, p, size);
}

static nhal_status bad(nhal_code code, const char* why) { return nhal_status_error(code, why); }

/* ── Lesen ─────────────────────────────────────────────────────────────── */

typedef enum { LOAD_HEAD, LOAD_INDEX, READY, FAILED } stage;

typedef struct pending {
    nhal_fs_request req;
    uint64_t size;
    uint32_t crc;
    const void* dst;
    struct pending* next;
} pending;

struct nhal_nworld {
    const nhal_fs_async_read_v2* r;
    char* path;
    size_t path_bytes;
    stage st;
    nhal_code err;
    const char* reason;
    nhal_fs_request req; /* Kopf oder Index */
    uint8_t head[HEAD];
    uint64_t index_offset;
    uint8_t* index;
    size_t index_size;
    uint32_t count, index_crc;
    const char* names;
    size_t names_size;
    pending* pend;
};

static void fail(nhal_nworld* w, nhal_code code, const char* why) {
    w->st = FAILED;
    w->err = code;
    w->reason = why;
}

static const uint8_t* entry_bytes(const nhal_nworld* w, uint32_t i) { return w->index + (size_t)i * ENTRY; }

static void fill_entry(const nhal_nworld* w, uint32_t i, nhal_nworld_entry* out) {
    const uint8_t* e = entry_bytes(w, i);
    out->key = rd64(e);
    out->offset = rd64(e + 8);
    out->size = rd64(e + 16);
    out->crc32c = rd32(e + 24);
    const uint32_t name = rd32(e + 28);
    out->name = name == NO_NAME ? NULL : w->names + name;
}

static void parse_head(nhal_nworld* w, size_t bytes) {
    const uint8_t* h = w->head;
    if (bytes < HEAD || memcmp(h, "NWLD", 4) != 0) {
        fail(w, NHAL_ERR_INVALID_ARGUMENT, "Keine .nworld-Datei");
        return;
    }
    if ((rd32(h + 4) & 0xFFFFu) != 1u) {
        fail(w, NHAL_ERR_UNSUPPORTED, "Unbekannte .nworld-Version");
        return;
    }
    if ((rd32(h + 4) >> 16) != HEAD) {
        fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Kopfgröße ungültig");
        return;
    }
    if (crc32c(0, h, 32) != rd32(h + 32)) {
        fail(w, NHAL_ERR_IO, ".nworld: Prüfsumme des Kopfs falsch");
        return;
    }
    w->count = rd32(h + 8);
    w->index_crc = rd32(h + 12);
    w->index_offset = rd64(h + 16);
    const uint64_t size = rd64(h + 24);
    if (w->index_offset < HEAD || size > MAX_INDEX || size < (uint64_t)w->count * ENTRY || size > SIZE_MAX) {
        fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Index-Angaben ungültig");
        return;
    }
    w->index_size = (size_t)size;
}

static void parse_index(nhal_nworld* w) {
    if (crc32c(0, w->index, w->index_size) != w->index_crc) {
        fail(w, NHAL_ERR_IO, ".nworld: Prüfsumme des Index falsch");
        return;
    }
    w->names = (const char*)w->index + (size_t)w->count * ENTRY;
    w->names_size = w->index_size - (size_t)w->count * ENTRY;
    if (w->names_size && w->names[w->names_size - 1] != '\0') {
        fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Namensblock nicht abgeschlossen");
        return;
    }
    for (uint32_t i = 0; i < w->count; ++i) {
        const uint8_t* e = entry_bytes(w, i);
        const uint64_t off = rd64(e + 8), size = rd64(e + 16);
        const uint32_t name = rd32(e + 28);
        if (i && rd64(e) <= rd64(e - ENTRY)) {
            fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Schlüssel nicht aufsteigend");
            return;
        }
        if (off < HEAD || off > w->index_offset || size > w->index_offset - off) {
            fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Teil liegt außerhalb der Daten");
            return;
        }
        if (name != NO_NAME && name >= w->names_size) {
            fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Name außerhalb");
            return;
        }
    }
    w->st = READY;
}

static nhal_status world_status(nhal_nworld* w) {
    if (!w) return bad(NHAL_ERR_INVALID_ARGUMENT, "world ist NULL");
    for (;;) {
        if (w->st == READY) return nhal_status_ok();
        if (w->st == FAILED) return bad(w->err, w->reason);
        size_t bytes = 0;
        const nhal_status s = w->r->result(w->req, &bytes);
        if (s.code == NHAL_ERR_BUSY) return s;
        w->req = 0;
        if (s.code) {
            fail(w, s.code, s.code == NHAL_ERR_NOT_FOUND ? ".nworld-Datei nicht gefunden" : ".nworld: Lesen fehlgeschlagen");
            continue;
        }
        if (w->st == LOAD_HEAD) {
            parse_head(w, bytes);
            if (w->st == FAILED) continue;
            if (!w->index_size) {
                w->st = READY;
                continue;
            }
            w->index = (uint8_t*)alloc(w->index_size);
            if (!w->index) {
                fail(w, NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den .nworld-Index");
                continue;
            }
            const nhal_status sub = w->r->submit(w->path, w->index_offset, w->index_size, w->index, NULL, NULL, &w->req);
            if (sub.code) fail(w, sub.code, ".nworld: Index-Lesen nicht möglich");
            else w->st = LOAD_INDEX;
            continue;
        }
        if (bytes != w->index_size) fail(w, NHAL_ERR_INVALID_ARGUMENT, ".nworld: Index abgeschnitten");
        else parse_index(w);
    }
}

/* Auftrag loswerden: abbrechen, sonst abwarten und abholen. */
static void drop_request(const nhal_fs_async_read_v2* r, nhal_fs_request req) {
    if (!req) return;
    if (r->struct_size >= offsetof(nhal_fs_async_read_v2, cancel) + sizeof r->cancel && r->cancel(req).code == NHAL_OK)
        return;
    size_t bytes = 0;
    while (r->result(req, &bytes).code == NHAL_ERR_BUSY) r->wait(req, NHAL_FS_WAIT_FOREVER);
}

static void world_close(nhal_nworld* w) {
    if (!w) return;
    drop_request(w->r, w->req);
    while (w->pend) {
        pending* p = w->pend;
        w->pend = p->next;
        drop_request(w->r, p->req);
        release(p, sizeof *p);
    }
    release(w->index, w->index_size);
    release(w->path, w->path_bytes);
    release(w, sizeof *w);
}

static nhal_status world_open(const nhal_fs_async_read_v2* r, const char* path, nhal_nworld** out) {
    if (!out) return bad(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!r || !path || !*path) return bad(NHAL_ERR_INVALID_ARGUMENT, "reader oder path fehlt");
    if (r->struct_size < offsetof(nhal_fs_async_read_v2, result) + sizeof r->result)
        return bad(NHAL_ERR_INVALID_ARGUMENT, "fs.async_read Version 2 nötig");
    nhal_nworld* w = (nhal_nworld*)alloc(sizeof *w);
    if (!w) return bad(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für .nworld");
    memset(w, 0, sizeof *w);
    w->r = r;
    w->path_bytes = strlen(path) + 1u;
    w->path = (char*)alloc(w->path_bytes);
    if (!w->path) {
        release(w, sizeof *w);
        return bad(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für .nworld");
    }
    memcpy(w->path, path, w->path_bytes);
    const nhal_status s = r->submit(w->path, 0, HEAD, w->head, NULL, NULL, &w->req);
    if (s.code) {
        world_close(w);
        return s;
    }
    w->st = LOAD_HEAD;
    *out = w;
    return nhal_status_ok();
}

static uint32_t world_count(const nhal_nworld* w) { return w && w->st == READY ? w->count : 0u; }

static nhal_status ready(const nhal_nworld* w) {
    if (!w) return bad(NHAL_ERR_INVALID_ARGUMENT, "world ist NULL");
    if (w->st == FAILED) return bad(w->err, w->reason);
    if (w->st != READY) return bad(NHAL_ERR_BUSY, ".nworld lädt noch (status)");
    return nhal_status_ok();
}

static nhal_status world_entry_at(const nhal_nworld* w, uint32_t i, nhal_nworld_entry* out) {
    const nhal_status s = ready(w);
    if (s.code) return s;
    if (!out || i >= w->count) return bad(NHAL_ERR_INVALID_ARGUMENT, "index außerhalb oder out ist NULL");
    fill_entry(w, i, out);
    return nhal_status_ok();
}

static nhal_status world_find(const nhal_nworld* w, uint64_t key, nhal_nworld_entry* out) {
    const nhal_status s = ready(w);
    if (s.code) return s;
    uint32_t lo = 0, hi = w->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const uint64_t k = rd64(entry_bytes(w, mid));
        if (k < key) lo = mid + 1u;
        else if (k > key) hi = mid;
        else {
            if (out) fill_entry(w, mid, out);
            return nhal_status_ok();
        }
    }
    return bad(NHAL_ERR_NOT_FOUND, "Schlüssel nicht in der .nworld-Datei");
}

static nhal_status world_read(nhal_nworld* w, uint64_t key, void* dst, size_t capacity, nhal_fs_request* out) {
    if (out) *out = 0;
    if (!out || (!dst && capacity)) return bad(NHAL_ERR_INVALID_ARGUMENT, "dst oder out fehlt");
    nhal_nworld_entry e;
    nhal_status s = world_find(w, key, &e);
    if (s.code) return s;
    if (e.size > capacity) return bad(NHAL_ERR_INVALID_ARGUMENT, "capacity kleiner als der Teil");
    pending* p = (pending*)alloc(sizeof *p);
    if (!p) return bad(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Auftrag");
    memset(p, 0, sizeof *p);
    p->size = e.size;
    p->crc = e.crc32c;
    p->dst = dst;
    static uint8_t empty;
    s = w->r->submit(w->path, e.offset, (size_t)e.size, e.size ? dst : &empty, NULL, NULL, &p->req);
    if (s.code) {
        release(p, sizeof *p);
        return s;
    }
    p->next = w->pend;
    w->pend = p;
    *out = p->req;
    return nhal_status_ok();
}

static nhal_status world_result(nhal_nworld* w, nhal_fs_request req, size_t* bytes) {
    if (bytes) *bytes = 0;
    if (!w || !req) return bad(NHAL_ERR_INVALID_ARGUMENT, "world oder request fehlt");
    pending** link = &w->pend;
    while (*link && (*link)->req != req) link = &(*link)->next;
    if (!*link) return bad(NHAL_ERR_NOT_FOUND, "Unbekannter Auftrag");
    pending* p = *link;
    size_t got = 0;
    nhal_status s = w->r->result(req, &got);
    if (s.code == NHAL_ERR_BUSY) return s;
    *link = p->next;
    if (!s.code) {
        if (got != p->size) s = bad(NHAL_ERR_IO, ".nworld: Teil abgeschnitten (Datei kürzer als der Index)");
        else if (crc32c(0, p->dst, got) != p->crc) s = bad(NHAL_ERR_IO, ".nworld: Prüfsumme des Teils falsch");
    }
    if (bytes) *bytes = got;
    release(p, sizeof *p);
    return s;
}

/* ── Schreiben ─────────────────────────────────────────────────────────── */

typedef struct wentry {
    uint64_t key, offset, size;
    uint32_t crc, name;
} wentry;

struct nhal_nworld_writer {
    const nhal_fs_file_v1* f;
    nhal_file* file;
    uint64_t pos;
    wentry* e;
    size_t n, cap;
    char* names;
    size_t names_len, names_cap;
    nhal_status err; /* erster Fehler bleibt */
};

static bool grow(void** p, size_t* cap, size_t need, size_t item) {
    if (need <= *cap) return true;
    size_t c = *cap ? *cap * 2u : 64u;
    while (c < need) c *= 2u;
    void* q = alloc(c * item);
    if (!q) return false;
    if (*p) {
        memcpy(q, *p, *cap * item);
        release(*p, *cap * item);
    }
    *p = q;
    *cap = c;
    return true;
}

static void writer_free(nhal_nworld_writer* w) {
    if (w->file) w->f->close(w->file);
    release(w->e, w->cap * sizeof *w->e);
    release(w->names, w->names_cap);
    release(w, sizeof *w);
}

static nhal_status put(nhal_nworld_writer* w, const void* data, size_t size) {
    if (w->err.code) return w->err;
    if (size) {
        const nhal_status s = w->f->write(w->file, data, size);
        if (s.code) w->err = s;
        else w->pos += size;
    }
    return w->err;
}

static nhal_status pad(nhal_nworld_writer* w) {
    static const uint8_t zero[ALIGN] = { 0 };
    return put(w, zero, (size_t)((ALIGN - w->pos % ALIGN) % ALIGN));
}

static nhal_status writer_create(const nhal_fs_file_v1* f, const char* path, nhal_nworld_writer** out) {
    if (!out) return bad(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!f || !path || !*path) return bad(NHAL_ERR_INVALID_ARGUMENT, "files oder path fehlt");
    nhal_nworld_writer* w = (nhal_nworld_writer*)alloc(sizeof *w);
    if (!w) return bad(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Schreiber");
    memset(w, 0, sizeof *w);
    w->f = f;
    nhal_status s = f->open(path, NHAL_FILE_WRITE | NHAL_FILE_CREATE | NHAL_FILE_TRUNCATE, &w->file);
    if (s.code) {
        w->file = NULL;
        writer_free(w);
        return s;
    }
    static const uint8_t head[HEAD] = { 0 }; /* Platzhalter, finish() schreibt den echten Kopf */
    s = put(w, head, HEAD);
    if (s.code) {
        writer_free(w);
        return s;
    }
    *out = w;
    return nhal_status_ok();
}

static nhal_status writer_add(nhal_nworld_writer* w, const char* name, uint64_t key, const void* data, size_t size) {
    if (!w || (!data && size)) return bad(NHAL_ERR_INVALID_ARGUMENT, "writer oder data fehlt");
    if (!key && name) key = fnv1a(name);
    if (!key) return bad(NHAL_ERR_INVALID_ARGUMENT, "Schlüssel 0 (ohne Namen) ist nicht erlaubt");
    const size_t name_len = name ? strlen(name) : 0u;
    if (name && (!name_len || name_len >= MAX_NAME)) return bad(NHAL_ERR_INVALID_ARGUMENT, "Name leer oder zu lang");
    if (w->err.code) return w->err;
    if (!grow((void**)&w->e, &w->cap, w->n + 1u, sizeof *w->e) ||
        (name && !grow((void**)&w->names, &w->names_cap, w->names_len + name_len + 1u, 1u)))
        return bad(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Index");
    nhal_status s = pad(w);
    if (s.code) return s;
    wentry* e = &w->e[w->n];
    e->key = key;
    e->offset = w->pos;
    e->size = size;
    e->crc = crc32c(0, data, size);
    e->name = NO_NAME;
    s = put(w, data, size);
    if (s.code) return s;
    if (name) {
        e->name = (uint32_t)w->names_len;
        memcpy(w->names + w->names_len, name, name_len + 1u);
        w->names_len += name_len + 1u;
    }
    ++w->n;
    return nhal_status_ok();
}

/* Heapsort nach Schlüssel (ohne libc, ohne Rekursion). */
static void sift(wentry* a, size_t root, size_t n) {
    for (;;) {
        size_t child = 2u * root + 1u;
        if (child >= n) return;
        if (child + 1u < n && a[child + 1u].key > a[child].key) ++child;
        if (a[root].key >= a[child].key) return;
        const wentry t = a[root];
        a[root] = a[child];
        a[child] = t;
        root = child;
    }
}

static void sort_entries(wentry* a, size_t n) {
    for (size_t i = n / 2u; i-- > 0;) sift(a, i, n);
    for (size_t end = n; end > 1u; --end) {
        const wentry t = a[0];
        a[0] = a[end - 1u];
        a[end - 1u] = t;
        sift(a, 0, end - 1u);
    }
}

static nhal_status writer_finish(nhal_nworld_writer* w) {
    if (!w) return bad(NHAL_ERR_INVALID_ARGUMENT, "writer ist NULL");
    nhal_status s = w->err;
    if (!s.code && w->n > 0xFFFFFFFFu) s = bad(NHAL_ERR_INVALID_ARGUMENT, "Zu viele Teile");
    sort_entries(w->e, w->n);
    for (size_t i = 1; i < w->n && !s.code; ++i)
        if (w->e[i].key == w->e[i - 1u].key) s = bad(NHAL_ERR_INVALID_ARGUMENT, "Doppelter Schlüssel in .nworld");
    uint8_t* index = NULL;
    const size_t index_size = w->n * ENTRY + w->names_len;
    if (!s.code) s = pad(w);
    if (!s.code && index_size) {
        index = (uint8_t*)alloc(index_size);
        if (!index) s = bad(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Index");
    }
    const uint64_t index_offset = w->pos;
    uint32_t index_crc = 0;
    if (!s.code) {
        for (size_t i = 0; i < w->n; ++i) {
            uint8_t* e = index + i * ENTRY;
            wr64(e, w->e[i].key);
            wr64(e + 8, w->e[i].offset);
            wr64(e + 16, w->e[i].size);
            wr32(e + 24, w->e[i].crc);
            wr32(e + 28, w->e[i].name);
        }
        if (w->names_len) memcpy(index + w->n * ENTRY, w->names, w->names_len);
        index_crc = crc32c(0, index, index_size);
        s = put(w, index, index_size);
    }
    release(index, index_size);
    if (!s.code) {
        uint8_t h[HEAD];
        memset(h, 0, sizeof h);
        memcpy(h, "NWLD", 4);
        wr32(h + 4, 1u | HEAD << 16);
        wr32(h + 8, (uint32_t)w->n);
        wr32(h + 12, index_crc);
        wr64(h + 16, index_offset);
        wr64(h + 24, index_size);
        wr32(h + 32, crc32c(0, h, 32));
        uint64_t at = 0;
        s = w->f->seek(w->file, 0, NHAL_SEEK_SET, &at);
        if (!s.code) s = w->f->write(w->file, h, HEAD);
    }
    writer_free(w);
    return s;
}

static void writer_abort(nhal_nworld_writer* w) {
    if (w) writer_free(w);
}

/* ── Feature ───────────────────────────────────────────────────────────── */

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0x82F63B78u & (0u - (c & 1u)));
        g_crc[i] = c;
    }
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_fs_nworld_v1 table = {
    sizeof(nhal_fs_nworld_v1),
    fnv1a, crc32c,
    world_open, world_status, world_close, world_count, world_entry_at, world_find, world_read, world_result,
    writer_create, writer_add, writer_finish, writer_abort,
};

const nhal_feature_impl nhal_impl_fs_nworld = { 1u, feature_init, feature_shutdown, &table };
