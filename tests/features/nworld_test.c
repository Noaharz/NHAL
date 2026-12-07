/* fs.nworld: schreiben, lesen, Prüfsummen, kaputte Dateien und Fuzzing. */
#include "nhal/features/fs/nworld.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#define FILE_NAME "nhal_nworld_test.nworld"
#define BROKEN_NAME "nhal_nworld_kaputt.nworld"

static const nhal_fs_nworld_v1* W;
static const nhal_fs_async_read_v2* R;
static const nhal_fs_file_v1* F;

/* Wartet, bis der Index geladen (oder gescheitert) ist. */
static nhal_status open_wait(const char* path, nhal_nworld** out) {
    nhal_status s = W->open(R, path, out);
    if (s.code) return s;
    while ((s = W->status(*out)).code == NHAL_ERR_BUSY) R->drain();
    return s;
}

static nhal_status read_part(nhal_nworld* w, uint64_t key, void* dst, size_t cap, size_t* bytes) {
    nhal_fs_request req = 0;
    nhal_status s = W->read(w, key, dst, cap, &req);
    if (s.code) return s;
    while ((s = W->result(w, req, bytes)).code == NHAL_ERR_BUSY) R->wait(req, NHAL_FS_WAIT_FOREVER);
    return s;
}

static size_t load(const char* path, uint8_t** out) {
    nhal_file* f = NULL;
    uint64_t size = 0;
    size_t got = 0;
    *out = NULL;
    if (F->open(path, NHAL_FILE_READ, &f).code) return 0;
    F->size(f, &size);
    *out = (uint8_t*)malloc((size_t)size + 1u);
    F->read(f, *out, (size_t)size, &got);
    F->close(f);
    return got;
}

static void save(const char* path, const uint8_t* data, size_t size) {
    nhal_file* f = NULL;
    CHECK_OK(F->open(path, NHAL_FILE_WRITE | NHAL_FILE_CREATE | NHAL_FILE_TRUNCATE, &f));
    if (!f) return;
    CHECK_OK(F->write(f, data, size));
    F->close(f);
}

static uint8_t big[100000];

static void roundtrip(void) {
    /* Bekannter Prüfwert von CRC-32C und fortsetzbare Berechnung. */
    CHECK(W->crc32c(0, "123456789", 9) == 0xE3069283u);
    CHECK(W->crc32c(W->crc32c(0, "1234", 4), "56789", 5) == 0xE3069283u);
    CHECK(W->key("") == 0xcbf29ce484222325ull && W->key("a") == 0xaf63dc4c8601ec8cull);

    for (size_t i = 0; i < sizeof big; ++i) big[i] = (uint8_t)(i * 7u + (i >> 8));
    nhal_nworld_writer* wr = NULL;
    CHECK_OK(W->writer_create(F, FILE_NAME, &wr));
    if (!wr) return;
    CHECK_OK(W->writer_add(wr, "kachel/0_0", 0, "Gras", 4));
    CHECK_OK(W->writer_add(wr, "kachel/0_1", 0, "Wasser und Sand", 15));
    CHECK_OK(W->writer_add(wr, "gross", 0, big, sizeof big));
    CHECK_OK(W->writer_add(wr, NULL, 42, "ohne Namen", 10));
    CHECK_OK(W->writer_add(wr, "leer", 0, NULL, 0));
    CHECK(W->writer_add(wr, NULL, 0, "x", 1).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(W->writer_add(wr, "", 0, "x", 1).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(W->writer_finish(wr));

    nhal_nworld* w = NULL;
    CHECK_OK(open_wait(FILE_NAME, &w));
    if (!w) return;
    CHECK(W->count(w) == 5);
    uint64_t last = 0;
    int named = 0;
    for (uint32_t i = 0; i < W->count(w); ++i) {
        nhal_nworld_entry e;
        CHECK_OK(W->entry_at(w, i, &e));
        CHECK(i == 0 || e.key > last); /* aufsteigend */
        CHECK(e.offset % 16u == 0);
        last = e.key;
        if (e.name) {
            ++named;
            CHECK(W->key(e.name) == e.key);
        }
    }
    CHECK(named == 4);
    nhal_nworld_entry e;
    CHECK(W->entry_at(w, 5, &e).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(W->find(w, 42, &e));
    CHECK(e.name == NULL && e.size == 10);
    CHECK(W->find(w, W->key("fehlt"), &e).code == NHAL_ERR_NOT_FOUND);

    char buf[32];
    size_t bytes = 0;
    CHECK_OK(read_part(w, W->key("kachel/0_1"), buf, sizeof buf, &bytes));
    CHECK(bytes == 15 && memcmp(buf, "Wasser und Sand", 15) == 0);
    CHECK_OK(read_part(w, 42, buf, sizeof buf, &bytes));
    CHECK(bytes == 10 && memcmp(buf, "ohne Namen", 10) == 0);
    CHECK_OK(read_part(w, W->key("leer"), NULL, 0, &bytes));
    CHECK(bytes == 0);
    nhal_fs_request req = 0;
    CHECK(W->read(w, W->key("gross"), buf, sizeof buf, &req).code == NHAL_ERR_INVALID_ARGUMENT && req == 0);
    CHECK(W->result(w, 12345, &bytes).code == NHAL_ERR_NOT_FOUND);

    /* Mehrere Teile gleichzeitig, eins bleibt beim close() offen. */
    uint8_t* copy = (uint8_t*)malloc(sizeof big);
    char a[4], b[4];
    nhal_fs_request r1 = 0, r2 = 0, r3 = 0;
    CHECK_OK(W->read(w, W->key("gross"), copy, sizeof big, &r1));
    CHECK_OK(W->read(w, W->key("kachel/0_0"), a, sizeof a, &r2));
    CHECK_OK(W->read(w, W->key("kachel/0_0"), b, sizeof b, &r3));
    R->wait(r1, NHAL_FS_WAIT_FOREVER);
    CHECK_OK(W->result(w, r1, &bytes));
    CHECK(bytes == sizeof big && memcmp(copy, big, sizeof big) == 0);
    R->wait(r2, NHAL_FS_WAIT_FOREVER);
    CHECK_OK(W->result(w, r2, &bytes));
    CHECK(bytes == 4 && memcmp(a, "Gras", 4) == 0);
    W->close(w); /* r3 noch offen: close wartet bzw. bricht ab */
    free(copy);
    CHECK(R->pending() == 0);

    /* Doppelter Schlüssel macht die Datei unbrauchbar. */
    CHECK_OK(W->writer_create(F, BROKEN_NAME, &wr));
    if (wr) {
        CHECK_OK(W->writer_add(wr, "a", 0, "1", 1));
        CHECK_OK(W->writer_add(wr, NULL, W->key("a"), "2", 1));
        CHECK(W->writer_finish(wr).code == NHAL_ERR_INVALID_ARGUMENT);
    }
    nhal_nworld* none = NULL;
    CHECK(open_wait("nhal_nworld_fehlt.nworld", &none).code == NHAL_ERR_NOT_FOUND);
    W->close(none);
    printf("nworld_test: 5 Teile geschrieben und gelesen (CRC-32C, Schlüssel sortiert, 100 kB-Teil)\n");
}

/* Kaputte Dateien: jede Stelle wird erkannt, nichts stürzt ab. */
static void broken(void) {
    uint8_t* orig = NULL;
    const size_t n = load(FILE_NAME, &orig);
    CHECK(n > 100000);
    if (!orig) return;
    uint8_t* d = (uint8_t*)malloc(n);

    struct { size_t at; nhal_code open; } cases[] = {
        { 0, NHAL_ERR_INVALID_ARGUMENT }, /* Magie */
        { 9, NHAL_ERR_IO },               /* Zahl der Teile (Kopf-Prüfsumme) */
        { n - 1, NHAL_ERR_IO },           /* Namensblock (Index-Prüfsumme) */
    };
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
        memcpy(d, orig, n);
        d[cases[c].at] ^= 0x40u;
        save(BROKEN_NAME, d, n);
        nhal_nworld* w = NULL;
        CHECK(open_wait(BROKEN_NAME, &w).code == cases[c].open);
        CHECK(W->count(w) == 0);
        W->close(w);
    }
    /* Datenbyte des großen Teils: Index gut, aber result() meldet IO. */
    nhal_nworld* w = NULL;
    CHECK_OK(open_wait(FILE_NAME, &w));
    nhal_nworld_entry e;
    CHECK_OK(W->find(w, W->key("gross"), &e));
    W->close(w);
    memcpy(d, orig, n);
    d[e.offset + 5000] ^= 1u;
    save(BROKEN_NAME, d, n);
    uint8_t* copy = (uint8_t*)malloc(sizeof big);
    size_t bytes = 0;
    CHECK_OK(open_wait(BROKEN_NAME, &w));
    CHECK(read_part(w, e.key, copy, sizeof big, &bytes).code == NHAL_ERR_IO && bytes == sizeof big);
    W->close(w);
    /* Abgeschnitten: Index fehlt. */
    save(BROKEN_NAME, orig, n / 2);
    CHECK(open_wait(BROKEN_NAME, &w).code != NHAL_OK);
    W->close(w);

    /* Fuzzing: zufällige Bytes im Kopf und Index ändern. Mit neu berechneten
     * Prüfsummen, damit auch die Wertprüfung drankommt. */
    uint32_t seed = 12345u, ok = 0, rejected = 0;
    nhal_nworld_entry first;
    CHECK_OK(open_wait(FILE_NAME, &w));
    CHECK_OK(W->entry_at(w, 0, &first));
    W->close(w);
    const size_t index_at = (size_t)orig[16] | (size_t)orig[17] << 8 | (size_t)orig[18] << 16;
    for (int round = 0; round < 400; ++round) {
        memcpy(d, orig, n);
        for (int k = 0; k < 3; ++k) {
            seed = seed * 1103515245u + 12345u;
            const size_t span = n - index_at + 40u;
            size_t at = (seed >> 8) % span;
            at = at < 40u ? at : index_at + (at - 40u);
            seed = seed * 1103515245u + 12345u;
            d[at] ^= (uint8_t)(1u << ((seed >> 16) & 7u));
        }
        /* Prüfsummen auffrischen (Index, dann Kopf). */
        const uint64_t isz = (uint64_t)d[24] | (uint64_t)d[25] << 8 | (uint64_t)d[26] << 16;
        const uint64_t ioff = (uint64_t)d[16] | (uint64_t)d[17] << 8 | (uint64_t)d[18] << 16;
        if ((seed >> 4) & 1u && ioff <= n && isz <= n - ioff && !d[19] && !d[27]) {
            const uint32_t ic = W->crc32c(0, d + ioff, (size_t)isz);
            for (int i = 0; i < 4; ++i) d[12 + i] = (uint8_t)(ic >> (8 * i));
        }
        if ((seed >> 5) & 1u) {
            const uint32_t hc = W->crc32c(0, d, 32);
            for (int i = 0; i < 4; ++i) d[32 + i] = (uint8_t)(hc >> (8 * i));
        }
        save(BROKEN_NAME, d, n);
        if (open_wait(BROKEN_NAME, &w).code == NHAL_OK) {
            ++ok;
            for (uint32_t i = 0; i < W->count(w); ++i) {
                CHECK_OK(W->entry_at(w, i, &e));
                if (e.size <= sizeof big) read_part(w, e.key, copy, sizeof big, &bytes);
            }
        } else {
            ++rejected;
        }
        W->close(w);
    }
    CHECK(ok + rejected == 400 && rejected > 100);
    printf("nworld_test: kaputte Dateien erkannt; Fuzzing 400 Runden (%u gingen auf, %u abgelehnt)\n", ok, rejected);
    free(copy);
    free(d);
    free(orig);
    CHECK_OK(F->remove(BROKEN_NAME));
}

int main(void) {
    nhal_request req[] = {
        { NHAL_FEATURE_FS_FILE, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_FS_ASYNC_READ, 2u, NHAL_REQUIRED },
        { NHAL_FEATURE_FS_NWORLD, 1u, NHAL_REQUIRED },
    };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    F = nhal_get_fs_file_v1(ctx);
    R = nhal_get_fs_async_read_v2(ctx);
    W = nhal_get_fs_nworld_v1(ctx);
    CHECK(F && R && W);
    if (!F || !R || !W) return check_report("nworld_test");
    CHECK(W->struct_size >= sizeof *W);
    roundtrip();
    broken();
    CHECK_OK(F->remove(FILE_NAME));
    nhal_shutdown(ctx);
    return check_report("nworld_test");
}
