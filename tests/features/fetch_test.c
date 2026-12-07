/*
 * fs.async_read im Web: url:-Pfade über fetch mit HTTP-Range. Läuft nur im
 * Browser sinnvoll (node hat keine Seite: dann wird UNAVAILABLE erwartet).
 * Die Datei nhal_range.txt legt tests/CMakeLists.txt an. Dazu ein laufendes
 * fetch, das cancel() abbricht: Es darf nicht mehr in seinen Puffer schreiben.
 */
#include "nhal/features/fs/async_read.h"
#include "check.h"

#include <emscripten.h>
#include <string.h>

static const nhal_fs_async_read_v2* R;
static nhal_context* g_ctx;
static nhal_fs_request g_mid, g_tail, g_past, g_missing, g_cancelled;
static char g_a[8], g_b[16], g_c[4], g_d[4], g_e[8];
static int g_frames;
static bool g_in_page;

static void finish(void) {
    emscripten_cancel_main_loop();
    nhal_shutdown(g_ctx);
    check_report("fetch_test");
}

/* Ergebnisse einzeln einsammeln: result() gibt den Handle frei. */
static nhal_fs_request* const g_reqs[4] = { &g_mid, &g_tail, &g_past, &g_missing };
static nhal_status g_status[4];
static size_t g_bytes[4];
static bool g_got[4];

static void frame(void) {
    int open = 0;
    for (int i = 0; i < 4; ++i) {
        if (g_got[i]) continue;
        const nhal_status s = R->result(*g_reqs[i], &g_bytes[i]);
        if (s.code == NHAL_ERR_BUSY) {
            ++open;
            continue;
        }
        g_status[i] = s;
        g_got[i] = true;
    }
    if (open) {
        if (++g_frames > 600) {
            fprintf(stderr, "fetch_test: %d fetch-Aufträge kamen nicht zurück\n", open);
            ++g_failures;
            finish();
        }
        return;
    }
    if (!g_in_page) { /* node: keine Seite für url: */
        for (int i = 0; i < 4; ++i) CHECK(g_status[i].code == NHAL_ERR_UNAVAILABLE);
        printf("fetch_test: ohne Seite – %s\n", g_status[0].reason);
        finish();
        return;
    }
    CHECK_OK(g_status[0]);
    CHECK(g_bytes[0] == 6 && memcmp(g_a, "ABCDEF", 6) == 0);
    CHECK_OK(g_status[1]);
    CHECK(g_bytes[1] == 6 && memcmp(g_b, "UVWXYZ", 6) == 0); /* endet vor dem Puffer */
    CHECK_OK(g_status[2]);
    CHECK(g_bytes[2] == 0); /* hinter dem Ende */
    CHECK(g_status[3].code == NHAL_ERR_NOT_FOUND);
    static const char untouched[8] = { '*', '*', '*', '*', '*', '*', '*', '*' };
    CHECK(memcmp(g_e, untouched, sizeof g_e) == 0); /* abgebrochenes fetch schrieb nicht */
    CHECK(R->pending() == 0);
    printf("fetch_test: HTTP-Range geprüft (Bereich, Dateiende, hinter dem Ende, 404, Abbruch)\n");
    finish();
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_FS_ASYNC_READ, 2u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &g_ctx));
    R = nhal_get_fs_async_read_v2(g_ctx);
    if (!R) return check_report("fetch_test");
    g_in_page = EM_ASM_INT({ return typeof location !== "undefined" && location.protocol.startsWith("http") ? 1 : 0; });
    CHECK_OK(R->submit("url:nhal_range.txt", 10, 6, g_a, NULL, NULL, &g_mid));
    CHECK_OK(R->submit("url:nhal_range.txt", 30, sizeof g_b, g_b, NULL, NULL, &g_tail));
    CHECK_OK(R->submit("url:nhal_range.txt", 1000, sizeof g_c, g_c, NULL, NULL, &g_past));
    CHECK_OK(R->submit("url:gibt_es_nicht.bin", 0, sizeof g_d, g_d, NULL, NULL, &g_missing));
    CHECK(R->wait(g_mid, 0).code == NHAL_ERR_BUSY); /* fetch braucht die Ereignisschleife */
    memset(g_e, '*', sizeof g_e);
    CHECK_OK(R->submit("url:nhal_range.txt", 0, sizeof g_e, g_e, NULL, NULL, &g_cancelled));
    R->wait(g_cancelled, 0); /* startet das fetch (ohne Seite: sofort fertig) */
    if (g_in_page) {
        CHECK_OK(R->cancel(g_cancelled));
        CHECK(R->cancel(g_cancelled).code == NHAL_ERR_NOT_FOUND);
    } else { /* schon fertig: zu spät, Ergebnis abholen */
        size_t n = 0;
        CHECK(R->cancel(g_cancelled).code == NHAL_ERR_BUSY);
        CHECK(R->result(g_cancelled, &n).code == NHAL_ERR_UNAVAILABLE);
        memset(g_e, '*', sizeof g_e);
    }
    emscripten_set_main_loop(frame, 0, false);
    return 0;
}
