/*
 * gfx.allocator – plattformunabhängig auf der Tabelle von gfx.device (Version 2).
 *
 * Heap: je Block eine nach Offset sortierte Liste freier Spannen; Belegen nach
 * "first fit" mit Ausrichtung, Freigeben mit Zusammenfassen der Nachbarn.
 * Ring: Kopf und Schwanz in einem Puffer; abgeschlossene Frames geben ihren
 * Bereich frei, sobald completed() ihre Seriennummer erreicht.
 */
#include "nhal/features/gfx/allocator.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#define MAX_FRAMES 64u

static const nhal_allocator* g_alloc;

static void* zalloc(size_t size) {
    void* p = g_alloc->alloc(g_alloc->user, size, 16);
    if (p) memset(p, 0, size);
    return p;
}

static void zfree(void* p, size_t size) {
    if (p) g_alloc->free(g_alloc->user, p, size);
}

/* Wächst ein Feld auf mindestens need Einträge; false ohne Speicher. */
static bool grow(void** arr, uint32_t* cap, size_t elem, uint32_t need) {
    if (need <= *cap) return true;
    uint32_t n = *cap ? *cap * 2u : 8u;
    while (n < need) n *= 2u;
    void* p = zalloc((size_t)n * elem);
    if (!p) return false;
    if (*arr) {
        memcpy(p, *arr, (size_t)*cap * elem);
        zfree(*arr, (size_t)*cap * elem);
    }
    *arr = p;
    *cap = n;
    return true;
}

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1u) & ~(a - 1u); }

static bool valid_align(uint64_t a) { return a >= 4u && a <= 65536u && (a & (a - 1u)) == 0; }

/* ── Heap ──────────────────────────────────────────────────────────────── */

typedef struct span {
    uint64_t offset, size;
} span;

typedef struct block {
    nhal_gfx_buffer* buffer; /* NULL = Platz frei */
    uint64_t size;
    bool dedicated;
    span* spans;
    uint32_t nspans, cap_spans;
} block;

typedef struct record {
    uint32_t block;
    uint64_t offset, size;
    bool used;
    uint32_t next_free; /* Liste freier Kennungen */
} record;

typedef struct pending {
    uint32_t id;
    uint64_t serial;
} pending;

struct nhal_gfx_heap {
    const nhal_gfx_device_v2* G;
    nhal_gfx_heap_desc desc;
    block* blocks;
    uint32_t nblocks, cap_blocks;
    record* records; /* Kennung = Index + 1 */
    uint32_t nrecords, cap_records, free_records;
    pending* pend;
    uint32_t npend, cap_pend;
    uint64_t used;
    uint32_t allocations;
};

static void heap_free_id(nhal_gfx_heap* h, uint32_t id);

static void collect(nhal_gfx_heap* h) {
    if (!h->npend) return;
    const uint64_t done = h->G->completed();
    uint32_t keep = 0;
    for (uint32_t i = 0; i < h->npend; ++i) {
        if (h->pend[i].serial <= done) {
            heap_free_id(h, h->pend[i].id);
        } else {
            h->pend[keep++] = h->pend[i];
        }
    }
    h->npend = keep;
}

static nhal_status h_create(const nhal_gfx_device_v2* G, const nhal_gfx_heap_desc* d, nhal_gfx_heap** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!G || !d || !d->usage) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gerät, Beschreibung oder usage fehlt");
    const uint64_t bs = d->block_size ? d->block_size : 4u * 1024u * 1024u;
    if (bs % 256u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "block_size muss ein Vielfaches von 256 sein");
    nhal_gfx_heap* h = (nhal_gfx_heap*)zalloc(sizeof *h);
    if (!h) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Heap");
    h->G = G;
    h->desc = *d;
    h->desc.block_size = bs;
    *out = h;
    return nhal_status_ok();
}

static void release_block(nhal_gfx_heap* h, block* b) {
    h->G->buffer_destroy(b->buffer); /* läuft noch Arbeit, hält das Backend den Puffer */
    zfree(b->spans, (size_t)b->cap_spans * sizeof(span));
    memset(b, 0, sizeof *b);
}

static void h_destroy(nhal_gfx_heap* h) {
    if (!h) return;
    for (uint32_t i = 0; i < h->nblocks; ++i) {
        if (h->blocks[i].buffer) release_block(h, &h->blocks[i]);
    }
    zfree(h->blocks, (size_t)h->cap_blocks * sizeof(block));
    zfree(h->records, (size_t)h->cap_records * sizeof(record));
    zfree(h->pend, (size_t)h->cap_pend * sizeof(pending));
    zfree(h, sizeof *h);
}

static nhal_status new_block(nhal_gfx_heap* h, uint64_t size, bool dedicated, uint32_t* index) {
    uint32_t live = 0, slot = UINT32_MAX;
    for (uint32_t i = 0; i < h->nblocks; ++i) {
        if (h->blocks[i].buffer) {
            ++live;
        } else if (slot == UINT32_MAX) {
            slot = i;
        }
    }
    if (h->desc.max_blocks && live >= h->desc.max_blocks)
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Heap voll (max_blocks erreicht)");
    if (slot == UINT32_MAX) {
        if (!grow((void**)&h->blocks, &h->cap_blocks, sizeof(block), h->nblocks + 1u))
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Blockliste");
        slot = h->nblocks++;
    }
    block* b = &h->blocks[slot];
    memset(b, 0, sizeof *b);
    const nhal_gfx_buffer_desc bd = { size, h->desc.usage };
    const nhal_status s = h->G->buffer_create(&bd, NULL, &b->buffer);
    if (s.code) {
        b->buffer = NULL;
        return s;
    }
    b->size = size;
    b->dedicated = dedicated;
    if (!dedicated) {
        if (!grow((void**)&b->spans, &b->cap_spans, sizeof(span), 1u)) {
            release_block(h, b);
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Freiliste");
        }
        b->spans[0] = (span){ 0, size };
        b->nspans = 1;
    }
    *index = slot;
    return nhal_status_ok();
}

/* Versucht, in Block b zu belegen; true bei Erfolg (offset in *at). */
static bool take(block* b, uint64_t size, uint64_t align, uint64_t* at) {
    for (uint32_t i = 0; i < b->nspans; ++i) {
        span* sp = &b->spans[i];
        const uint64_t start = align_up(sp->offset, align);
        const uint64_t end = sp->offset + sp->size;
        if (start + size > end) continue;
        const span before = { sp->offset, start - sp->offset };
        const span after = { start + size, end - start - size };
        if (before.size && after.size) { /* teilt sich: ein Eintrag mehr */
            if (!grow((void**)&b->spans, &b->cap_spans, sizeof(span), b->nspans + 1u)) return false;
            sp = &b->spans[i];
            memmove(&b->spans[i + 2], &b->spans[i + 1], (size_t)(b->nspans - i - 1u) * sizeof(span));
            b->spans[i] = before;
            b->spans[i + 1] = after;
            ++b->nspans;
        } else if (before.size || after.size) {
            *sp = before.size ? before : after;
        } else {
            memmove(&b->spans[i], &b->spans[i + 1], (size_t)(b->nspans - i - 1u) * sizeof(span));
            --b->nspans;
        }
        *at = start;
        return true;
    }
    return false;
}

static void give_back(block* b, uint64_t offset, uint64_t size) {
    uint32_t i = 0;
    while (i < b->nspans && b->spans[i].offset < offset) ++i;
    const bool join_prev = i > 0 && b->spans[i - 1].offset + b->spans[i - 1].size == offset;
    const bool join_next = i < b->nspans && offset + size == b->spans[i].offset;
    if (join_prev && join_next) {
        b->spans[i - 1].size += size + b->spans[i].size;
        memmove(&b->spans[i], &b->spans[i + 1], (size_t)(b->nspans - i - 1u) * sizeof(span));
        --b->nspans;
    } else if (join_prev) {
        b->spans[i - 1].size += size;
    } else if (join_next) {
        b->spans[i].offset = offset;
        b->spans[i].size += size;
    } else {
        /* Platz ist da: Freigeben erzeugt höchstens so viele Spannen wie vorher belegt waren */
        if (!grow((void**)&b->spans, &b->cap_spans, sizeof(span), b->nspans + 1u)) return; /* Bereich bleibt verloren */
        memmove(&b->spans[i + 1], &b->spans[i], (size_t)(b->nspans - i) * sizeof(span));
        b->spans[i] = (span){ offset, size };
        ++b->nspans;
    }
}

static nhal_status h_alloc(nhal_gfx_heap* h, uint64_t size, uint64_t align, nhal_gfx_range* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!h || !out || !size) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Heap, Größe oder out fehlt");
    if (!valid_align(align)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "align: Zweierpotenz 4..65536");
    collect(h);
    size = align_up(size, 4u);
    /* Kennung besorgen */
    uint32_t id;
    if (h->free_records) {
        id = h->free_records;
        h->free_records = h->records[id - 1u].next_free;
    } else {
        if (!grow((void**)&h->records, &h->cap_records, sizeof(record), h->nrecords + 1u))
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verwaltung");
        id = ++h->nrecords;
    }
    record* r = &h->records[id - 1u];
    nhal_status s = nhal_status_ok();
    bool ok = false;
    if (size > h->desc.block_size) { /* eigener Puffer */
        uint32_t bi;
        s = new_block(h, align_up(size, 256u), true, &bi);
        if (!s.code) {
            *r = (record){ bi, 0, size, true, 0 };
            ok = true;
        }
    } else {
        for (uint32_t i = 0; i < h->nblocks && !ok; ++i) {
            block* b = &h->blocks[i];
            uint64_t at;
            if (b->buffer && !b->dedicated && take(b, size, align, &at)) {
                *r = (record){ i, at, size, true, 0 };
                ok = true;
            }
        }
        if (!ok) {
            uint32_t bi;
            s = new_block(h, h->desc.block_size, false, &bi);
            uint64_t at;
            if (!s.code && take(&h->blocks[bi], size, align, &at)) {
                *r = (record){ bi, at, size, true, 0 };
                ok = true;
            }
        }
    }
    if (!ok) {
        r->used = false;
        r->next_free = h->free_records;
        h->free_records = id;
        return s.code ? s : nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein passender Bereich frei");
    }
    h->used += size;
    ++h->allocations;
    *out = (nhal_gfx_range){ h->blocks[r->block].buffer, r->offset, size, id };
    return nhal_status_ok();
}

static void heap_free_id(nhal_gfx_heap* h, uint32_t id) {
    if (!id || id > h->nrecords || !h->records[id - 1u].used) return;
    record* r = &h->records[id - 1u];
    block* b = &h->blocks[r->block];
    if (b->dedicated) {
        release_block(h, b);
    } else {
        give_back(b, r->offset, r->size);
    }
    h->used -= r->size;
    --h->allocations;
    r->used = false;
    r->next_free = h->free_records;
    h->free_records = id;
}

static void h_free(nhal_gfx_heap* h, const nhal_gfx_range* r) {
    if (!h || !r) return;
    uint32_t keep = 0; /* wartete der Bereich schon auf heap_free_after? Dann nicht später noch einmal */
    for (uint32_t i = 0; i < h->npend; ++i) {
        if (h->pend[i].id != r->id) h->pend[keep++] = h->pend[i];
    }
    h->npend = keep;
    heap_free_id(h, r->id);
}

static void h_free_after(nhal_gfx_heap* h, const nhal_gfx_range* r, uint64_t serial) {
    if (!h || !r || !r->id) return;
    if (serial <= h->G->completed()) {
        heap_free_id(h, r->id);
        return;
    }
    if (!grow((void**)&h->pend, &h->cap_pend, sizeof(pending), h->npend + 1u)) return; /* bleibt belegt */
    h->pend[h->npend++] = (pending){ r->id, serial };
}

static void h_stats(nhal_gfx_heap* h, nhal_gfx_heap_stats* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!h) return;
    collect(h);
    for (uint32_t i = 0; i < h->nblocks; ++i) {
        const block* b = &h->blocks[i];
        if (!b->buffer) continue;
        ++out->blocks;
        out->reserved += b->size;
        for (uint32_t k = 0; k < b->nspans; ++k) {
            if (b->spans[k].size > out->largest_free) out->largest_free = b->spans[k].size;
        }
    }
    out->allocations = h->allocations;
    out->pending_frees = h->npend;
    out->used = h->used;
}

/* ── Ring ──────────────────────────────────────────────────────────────── */

typedef struct frame {
    uint64_t end, serial;
} frame;

struct nhal_gfx_ring {
    const nhal_gfx_device_v2* G;
    nhal_gfx_buffer* buffer;
    uint64_t size;
    uint64_t head, tail; /* Daten liegen von tail bis head (ggf. umlaufend) */
    bool empty;
    bool current;        /* der laufende Frame hat schon belegt */
    uint64_t current_start;
    frame frames[MAX_FRAMES];
    uint32_t first, count;
};

static nhal_status r_create(const nhal_gfx_device_v2* G, const nhal_gfx_ring_desc* d, nhal_gfx_ring** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!G || !d || !d->size || d->size % 256u || !d->usage)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "size (Vielfaches von 256) oder usage fehlt");
    nhal_gfx_ring* r = (nhal_gfx_ring*)zalloc(sizeof *r);
    if (!r) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Ring");
    const nhal_gfx_buffer_desc bd = { d->size, d->usage };
    const nhal_status s = G->buffer_create(&bd, NULL, &r->buffer);
    if (s.code) {
        zfree(r, sizeof *r);
        return s;
    }
    r->G = G;
    r->size = d->size;
    r->empty = true;
    *out = r;
    return nhal_status_ok();
}

static void r_destroy(nhal_gfx_ring* r) {
    if (!r) return;
    r->G->buffer_destroy(r->buffer);
    zfree(r, sizeof *r);
}

static void reclaim(nhal_gfx_ring* r) {
    if (!r->count) return;
    const uint64_t done = r->G->completed();
    while (r->count && r->frames[r->first].serial <= done) {
        r->tail = r->frames[r->first].end;
        r->first = (r->first + 1u) % MAX_FRAMES;
        --r->count;
    }
    if (!r->count) {
        if (r->current) {
            r->tail = r->current_start;
        } else {
            r->empty = true;
            r->head = r->tail = 0;
        }
    }
}

static nhal_status r_alloc(nhal_gfx_ring* r, uint64_t size, uint64_t align, nhal_gfx_range* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!r || !out || !size) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ring, Größe oder out fehlt");
    if (!valid_align(align)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "align: Zweierpotenz 4..65536");
    size = align_up(size, 4u);
    if (size > r->size) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Größer als der ganze Ring");
    reclaim(r);
    uint64_t start = UINT64_MAX;
    if (r->empty) {
        start = 0;
    } else if (r->head >= r->tail && !(r->head == r->tail)) { /* nicht umlaufend: hinten, sonst vorne bis tail */
        const uint64_t s = align_up(r->head, align);
        if (s + size <= r->size) {
            start = s;
        } else if (size <= r->tail) {
            start = 0;
        }
    } else if (r->head < r->tail) { /* umlaufend: Lücke zwischen head und tail */
        const uint64_t s = align_up(r->head, align);
        if (s + size <= r->tail) start = s;
    }
    if (start == UINT64_MAX)
        return nhal_status_error(NHAL_ERR_BUSY, "Ring voll – die GPU hat ältere Frames noch nicht abgearbeitet");
    if (!r->current) {
        r->current = true;
        r->current_start = start;
    }
    r->head = start + size;
    r->empty = false;
    *out = (nhal_gfx_range){ r->buffer, start, size, 0 };
    return nhal_status_ok();
}

static void r_end_frame(nhal_gfx_ring* r, uint64_t serial) {
    if (!r || !r->current) return;
    if (r->count == MAX_FRAMES) { /* sehr viele Frames in Flight: mit dem jüngsten zusammenlegen */
        frame* last = &r->frames[(r->first + r->count - 1u) % MAX_FRAMES];
        last->end = r->head;
        if (serial > last->serial) last->serial = serial;
    } else {
        r->frames[(r->first + r->count) % MAX_FRAMES] = (frame){ r->head, serial };
        ++r->count;
    }
    r->current = false;
}

static uint64_t r_used(nhal_gfx_ring* r) {
    if (!r) return 0;
    reclaim(r);
    if (r->empty) return 0;
    if (r->head > r->tail) return r->head - r->tail;
    return r->size - r->tail + r->head; /* umlaufend bzw. voll (head == tail) */
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_gfx_allocator_v1 table = {
    sizeof(nhal_gfx_allocator_v1),
    h_create, h_destroy, h_alloc, h_free, h_free_after, h_stats,
    r_create, r_destroy, r_alloc, r_end_frame, r_used,
};

const nhal_feature_impl nhal_impl_gfx_allocator = { 1u, feature_init, feature_shutdown, &table };
