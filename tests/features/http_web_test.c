/*
 * net.http im Web: fetch() gegen den Testserver der Seite (nhal_range.txt
 * legt tests/CMakeLists.txt an): Statuscode, Kopfzeilen, Inhalt, 404, POST
 * (der Testserver beantwortet POST nicht mit 200, aber mit einem Statuscode)
 * und Fehlerwege. Ohne Seite (node) nur die Fehlerwege.
 */
#include "nhal/features/net/http.h"
#include "check.h"

#include <emscripten.h>
#include <stdio.h>
#include <string.h>

static const nhal_net_http_v1* H;
static nhal_context* g_ctx;
static nhal_http_request *g_ok, *g_missing, *g_post;
static char g_body[64];
static size_t g_size;
static int g_frames;

static void finish(void) {
    emscripten_cancel_main_loop();
    if (g_ok) H->close(g_ok);
    if (g_missing) H->close(g_missing);
    if (g_post) H->close(g_post);
    nhal_shutdown(g_ctx);
    check_report("http_test");
}

static nhal_http_request* start(const char* method, const char* url, const char* body) {
    nhal_http_request* r = NULL;
    const char* headers[] = { "X-Client: nhal-test", NULL };
    const nhal_http_desc d = { sizeof d, method, url, headers, body, body ? strlen(body) : 0, 0, NULL, 10000000000ull };
    CHECK_OK(H->start(&d, &r));
    return r;
}

static void frame(void) {
    if (++g_frames > 600) {
        CHECK(!"Zeit um: fetch kam nicht zurück");
        finish();
        return;
    }
    /* Inhalt lesen, bis vollständig */
    for (;;) {
        size_t got = 0;
        const nhal_status s = H->read(g_ok, g_body + g_size, sizeof g_body - 1 - g_size, &got);
        if (s.code == NHAL_OK && got) {
            g_size += got;
            continue;
        }
        if (s.code == NHAL_ERR_BUSY) return;
        CHECK_OK(s); /* OK mit 0 = Ende */
        break;
    }
    uint32_t code = 0, ready = 0;
    if (H->status(g_missing, &code).code == NHAL_ERR_BUSY || H->status(g_post, &code).code == NHAL_ERR_BUSY) return;
    CHECK_OK(H->status(g_ok, &code));
    CHECK(code == 200);
    g_body[g_size] = '\0';
    CHECK(strcmp(g_body, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") == 0);
    char len[16];
    size_t n = 0;
    CHECK_OK(H->header(g_ok, "Content-Length", len, sizeof len, &n));
    CHECK(strcmp(len, "36") == 0 && n == 2);
    CHECK(H->header(g_ok, "x-gibt-es-nicht", len, sizeof len, &n).code == NHAL_ERR_NOT_FOUND);
    CHECK_OK(H->wait(g_ok, NHAL_HTTP_HEADERS | NHAL_HTTP_BODY, 0, &ready));
    CHECK(ready == (NHAL_HTTP_HEADERS | NHAL_HTTP_BODY));
    CHECK_OK(H->status(g_missing, &code));
    CHECK(code == 404);
    CHECK_OK(H->status(g_post, &code));
    CHECK(code >= 200 && code < 600);
    printf("http_test: fetch – 200 mit Inhalt und Kopfzeilen, 404, POST (Status %u)\n", (unsigned)code);
    finish();
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_NET_HTTP, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    CHECK_OK(nhal_init(&info, &g_ctx));
    H = nhal_get_net_http_v1(g_ctx);
    if (!H) return check_report("http_test");
    nhal_http_request* r = NULL;
    const nhal_http_desc bad = { sizeof bad, NULL, "ftp://x/", NULL, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&bad, &r).code == NHAL_ERR_INVALID_ARGUMENT && !r);
    const nhal_http_desc ca = { sizeof ca, NULL, "https://localhost/", NULL, NULL, 0, 0, "ca.pem", 0 };
    CHECK(H->start(&ca, &r).code == NHAL_ERR_UNSUPPORTED && !r);
    const char* evil[] = { "X-A: 1\r\nX-B: 2", NULL };
    const nhal_http_desc inject = { sizeof inject, NULL, "http://localhost/", evil, NULL, 0, 0, NULL, 0 };
    CHECK(H->start(&inject, &r).code == NHAL_ERR_INVALID_ARGUMENT && !r);
    const bool in_page = EM_ASM_INT({ return typeof location !== "undefined" && location.protocol.startsWith("http") ? 1 : 0; });
    if (!in_page) {
        printf("http_test: ohne Seite (node) nur Fehlerwege\n");
        nhal_shutdown(g_ctx);
        return check_report("http_test");
    }
    char base[512];
    EM_ASM({ stringToUTF8(new URL(".", location.href).href, $0, $1); }, base, (int)sizeof base);
    char url[600];
    snprintf(url, sizeof url, "%snhal_range.txt", base);
    g_ok = start(NULL, url, NULL);
    uint32_t code = 0;
    CHECK(H->status(g_ok, &code).code == NHAL_ERR_BUSY); /* fetch braucht die Ereignisschleife */
    snprintf(url, sizeof url, "%sgibt_es_nicht.bin", base);
    g_missing = start("GET", url, NULL);
    snprintf(url, sizeof url, "%snhal_range.txt", base);
    g_post = start("POST", url, "hallo");
    emscripten_set_main_loop(frame, 0, false);
    return 0;
}
