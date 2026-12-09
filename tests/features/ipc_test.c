/*
 * ipc.local_socket: Server und Client im selben Prozess (nicht blockierend,
 * abwechselnd bedient): Verbinden, Annehmen, Ping/Pong, 1 MiB in beide
 * Richtungen, Schließen der Gegenstelle, Namensregeln, doppeltes listen.
 */
#include "nhal/features/ipc/local_socket.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <process.h>
#define getpid _getpid
#else
#ifndef _WIN32
#include <unistd.h>
#endif
#endif

static const nhal_ipc_local_socket_v1* L;

enum { BIG = 1 << 20 };

static void pump(nhal_ipc_socket* from, nhal_ipc_socket* to, const unsigned char* src, unsigned char* dst) {
    size_t sent = 0, got = 0;
    int rounds = 0;
    while (got < BIG && rounds++ < 1000000) {
        if (sent < BIG) {
            size_t n = 0;
            const nhal_status s = L->send(from, src + sent, BIG - sent, &n);
            CHECK(s.code == NHAL_OK || s.code == NHAL_ERR_BUSY);
            sent += n;
        }
        size_t n = 0;
        const nhal_status r = L->recv(to, dst + got, BIG - got, &n);
        CHECK(r.code == NHAL_OK || r.code == NHAL_ERR_BUSY);
        got += n;
    }
    CHECK(got == BIG && memcmp(src, dst, BIG) == 0);
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_IPC_LOCAL_SOCKET, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    L = nhal_get_ipc_local_socket_v1(ctx);
    if (!L) return check_report("ipc_test");

    char name[64];
    snprintf(name, sizeof name, "ipc-test-%ld", (long)getpid());
    nhal_ipc_socket *srv = NULL, *srv2 = NULL, *cli = NULL, *con = NULL, *none = NULL;

    CHECK(L->listen("../böse", &none).code == NHAL_ERR_INVALID_ARGUMENT && !none);
    CHECK(L->connect("gibt-es-nicht-4711", &none).code == NHAL_ERR_NOT_FOUND && !none);
    CHECK_OK(L->listen(name, &srv));
    if (!srv) return check_report("ipc_test");
    CHECK(L->listen(name, &srv2).code == NHAL_ERR_BUSY && !srv2);
    CHECK(L->accept(srv, &con).code == NHAL_ERR_BUSY && !con);

    CHECK_OK(L->connect(name, &cli));
    uint32_t ready = 0;
    CHECK_OK(L->wait(srv, NHAL_IPC_READABLE, 1000000000ull, &ready));
    CHECK(ready == NHAL_IPC_READABLE);
    CHECK_OK(L->accept(srv, &con));
    if (!cli || !con) return check_report("ipc_test");

    char buf[16];
    size_t n = 0;
    CHECK(L->recv(con, buf, sizeof buf, &n).code == NHAL_ERR_BUSY && n == 0);
    CHECK_OK(L->send(cli, "ping", 4, &n));
    CHECK(n == 4);
    CHECK_OK(L->wait(con, NHAL_IPC_READABLE, 1000000000ull, &ready));
    CHECK_OK(L->recv(con, buf, sizeof buf, &n));
    CHECK(n == 4 && memcmp(buf, "ping", 4) == 0);
    CHECK_OK(L->send(con, "pong", 4, &n));
    CHECK_OK(L->wait(cli, NHAL_IPC_READABLE | NHAL_IPC_WRITABLE, 1000000000ull, &ready));
    CHECK(ready & NHAL_IPC_WRITABLE);
    CHECK_OK(L->wait(cli, NHAL_IPC_READABLE, 1000000000ull, &ready));
    CHECK_OK(L->recv(cli, buf, sizeof buf, &n));
    CHECK(n == 4 && memcmp(buf, "pong", 4) == 0);
    CHECK(L->wait(cli, NHAL_IPC_READABLE, 5000000ull, &ready).code == NHAL_ERR_BUSY); /* 5 ms, nichts da */

    unsigned char* a = (unsigned char*)malloc(BIG);
    unsigned char* b = (unsigned char*)malloc(BIG);
    if (a && b) {
        for (int i = 0; i < BIG; ++i) a[i] = (unsigned char)(i * 31 + 7);
        pump(cli, con, a, b);
        memset(b, 0, BIG);
        pump(con, cli, a, b);
    }
    free(a);
    free(b);

    /* Senden und sofort schließen (ein Thread): close() darf nicht warten, bis
     * die Gegenstelle liest, und die Bytes müssen danach noch ankommen. */
    CHECK_OK(L->send(cli, "tschau", 6, &n));
    CHECK(n == 6);
    L->close(cli);
    char last[16];
    size_t have = 0;
    nhal_status rs = { 0 };
    for (int i = 0; i < 1000 && have < sizeof last; ++i) {
        CHECK_OK(L->wait(con, NHAL_IPC_READABLE, 1000000000ull, &ready));
        rs = L->recv(con, last + have, sizeof last - have, &n);
        if (rs.code) break;
        have += n;
    }
    CHECK(rs.code == NHAL_ERR_UNAVAILABLE && have == 6 && memcmp(last, "tschau", 6) == 0);
    CHECK(L->recv(con, buf, sizeof buf, &n).code == NHAL_ERR_UNAVAILABLE);
    CHECK(L->send(con, "x", 1, &n).code == NHAL_ERR_UNAVAILABLE); /* kein SIGPIPE */
    L->close(con);
    L->close(srv);
    CHECK(L->connect(name, &none).code == NHAL_ERR_NOT_FOUND); /* Name ist frei */
    printf("ipc_test: Verbinden, Ping/Pong, 2 × 1 MiB, Schließen, Namensregeln geprüft\n");
    nhal_shutdown(ctx);
    return check_report("ipc_test");
}
