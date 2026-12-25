/*
 * net.poll: Server, Verbindung und UDP-Socket in einem Poller; wait meldet
 * genau die bereiten, Frist und wake aus einem anderen Thread, modify und
 * remove, Kapazität 1 mit Fairness. Misst zum Schluss 1 KB hin und zurück
 * über Loopback (zwei Verbindungen im selben Poller).
 */
#include "nhal/features/net/poll.h"
#include "nhal/features/time/monotonic.h"
#include "check.h"

#include <string.h>

#if defined(_WIN32)
static HANDLE spawn_thread(DWORD(WINAPI* fn)(LPVOID), void* arg) { return CreateThread(NULL, 0, fn, arg, 0, NULL); }
static void join_thread(HANDLE h) {
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
}
#define THREAD_FN(name) static DWORD WINAPI name(LPVOID arg)
#define THREAD_RET return 0
typedef HANDLE thread_t;
#else
#include <pthread.h>
#include <unistd.h>
typedef pthread_t thread_t;
static thread_t spawn_thread(void* (*fn)(void*), void* arg) {
    pthread_t t;
    pthread_create(&t, NULL, fn, arg);
    return t;
}
static void join_thread(thread_t t) { pthread_join(t, NULL); }
#define THREAD_FN(name) static void* name(void* arg)
#define THREAD_RET return NULL
#endif

static const nhal_net_poll_v1* P;
static const nhal_net_socket_tcp_v1* T;
static const nhal_net_socket_udp_v1* U;
static const nhal_time_monotonic_v1* M;
static const uint64_t MS = 1000000ull;

THREAD_FN(waker) {
    usleep(100000);
    P->wake((nhal_net_poller*)arg);
    THREAD_RET;
}

/* Wartet bis zu 2 s, bis ein Ereignis für user kommt; gibt seine Bits zurück. */
static uint32_t wait_for(nhal_net_poller* p, void* user) {
    for (int i = 0; i < 20; ++i) {
        nhal_net_poll_event ev[8];
        size_t n = 0;
        const nhal_status s = P->wait(p, ev, 8, 100 * MS, &n);
        if (s.code == NHAL_ERR_BUSY) continue;
        CHECK_OK(s);
        for (size_t k = 0; k < n; ++k) {
            if (ev[k].user == user) return ev[k].events;
        }
    }
    return 0;
}

static void send_all(nhal_tcp_socket* s, const void* data, size_t size) {
    size_t done = 0;
    while (done < size) {
        size_t sent = 0;
        const nhal_status st = T->send(s, (const char*)data + done, size - done, &sent);
        if (st.code == NHAL_ERR_BUSY) continue;
        CHECK_OK(st);
        if (st.code != NHAL_OK) return;
        done += sent;
    }
}

static void basics(void) {
    nhal_net_address bind;
    CHECK_OK(T->parse_address("127.0.0.1:0", &bind));
    nhal_tcp_socket *srv = NULL, *cli = NULL, *conn = NULL;
    CHECK_OK(T->listen(&bind, 0, &srv));
    nhal_net_address at;
    CHECK_OK(T->local_address(srv, &at));
    nhal_udp_socket* u = NULL;
    CHECK_OK(U->open(&bind, &u));
    nhal_net_address uat;
    CHECK_OK(U->local_address(u, &uat));
    nhal_net_poller* p = NULL;
    CHECK_OK(P->create(&p));
    if (!srv || !u || !p) return;
    int tag_srv, tag_cli, tag_conn, tag_udp;
    CHECK_OK(P->add_tcp(p, srv, NHAL_POLL_READABLE, &tag_srv));
    CHECK_OK(P->add_udp(p, u, NHAL_POLL_READABLE, &tag_udp));
    CHECK(P->add_tcp(p, srv, NHAL_POLL_READABLE, &tag_srv).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(P->add_udp(p, u, NHAL_POLL_ERROR, &tag_udp).code == NHAL_ERR_INVALID_ARGUMENT);

    /* Nichts bereit: Frist */
    nhal_net_poll_event ev[4];
    size_t n = 9;
    CHECK(P->wait(p, ev, 4, 30 * MS, &n).code == NHAL_ERR_BUSY && n == 0);
    CHECK(P->wait(p, ev, 0, 0, &n).code == NHAL_ERR_INVALID_ARGUMENT);

    /* wake aus einem anderen Thread beendet ein Warten ohne Frist */
    const uint64_t t0 = M->now_ns();
    thread_t th = spawn_thread(waker, p);
    CHECK_OK(P->wait(p, ev, 4, UINT64_MAX, &n));
    CHECK(n == 0);
    join_thread(th);
    CHECK(M->now_ns() - t0 < 5000 * MS);
    CHECK_OK(P->wake(p)); /* vorab geweckt: nächstes wait kehrt sofort zurück */
    CHECK_OK(P->wait(p, ev, 4, 2000 * MS, &n));
    CHECK(n == 0);

    /* Verbindung: Server wird lesbar, Client schreibbar */
    CHECK_OK(T->connect(&at, &cli));
    if (!cli) return;
    CHECK_OK(P->add_tcp(p, cli, NHAL_POLL_WRITABLE, &tag_cli));
    CHECK((wait_for(p, &tag_cli) & NHAL_POLL_WRITABLE) != 0);
    CHECK((wait_for(p, &tag_srv) & NHAL_POLL_READABLE) != 0);
    CHECK_OK(T->accept(srv, &conn, NULL));
    if (!conn) return;
    CHECK_OK(P->modify(p, cli, 0, &tag_cli)); /* nichts mehr verlangt */
    CHECK_OK(P->add_tcp(p, conn, NHAL_POLL_READABLE, &tag_conn));
    send_all(cli, "hallo", 5);
    CHECK(wait_for(p, &tag_conn) == NHAL_POLL_READABLE);
    char buf[16];
    size_t got = 0;
    CHECK_OK(T->recv(conn, buf, sizeof buf, &got));
    CHECK(got == 5);

    /* UDP */
    CHECK_OK(U->send_to(u, &uat, "dg", 2));
    CHECK(wait_for(p, &tag_udp) == NHAL_POLL_READABLE);
    nhal_udp_datagram d;
    CHECK_OK(U->recv_from(u, buf, sizeof buf, &d));
    CHECK(d.received && d.size == 2);

    /* Kapazität 1 und Fairness: zwei bereite kommen abwechselnd */
    CHECK_OK(U->send_to(u, &uat, "a", 1));
    send_all(cli, "b", 1);
    usleep(50000);
    void* seen[2] = { NULL, NULL };
    for (int i = 0; i < 2; ++i) {
        CHECK_OK(P->wait(p, ev, 1, 1000 * MS, &n));
        CHECK(n == 1);
        if (n == 1) seen[i] = ev[0].user;
    }
    CHECK(seen[0] && seen[1] && seen[0] != seen[1]);
    CHECK_OK(U->recv_from(u, buf, sizeof buf, &d));
    CHECK_OK(T->recv(conn, buf, sizeof buf, &got));

    /* Gegenstelle schließt: lesbar, recv meldet das Ende */
    CHECK_OK(P->remove(p, cli));
    CHECK(P->remove(p, cli).code == NHAL_ERR_NOT_FOUND);
    CHECK(P->modify(p, cli, NHAL_POLL_READABLE, NULL).code == NHAL_ERR_NOT_FOUND);
    T->close(cli);
    CHECK((wait_for(p, &tag_conn) & NHAL_POLL_READABLE) != 0);
    CHECK(T->recv(conn, buf, sizeof buf, &got).code == NHAL_ERR_UNAVAILABLE);

    CHECK_OK(P->remove(p, conn));
    CHECK_OK(P->remove(p, srv));
    CHECK_OK(P->remove(p, u));
    P->destroy(p);
    T->close(conn);
    T->close(srv);
    U->close(u);
    printf("poll_test: Server, Verbindung, UDP, Frist, wake, modify/remove, Fairness\n");
}

/* 1 KB hin und zurück: Client schickt, Server-Seite schickt zurück, alles über einen Poller. */
static void round_trips(void) {
    nhal_net_address bind, at;
    CHECK_OK(T->parse_address("127.0.0.1:0", &bind));
    nhal_tcp_socket *srv = NULL, *cli = NULL, *conn = NULL;
    CHECK_OK(T->listen(&bind, 0, &srv));
    CHECK_OK(T->local_address(srv, &at));
    CHECK_OK(T->connect(&at, &cli));
    for (int i = 0; i < 200 && !conn; ++i) {
        if (T->accept(srv, &conn, NULL).code == NHAL_ERR_BUSY) usleep(1000);
    }
    if (!conn || !cli) return;
    T->set_nodelay(cli, true);
    T->set_nodelay(conn, true);
    nhal_net_poller* p = NULL;
    CHECK_OK(P->create(&p));
    int tc, ts;
    P->add_tcp(p, cli, NHAL_POLL_READABLE, &tc);
    P->add_tcp(p, conn, NHAL_POLL_READABLE, &ts);
    static char msg[1024], in[4096];
    memset(msg, 'x', sizeof msg);
    const int rounds = 2000;
    const uint64_t t0 = M->now_ns();
    for (int r = 0; r < rounds; ++r) {
        send_all(cli, msg, sizeof msg);
        size_t at_srv = 0, at_cli = 0;
        while (at_cli < sizeof msg) {
            nhal_net_poll_event ev[2];
            size_t n = 0;
            if (P->wait(p, ev, 2, 2000 * MS, &n).code != NHAL_OK) {
                CHECK(!"Zeit um beim Hin und Zurück");
                return;
            }
            for (size_t k = 0; k < n; ++k) {
                size_t got = 0;
                if (ev[k].user == &ts && T->recv(conn, in, sizeof in, &got).code == NHAL_OK) {
                    send_all(conn, in, got);
                    at_srv += got;
                } else if (ev[k].user == &tc && T->recv(cli, in, sizeof in, &got).code == NHAL_OK) {
                    at_cli += got;
                }
            }
        }
        (void)at_srv;
    }
    const double us = (double)(M->now_ns() - t0) / 1000.0 / rounds;
    printf("poll_test: 1 KB hin und zurück über Loopback: %.1f µs im Mittel (%d Runden)\n", us, rounds);
    P->destroy(p);
    T->close(cli);
    T->close(conn);
    T->close(srv);
}

int main(void) {
    const nhal_request req[] = {
        { NHAL_FEATURE_NET_POLL, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_NET_SOCKET_TCP, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_NET_SOCKET_UDP, 1u, NHAL_REQUIRED },
        { NHAL_FEATURE_TIME_MONOTONIC, 1u, NHAL_REQUIRED },
    };
    const nhal_manifest m = { req, 4 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    P = nhal_get_net_poll_v1(ctx);
    T = nhal_get_net_socket_tcp_v1(ctx);
    U = nhal_get_net_socket_udp_v1(ctx);
    M = nhal_get_time_monotonic_v1(ctx);
    CHECK(P && T && U && M);
    if (P && T && U && M) {
        basics();
        round_trips();
    }
    nhal_shutdown(ctx);
    return check_report("poll_test");
}
