/* fs.file und fs.async_read; arbeitet in einem Ordner im aktuellen Verzeichnis. */
#include "nhal/features/fs/async_read.h"
#include "nhal/features/fs/async_write.h"
#include "nhal/features/fs/file.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#define DIR_NAME "nhal_fs_test_dir"
#define FILE_NAME DIR_NAME "/daten.bin"

typedef struct listing {
    int files;
    int dirs;
    bool found;
} listing;

static bool on_entry(void* user, const nhal_dir_entry* e) {
    listing* l = (listing*)user;
    if (e->is_dir) ++l->dirs; else ++l->files;
    if (strcmp(e->name, "daten.bin") == 0 && e->size == 1000) l->found = true;
    return true;
}

typedef struct read_result {
    int calls;
    nhal_status status;
    size_t bytes;
} read_result;

static void on_read(void* user, nhal_status status, size_t bytes) {
    read_result* r = (read_result*)user;
    ++r->calls;
    r->status = status;
    r->bytes = bytes;
}

/* Eine kleine Datei mit festem Inhalt schreiben bzw. lesen (für den rename-Test). */
static void put_text(const nhal_fs_file_v1* fs, const char* path, const char* text) {
    nhal_file* f = NULL;
    CHECK_OK(fs->open(path, NHAL_FILE_WRITE | NHAL_FILE_CREATE | NHAL_FILE_TRUNCATE, &f));
    if (!f) return;
    CHECK_OK(fs->write(f, text, strlen(text)));
    CHECK_OK(fs->sync(f));
    fs->close(f);
}

static bool has_text(const nhal_fs_file_v1* fs, const char* path, const char* text) {
    char buf[64] = { 0 };
    nhal_file* f = NULL;
    if (fs->open(path, NHAL_FILE_READ, &f).code != NHAL_OK || !f) return false;
    size_t done = 0;
    const bool ok = fs->read(f, buf, sizeof buf - 1, &done).code == NHAL_OK;
    fs->close(f);
    return ok && done == strlen(text) && memcmp(buf, text, done) == 0;
}

/* Sicher speichern: Zwischendatei schreiben, rename() ersetzt die alte. Umbenennen in einen Ordner, Fehler
 * bei fehlender Quelle. Läuft im Testordner, der danach leer sein muss. */
static void test_rename(const nhal_fs_file_v1* fs) {
    CHECK(nhal_fs_file_has_rename(fs));
    if (!nhal_fs_file_has_rename(fs)) return;
#define ALT DIR_NAME "/stand.txt"
#define NEU DIR_NAME "/stand.txt.neu"
#define WEG DIR_NAME "/unter/stand.txt"
    put_text(fs, ALT, "alt");
    put_text(fs, NEU, "neuer Stand");
    const nhal_status r = fs->rename(NEU, ALT);
#if defined(NHAL_PLATFORM_XERNEL)
    CHECK(r.code == NHAL_ERR_UNSUPPORTED);
    fs->remove(NEU);
    fs->remove(ALT);
    return;
#endif
    CHECK_OK(r);
    CHECK(has_text(fs, ALT, "neuer Stand")); /* ersetzt */
    nhal_file_stat st;
    CHECK_OK(fs->stat(NEU, &st));
    CHECK(!st.exists); /* Zwischendatei ist weg */
    CHECK_OK(fs->rename(ALT, WEG)); /* in einen Unterordner verschieben */
    CHECK(has_text(fs, WEG, "neuer Stand"));
    CHECK(fs->rename(ALT, NEU).code != NHAL_OK); /* Quelle fehlt */
    CHECK(fs->rename("", NEU).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(fs->remove(WEG));
#undef ALT
#undef NEU
#undef WEG
}

/* sync_dir, Rechte, Links, Sperren. Läuft im Testordner, der danach leer sein muss. */
static void test_ext(const nhal_fs_file_v1* fs) {
    CHECK(nhal_fs_file_has_ext(fs));
    if (!nhal_fs_file_has_ext(fs)) return;
#define DATEI DIR_NAME "/ext.txt"
#define LINK DIR_NAME "/ext.link"
    put_text(fs, DATEI, "inhalt");
    CHECK_OK(fs->sync_dir(DIR_NAME));
    CHECK(fs->sync_dir(DATEI).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(fs->sync_dir(DIR_NAME "/fehlt").code == NHAL_ERR_NOT_FOUND);

    /* Rechte */
    uint32_t mode = 0;
    nhal_status st = fs->get_mode(DATEI, &mode);
#if defined(NHAL_PLATFORM_XERNEL)
    CHECK(st.code == NHAL_ERR_UNSUPPORTED);
    CHECK(fs->set_mode(DATEI, 0600).code == NHAL_ERR_UNSUPPORTED);
#else
    CHECK_OK(st);
    CHECK((mode & 0200u) != 0);
    CHECK_OK(fs->set_mode(DATEI, 0444));
    CHECK_OK(fs->get_mode(DATEI, &mode));
    CHECK((mode & 0222u) == 0 && (mode & 0444u) == 0444u);
#if !defined(_WIN32)
    CHECK_OK(fs->set_mode(DATEI, 0640));
    CHECK_OK(fs->get_mode(DATEI, &mode));
    CHECK(mode == 0640);
#endif
    CHECK_OK(fs->set_mode(DATEI, 0644));
    CHECK_OK(fs->get_mode(DATEI, &mode));
    CHECK((mode & 0200u) != 0);
    CHECK(fs->set_mode(DATEI, 01777).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(fs->get_mode(DIR_NAME "/fehlt", &mode).code == NHAL_ERR_NOT_FOUND);
#endif

    /* Links: relativ zum Ordner des Links */
    bool is_link = true;
    CHECK_OK(fs->is_link(DATEI, &is_link));
    CHECK(!is_link);
    CHECK(fs->is_link(DIR_NAME "/fehlt", &is_link).code == NHAL_ERR_NOT_FOUND);
    st = fs->make_link("ext.txt", LINK);
#if defined(NHAL_PLATFORM_XERNEL)
    CHECK(st.code == NHAL_ERR_UNSUPPORTED);
#else
#if defined(_WIN32)
    if (st.code == NHAL_ERR_UNAVAILABLE) printf("fs_test: symbolische Links ohne Rechte hier nicht möglich (%s)\n", st.reason);
    else
#endif
    {
        CHECK_OK(st);
        CHECK_OK(fs->is_link(LINK, &is_link));
        CHECK(is_link);
        char target[64];
        size_t len = 0;
        CHECK_OK(fs->read_link(LINK, target, sizeof target, &len));
        CHECK(len == 7 && strcmp(target, "ext.txt") == 0);
        CHECK(fs->read_link(LINK, target, 7, &len).code == NHAL_ERR_INVALID_ARGUMENT && len == 7);
        CHECK(fs->read_link(DATEI, target, sizeof target, &len).code == NHAL_ERR_INVALID_ARGUMENT);
        CHECK(has_text(fs, LINK, "inhalt")); /* open folgt dem Link */
        nhal_file_stat fst;
        CHECK_OK(fs->stat(LINK, &fst));
        CHECK(fst.exists && !fst.is_dir && fst.size == 6);
        CHECK_OK(fs->remove(LINK)); /* entfernt nur den Link */
        CHECK(has_text(fs, DATEI, "inhalt"));
        /* Ziel muss nicht existieren */
        CHECK_OK(fs->make_link("gibt-es-nicht", LINK));
        CHECK_OK(fs->read_link(LINK, target, sizeof target, &len));
        CHECK(strcmp(target, "gibt-es-nicht") == 0);
        CHECK(fs->make_link("ext.txt", LINK).code != NHAL_OK); /* Link gibt es schon */
        CHECK_OK(fs->remove(LINK));
    }
#endif

    /* Sperren: zwei Öffnungen derselben Datei */
    nhal_file* a = NULL;
    nhal_file* b = NULL;
    CHECK_OK(fs->open(DATEI, NHAL_FILE_READ | NHAL_FILE_WRITE, &a));
    CHECK_OK(fs->open(DATEI, NHAL_FILE_READ, &b));
    if (a && b) {
        st = fs->lock(a, true, false);
#if defined(NHAL_PLATFORM_XERNEL) || defined(__EMSCRIPTEN__)
        CHECK(st.code == NHAL_ERR_UNSUPPORTED);
        CHECK(fs->unlock(a).code == NHAL_ERR_UNSUPPORTED);
#else
        CHECK_OK(st);
        CHECK(fs->lock(b, false, false).code == NHAL_ERR_BUSY);  /* exklusiv gehalten */
        CHECK(fs->lock(b, true, false).code == NHAL_ERR_BUSY);
        CHECK_OK(fs->unlock(a));
        CHECK_OK(fs->lock(a, false, false));                     /* zwei Leser */
        CHECK_OK(fs->lock(b, false, true));
        CHECK_OK(fs->unlock(b));
        CHECK_OK(fs->unlock(b));                                 /* ohne Sperre: kein Fehler */
        CHECK_OK(fs->unlock(a));
        CHECK_OK(fs->lock(b, true, true));
        fs->close(b);                                            /* close gibt die Sperre frei */
        b = NULL;
        CHECK_OK(fs->lock(a, true, false));
        CHECK_OK(fs->unlock(a));
#endif
    }
    if (a) fs->close(a);
    if (b) fs->close(b);
    CHECK(fs->lock(NULL, true, false).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK_OK(fs->remove(DATEI));
#undef DATEI
#undef LINK
    printf("fs_test: sync_dir, Rechte, Links und Sperren\n");
}

static void test_file(const nhal_fs_file_v1* fs) {
    nhal_file_stat st;
    CHECK_OK(fs->stat(DIR_NAME, &st));
    if (st.exists) { /* Reste eines abgebrochenen Laufs */
        fs->remove(DIR_NAME "/stand.txt");
        fs->remove(DIR_NAME "/stand.txt.neu");
        fs->remove(DIR_NAME "/unter/stand.txt");
        fs->remove(FILE_NAME);
        fs->remove(DIR_NAME "/unter");
        fs->remove(DIR_NAME);
    }
    CHECK_OK(fs->make_dir(DIR_NAME));
    CHECK_OK(fs->make_dir(DIR_NAME "/unter"));

    unsigned char data[1000];
    for (int i = 0; i < 1000; ++i) data[i] = (unsigned char)(i * 7);

    nhal_file* f = NULL;
    CHECK_OK(fs->open(FILE_NAME, NHAL_FILE_WRITE | NHAL_FILE_CREATE | NHAL_FILE_TRUNCATE, &f));
    if (f) {
        CHECK_OK(fs->write(f, data, 600));
        CHECK_OK(fs->write(f, data + 600, 400));
        CHECK_OK(fs->sync(f));
        uint64_t size = 0;
        CHECK_OK(fs->size(f, &size));
        CHECK(size == 1000);
        fs->close(f);
    }

    nhal_file* g = NULL;
    CHECK(fs->open(FILE_NAME, NHAL_FILE_WRITE | NHAL_FILE_CREATE | NHAL_FILE_EXCLUSIVE, &g).code != NHAL_OK);
    CHECK(g == NULL);

    CHECK_OK(fs->open(FILE_NAME, NHAL_FILE_READ, &f));
    if (f) {
        unsigned char back[2000];
        size_t done = 0;
        uint64_t pos = 0;
        CHECK_OK(fs->seek(f, 100, NHAL_SEEK_SET, &pos));
        CHECK(pos == 100);
        CHECK_OK(fs->read(f, back, 50, &done));
        CHECK(done == 50 && memcmp(back, data + 100, 50) == 0);
        CHECK_OK(fs->seek(f, -10, NHAL_SEEK_END, &pos));
        CHECK(pos == 990);
        CHECK_OK(fs->read(f, back, sizeof back, &done)); /* Dateiende ist kein Fehler */
        CHECK(done == 10 && memcmp(back, data + 990, 10) == 0);
        CHECK_OK(fs->read(f, back, 10, &done));
        CHECK(done == 0);
        fs->close(f);
    }

    CHECK_OK(fs->open(FILE_NAME, NHAL_FILE_APPEND, &f));
    if (f) {
        CHECK_OK(fs->write(f, "xyz", 3));
        uint64_t size = 0;
        CHECK_OK(fs->size(f, &size));
        CHECK(size == 1003);
        fs->close(f);
    }
    CHECK_OK(fs->open(FILE_NAME, NHAL_FILE_WRITE, &f)); /* ohne TRUNCATE: Inhalt bleibt */
    if (f) {
        uint64_t size = 0;
        CHECK_OK(fs->size(f, &size));
        CHECK(size == 1003);
        fs->close(f);
    }
    CHECK_OK(fs->open(FILE_NAME, NHAL_FILE_WRITE | NHAL_FILE_TRUNCATE, &f));
    if (f) {
        CHECK_OK(fs->write(f, data, 1000));
        fs->close(f);
    }

    CHECK_OK(fs->stat(FILE_NAME, &st));
    CHECK(st.exists && !st.is_dir && st.size == 1000);
    CHECK_OK(fs->stat(DIR_NAME, &st));
    CHECK(st.exists && st.is_dir);
    CHECK_OK(fs->stat(DIR_NAME "/gibt_es_nicht", &st));
    CHECK(!st.exists);

    listing l = { 0, 0, false };
    CHECK_OK(fs->list_dir(DIR_NAME, on_entry, &l));
    CHECK(l.files == 1 && l.dirs == 1 && l.found);

    nhal_status s = fs->open(DIR_NAME "/fehlt.bin", NHAL_FILE_READ, &f);
    CHECK(s.code == NHAL_ERR_NOT_FOUND);
    CHECK(s.reason && s.reason[0]);
    CHECK(fs->open(DIR_NAME, NHAL_FILE_READ, &f).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(fs->open(FILE_NAME, 0, &f).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(fs->remove(DIR_NAME).code != NHAL_OK); /* nicht leer */
}

static void test_async(const nhal_fs_async_read_v2* ar) {
    unsigned char expect[1000];
    for (int i = 0; i < 1000; ++i) expect[i] = (unsigned char)(i * 7);

    enum { N = 20 };
    unsigned char bufs[N][100];
    read_result results[N];
    memset(results, 0, sizeof results);
    for (int i = 0; i < N; ++i) {
        CHECK_OK(ar->submit(FILE_NAME, (uint64_t)i * 50, 100, bufs[i], on_read, &results[i], NULL));
    }
    CHECK(ar->pending() == N);
    for (int i = 0; i < N; ++i) CHECK(results[i].calls == 0); /* nie innerhalb von submit */
    ar->drain();
    CHECK(ar->pending() == 0);
    for (int i = 0; i < N; ++i) {
        const size_t want = i * 50 + 100 <= 1000 ? 100 : (size_t)(1000 - i * 50);
        CHECK(results[i].calls == 1);
        CHECK(results[i].status.code == NHAL_OK);
        CHECK(results[i].bytes == want);
        CHECK(memcmp(bufs[i], expect + i * 50, want) == 0);
    }

    read_result miss = { 0, { NHAL_OK, 0, "" }, 0 };
    unsigned char tmp[8];
    CHECK_OK(ar->submit(DIR_NAME "/fehlt.bin", 0, sizeof tmp, tmp, on_read, &miss, NULL));
    read_result past = { 0, { NHAL_OK, 0, "" }, 0 };
    CHECK_OK(ar->submit(FILE_NAME, 5000, sizeof tmp, tmp, on_read, &past, NULL));
    while (ar->pending() > 0) ar->poll(1);
    CHECK(miss.calls == 1 && miss.status.code == NHAL_ERR_NOT_FOUND);
    CHECK(past.calls == 1 && past.status.code == NHAL_OK && past.bytes == 0);

    CHECK(ar->submit("", 0, 1, tmp, on_read, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(ar->submit(FILE_NAME, 0, 1, tmp, NULL, NULL, NULL).code == NHAL_ERR_INVALID_ARGUMENT);

    /* Handles: ohne done(), Warten und Abholen. */
    unsigned char hb[64];
    nhal_fs_request req = 0;
    CHECK_OK(ar->submit(FILE_NAME, 100, sizeof hb, hb, NULL, NULL, &req));
    CHECK(req != 0);
    CHECK(ar->poll(10) == 0); /* poll() liefert Handle-Aufträge nicht aus */
    CHECK_OK(ar->wait(req, NHAL_FS_WAIT_FOREVER));
    size_t bytes = 0;
    CHECK_OK(ar->result(req, &bytes));
    CHECK(bytes == sizeof hb && memcmp(hb, expect + 100, sizeof hb) == 0);
    CHECK(ar->result(req, &bytes).code == NHAL_ERR_NOT_FOUND); /* schon abgeholt */
    CHECK(ar->wait(req, 0).code == NHAL_ERR_NOT_FOUND);
    /* Handle mit done(): result() verweist auf poll(). */
    read_result both = { 0, { NHAL_OK, 0, "" }, 0 };
    CHECK_OK(ar->submit(FILE_NAME, 0, 8, tmp, on_read, &both, &req));
    CHECK_OK(ar->wait(req, NHAL_FS_WAIT_FOREVER));
    CHECK(ar->result(req, &bytes).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(ar->poll(10) == 1 && both.calls == 1 && both.bytes == 8);
    /* Fehler über den Handle */
    CHECK_OK(ar->submit(DIR_NAME "/fehlt.bin", 0, 8, tmp, NULL, NULL, &req));
    CHECK_OK(ar->wait(req, NHAL_FS_WAIT_FOREVER));
    CHECK(ar->result(req, &bytes).code == NHAL_ERR_NOT_FOUND);
    /* Viele Handles, Abholen in umgekehrter Reihenfolge */
    nhal_fs_request many[10];
    unsigned char mb[10][10];
    for (int i = 0; i < 10; ++i) CHECK_OK(ar->submit(FILE_NAME, (uint64_t)i * 10, 10, mb[i], NULL, NULL, &many[i]));
    ar->drain(); /* wartet auch auf Handle-Aufträge, holt sie aber nicht ab */
    CHECK(ar->pending() == 10);
    for (int i = 9; i >= 0; --i) {
        CHECK_OK(ar->result(many[i], &bytes));
        CHECK(bytes == 10 && memcmp(mb[i], expect + i * 10, 10) == 0);
    }
    CHECK(ar->pending() == 0);
#ifndef __EMSCRIPTEN__
    CHECK(ar->io_threads() == 2);
    CHECK(ar->submit("https://example.invalid/x", 0, 8, tmp, NULL, NULL, &req).code == NHAL_ERR_UNSUPPORTED);
#else
    CHECK(ar->io_threads() == 0);
#endif
}

/* Abbrechen: jeder Auftrag ist danach entweder weg (OK, Puffer unberührt, done läuft nie) oder
 * lief schon (BUSY, Ergebnis kommt wie sonst). */
static void test_cancel_read(const nhal_fs_async_read_v2* ar) {
    CHECK(ar->struct_size >= sizeof(nhal_fs_async_read_v2));
    enum { M = 64 };
    static unsigned char bufs[M][16];
    memset(bufs, 0xEE, sizeof bufs);
    read_result res[M];
    nhal_fs_request req[M];
    memset(res, 0, sizeof res);
    for (int i = 0; i < M; ++i) CHECK_OK(ar->submit(FILE_NAME, (uint64_t)i * 10, 16, bufs[i], on_read, &res[i], &req[i]));
    int cancelled = 0, running = 0;
    bool busy[M];
    for (int i = M - 1; i >= 0; --i) {
        const nhal_status s = ar->cancel(req[i]);
        CHECK(s.code == NHAL_OK || s.code == NHAL_ERR_BUSY);
        busy[i] = s.code == NHAL_ERR_BUSY;
        if (busy[i]) ++running;
        else ++cancelled;
    }
    ar->drain();
    CHECK(ar->pending() == 0);
    for (int i = 0; i < M; ++i) {
        CHECK(res[i].calls == (busy[i] ? 1 : 0));
        if (!busy[i]) CHECK(ar->cancel(req[i]).code == NHAL_ERR_NOT_FOUND && bufs[i][0] == 0xEE && bufs[i][15] == 0xEE);
    }
    CHECK(cancelled > 0);
    CHECK(ar->cancel(0).code == NHAL_ERR_NOT_FOUND);
    /* Schon fertig: zu spät, das Ergebnis bleibt abholbar */
    unsigned char b[8];
    nhal_fs_request r = 0;
    CHECK_OK(ar->submit(FILE_NAME, 0, sizeof b, b, NULL, NULL, &r));
    CHECK_OK(ar->wait(r, NHAL_FS_WAIT_FOREVER));
    CHECK(ar->cancel(r).code == NHAL_ERR_BUSY);
    size_t bytes = 0;
    CHECK_OK(ar->result(r, &bytes));
    CHECK(bytes == sizeof b);
    CHECK(ar->pending() == 0);
    printf("fs_test: cancel – %d von %d Leseaufträgen abgebrochen, %d liefen schon\n", cancelled, M, running);
}

#define WRITE_NAME DIR_NAME "/schreib.txt"

static void on_write(void* user, nhal_status status, size_t bytes) { on_read(user, status, bytes); }

static void test_write(const nhal_fs_async_write_v1* aw, const nhal_fs_file_v1* fs) {
    /* Reihenfolge: anlegen, anhängen, dann vorne überschreiben. */
    read_result r1 = { 0, { NHAL_OK, 0, "" }, 0 }, r2 = r1;
    CHECK_OK(aw->submit(WRITE_NAME, 0, "Hallo", 5, NHAL_WRITE_CREATE | NHAL_WRITE_TRUNCATE, on_write, &r1, NULL));
    CHECK_OK(aw->submit(WRITE_NAME, 0, " Welt", 5, NHAL_WRITE_APPEND, on_write, &r2, NULL));
    nhal_fs_request req = 0;
    CHECK_OK(aw->submit(WRITE_NAME, 0, "J", 1, NHAL_WRITE_SYNC, NULL, NULL, &req));
    CHECK(r1.calls == 0 && r2.calls == 0);
    CHECK_OK(aw->wait(req, NHAL_FS_WAIT_FOREVER));
    size_t bytes = 0;
    CHECK_OK(aw->result(req, &bytes));
    CHECK(bytes == 1);
    aw->drain();
    CHECK(r1.calls == 1 && r1.bytes == 5 && r2.calls == 1 && r2.bytes == 5 && aw->pending() == 0);
    char got[16] = { 0 };
    nhal_file* f = NULL;
    CHECK_OK(fs->open(WRITE_NAME, NHAL_FILE_READ, &f));
    if (f) {
        size_t n = 0;
        CHECK_OK(fs->read(f, got, sizeof got - 1, &n));
        CHECK(n == 10);
        fs->close(f);
    }
    CHECK(strcmp(got, "Jallo Welt") == 0);
    printf("fs_test: async_write in Reihenfolge – \"%s\"\n", got);

    /* Fehler: Datei fehlt ohne CREATE, Ordner fehlt, falsche Flags, URL. */
    CHECK_OK(aw->submit(DIR_NAME "/neu.txt", 0, "x", 1, 0, NULL, NULL, &req));
    CHECK_OK(aw->wait(req, NHAL_FS_WAIT_FOREVER));
    CHECK(aw->result(req, &bytes).code == NHAL_ERR_NOT_FOUND);
    CHECK_OK(aw->submit(DIR_NAME "/fehlt/neu.txt", 0, "x", 1, NHAL_WRITE_CREATE, NULL, NULL, &req));
    CHECK_OK(aw->wait(req, NHAL_FS_WAIT_FOREVER));
    CHECK(aw->result(req, &bytes).code == NHAL_ERR_NOT_FOUND);
    CHECK(aw->submit(WRITE_NAME, 0, "x", 1, 0x100u, NULL, NULL, &req).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(aw->submit("url:x", 0, "x", 1, 0, NULL, NULL, &req).code == NHAL_ERR_UNSUPPORTED);
#ifndef __EMSCRIPTEN__
    CHECK(aw->io_threads() == 1);
#endif
    CHECK_OK(fs->remove(WRITE_NAME));

    /* Abbrechen: ein Thread schreibt der Reihe nach; der zweite Auftrag wartet hinter dem großen. */
    CHECK(aw->struct_size >= sizeof(nhal_fs_async_write_v1));
    enum { BIGW = 1 << 20 };
    unsigned char* big = (unsigned char*)calloc(BIGW, 1);
    CHECK(big != NULL);
    if (!big) return;
    nhal_fs_request first = 0, second = 0;
    CHECK_OK(aw->submit(WRITE_NAME, 0, big, BIGW, NHAL_WRITE_CREATE | NHAL_WRITE_TRUNCATE | NHAL_WRITE_SYNC, NULL, NULL, &first));
    CHECK_OK(aw->submit(WRITE_NAME, 0, "X", 1, NHAL_WRITE_APPEND, NULL, NULL, &second));
    const nhal_status cs = aw->cancel(second);
    CHECK(cs.code == NHAL_OK || cs.code == NHAL_ERR_BUSY);
    CHECK_OK(aw->wait(first, NHAL_FS_WAIT_FOREVER));
    CHECK_OK(aw->result(first, &bytes));
    if (cs.code == NHAL_ERR_BUSY) {
        CHECK_OK(aw->wait(second, NHAL_FS_WAIT_FOREVER));
        CHECK_OK(aw->result(second, &bytes));
    }
    nhal_file_stat st;
    CHECK_OK(fs->stat(WRITE_NAME, &st));
    CHECK(st.size == (uint64_t)BIGW + (cs.code == NHAL_OK ? 0u : 1u));
    CHECK(aw->cancel(second).code == NHAL_ERR_NOT_FOUND && aw->pending() == 0);
    free(big);
    printf("fs_test: cancel – Schreibauftrag hinter 1 MiB %s\n", cs.code == NHAL_OK ? "abgebrochen" : "lief schon");
    CHECK_OK(fs->remove(WRITE_NAME));
}

int main(void) {
    nhal_request req[] = {
        { NHAL_FEATURE_FS_FILE, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_FS_ASYNC_READ, 2u, NHAL_OPTIONAL },
        { NHAL_FEATURE_FS_ASYNC_WRITE, 1u, NHAL_OPTIONAL },
    };
    const nhal_manifest m = { req, 3 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_fs_file_v1* fs = nhal_get_fs_file_v1(ctx);
    CHECK(fs != NULL);
    if (!fs) return check_report("fs_test");

    test_file(fs);
    test_rename(fs);
    test_ext(fs);
    const nhal_fs_async_read_v2* ar = nhal_get_fs_async_read_v2(ctx);
    if (ar) test_async(ar);
    if (ar) test_cancel_read(ar);
    const nhal_fs_async_write_v1* aw = nhal_get_fs_async_write_v1(ctx);
    if (aw) test_write(aw, fs);

    CHECK_OK(fs->remove(FILE_NAME));
    CHECK_OK(fs->remove(DIR_NAME "/unter"));
    CHECK_OK(fs->remove(DIR_NAME));
    nhal_shutdown(ctx);
    return check_report(ar && aw ? "fs_test (file + async_read + async_write)" : "fs_test (file)");
}
