/*
 * sys.stop_request: Gründe einschalten, abholen, warten mit Frist. Unter
 * macOS/Linux schickt sich der Test SIGTERM, SIGINT und SIGHUP selbst und
 * lebt weiter; unter Windows würde Strg+C die ganze Konsole treffen, dort
 * nur die Schnittstelle.
 */
#include "nhal/features/sys/stop_request.h"
#include "check.h"

#if !defined(_WIN32)
#include <signal.h>
#include <unistd.h>
#endif

int main(void) {
    const nhal_request req[] = { { NHAL_FEATURE_SYS_STOP_REQUEST, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    const nhal_sys_stop_request_v1* S = nhal_get_sys_stop_request_v1(ctx);
    CHECK(S != NULL);
    if (S) {
        const uint32_t sup = S->supported();
        uint32_t r = 99;
        CHECK_OK(S->take(&r));
        CHECK(r == 0);
        CHECK(S->wait(20000000ull, &r).code == NHAL_ERR_BUSY && r == 0);
        CHECK(S->enable(0).code == NHAL_ERR_INVALID_ARGUMENT);
#if defined(_WIN32)
        CHECK(sup == (NHAL_STOP_INTERRUPT | NHAL_STOP_CLOSE | NHAL_STOP_LOGOFF | NHAL_STOP_SHUTDOWN));
        CHECK(S->enable(NHAL_STOP_TERMINATE).code == NHAL_ERR_UNSUPPORTED);
        CHECK_OK(S->enable(sup));
        CHECK(S->wait(20000000ull, &r).code == NHAL_ERR_BUSY);
        CHECK_OK(S->disable(sup));
#else
        CHECK(sup == (NHAL_STOP_TERMINATE | NHAL_STOP_INTERRUPT | NHAL_STOP_HANGUP));
        CHECK(S->enable(NHAL_STOP_CLOSE).code == NHAL_ERR_UNSUPPORTED);
        CHECK_OK(S->enable(sup));
        kill(getpid(), SIGTERM); /* ohne NHAL wäre der Prozess jetzt weg */
        CHECK_OK(S->wait(2000000000ull, &r));
        CHECK(r == NHAL_STOP_TERMINATE);
        kill(getpid(), SIGINT);
        kill(getpid(), SIGHUP);
        kill(getpid(), SIGINT);
        usleep(50000);
        CHECK_OK(S->take(&r));
        CHECK(r == (NHAL_STOP_INTERRUPT | NHAL_STOP_HANGUP));
        CHECK_OK(S->take(&r));
        CHECK(r == 0);
        /* Nach disable gilt wieder das Standardverhalten; hier nur prüfen, dass ein
         * ignoriertes Signal (SIGHUP auf SIG_IGN gesetzt) nichts mehr meldet. */
        CHECK_OK(S->disable(NHAL_STOP_HANGUP));
        signal(SIGHUP, SIG_IGN);
        kill(getpid(), SIGHUP);
        usleep(20000);
        CHECK_OK(S->take(&r));
        CHECK(r == 0);
        CHECK_OK(S->disable(sup));
#endif
        printf("stop_request_test: unterstützt 0x%x, einschalten, abholen, warten\n", sup);
    }
    nhal_shutdown(ctx);
    return check_report("stop_request_test");
}
