/*
 * ipc.local_socket – Windows (Named Pipes \\.\pipe\nhal-<name>, Bytemodus).
 *
 * Die Pipes laufen mit PIPE_NOWAIT: ConnectNamedPipe, ReadFile und WriteFile
 * kehren sofort zurück, wie die nicht blockierenden Sockets unter POSIX.
 * Der Server hält immer eine wartende Instanz bereit; accept() gibt sie als
 * Verbindung heraus, sobald ein Client da ist, und legt die nächste an.
 * FILE_FLAG_FIRST_PIPE_INSTANCE erkennt einen schon lauschenden Server.
 * wait() prüft in kurzen Abständen (1 ms), weil NOWAIT-Pipes kein Ereignis melden.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nhal/features/ipc/local_socket.h"
#include "nhal/nhal_backend.h"

#include <stdio.h>
#include <string.h>

#define PIPE_BUFFER 65536u

static const nhal_allocator* g_alloc;

struct nhal_ipc_socket {
    HANDLE pipe;
    bool server;
    bool closed; /* Gegenstelle weg */
    wchar_t name[96];
};

static bool valid_name(const char* n) {
    if (!n || !n[0]) return false;
    size_t len = 0;
    for (const char* p = n; *p; ++p, ++len) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return len <= 64;
}

static bool pipe_name(const char* name, wchar_t out[96]) {
    if (!valid_name(name)) return false;
    _snwprintf(out, 96, L"\\\\.\\pipe\\nhal-%hs", name);
    out[95] = 0;
    return true;
}

static nhal_ipc_socket* wrap(HANDLE h, bool server, const wchar_t* name) {
    nhal_ipc_socket* s = (nhal_ipc_socket*)g_alloc->alloc(g_alloc->user, sizeof *s, 16);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->pipe = h;
    s->server = server;
    if (name) wcsncpy(s->name, name, 95);
    return s;
}

static HANDLE new_instance(const wchar_t* name, bool first) {
    return CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, PIPE_BUFFER, PIPE_BUFFER, 0, NULL);
}

static nhal_status ls_listen(const char* name, nhal_ipc_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    wchar_t w[96];
    if (!pipe_name(name, w)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name: 1–64 Zeichen aus A–Z, a–z, 0–9, . _ -");
    const HANDLE h = new_instance(w, true);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED || e == ERROR_PIPE_BUSY)
            return nhal_status_error(NHAL_ERR_BUSY, "Unter diesem Namen lauscht schon ein Server");
        return nhal_status_error(NHAL_ERR_IO, "CreateNamedPipeW fehlgeschlagen");
    }
    if (!(*out = wrap(h, true, w))) {
        CloseHandle(h);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Socket");
    }
    return nhal_status_ok();
}

/* Wartet ein Client an der Instanz? (bei NOWAIT liefert ConnectNamedPipe sofort) */
static int pending_state(HANDLE pipe) {
    if (ConnectNamedPipe(pipe, NULL)) return 1;
    const DWORD e = GetLastError();
    if (e == ERROR_PIPE_CONNECTED) return 1;
    if (e == ERROR_NO_DATA) return 2; /* Client kam und ging wieder */
    return 0;                         /* ERROR_PIPE_LISTENING */
}

static nhal_status ls_accept(nhal_ipc_socket* srv, nhal_ipc_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!srv || !srv->server) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "accept braucht einen Server");
    const int st = pending_state(srv->pipe);
    if (st == 0) return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
    if (st == 2) { /* verlassene Instanz neu aufsetzen */
        DisconnectNamedPipe(srv->pipe);
        return nhal_status_error(NHAL_ERR_BUSY, "Gerade wartet niemand");
    }
    const HANDLE next = new_instance(srv->name, false);
    if (next == INVALID_HANDLE_VALUE) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Nächste Pipe-Instanz ließ sich nicht anlegen");
    nhal_ipc_socket* c = wrap(srv->pipe, false, NULL);
    if (!c) {
        CloseHandle(next);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verbindung");
    }
    srv->pipe = next;
    *out = c;
    return nhal_status_ok();
}

static nhal_status ls_connect(const char* name, nhal_ipc_socket** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    wchar_t w[96];
    if (!pipe_name(name, w)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Name: 1–64 Zeichen aus A–Z, a–z, 0–9, . _ -");
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(w, 1000))
        h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) return nhal_status_error(NHAL_ERR_NOT_FOUND, "Niemand lauscht unter diesem Namen");
        return nhal_status_error(NHAL_ERR_IO, "CreateFileW auf die Pipe fehlgeschlagen");
    }
    DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    SetNamedPipeHandleState(h, &mode, NULL, NULL);
    if (!(*out = wrap(h, false, NULL))) {
        CloseHandle(h);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Verbindung");
    }
    return nhal_status_ok();
}

static nhal_status closed(nhal_ipc_socket* s) {
    s->closed = true;
    return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Gegenstelle hat die Verbindung geschlossen");
}

static nhal_status ls_send(nhal_ipc_socket* s, const void* data, size_t size, size_t* sent) {
    if (sent) *sent = 0;
    if (!s || s->server || (size && !data)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Verbindung oder Daten fehlen");
    if (!size) return nhal_status_ok();
    if (s->closed) return closed(s);
    DWORD n = 0;
    const DWORD want = size > PIPE_BUFFER ? PIPE_BUFFER : (DWORD)size;
    if (!WriteFile(s->pipe, data, want, &n, NULL)) {
        const DWORD e = GetLastError();
        if (e == ERROR_NO_DATA || e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) return closed(s);
        return nhal_status_error(NHAL_ERR_IO, "WriteFile auf die Pipe fehlgeschlagen");
    }
    if (!n) return nhal_status_error(NHAL_ERR_BUSY, "Puffer voll – später erneut");
    if (sent) *sent = n;
    return nhal_status_ok();
}

static nhal_status ls_recv(nhal_ipc_socket* s, void* buf, size_t cap, size_t* got) {
    if (got) *got = 0;
    if (!s || s->server || !buf || !cap) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Verbindung oder Puffer fehlen");
    DWORD avail = 0;
    const DWORD big = cap > 0x7fffffffu ? 0x7fffffffu : (DWORD)cap;
    DWORD n = 0;
    if (!PeekNamedPipe(s->pipe, NULL, 0, NULL, &avail, NULL)) {
        /* Gegenstelle weg: übrig gebliebene Bytes trotzdem noch abholen. */
        if (ReadFile(s->pipe, buf, big, &n, NULL) && n) {
            if (got) *got = n;
            return nhal_status_ok();
        }
        return closed(s);
    }
    if (!avail) return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
    const DWORD want = big > avail ? avail : big;
    if (!ReadFile(s->pipe, buf, want, &n, NULL)) {
        const DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) return closed(s);
        if (e == ERROR_NO_DATA) return nhal_status_error(NHAL_ERR_BUSY, "Gerade nichts da");
        return nhal_status_error(NHAL_ERR_IO, "ReadFile auf der Pipe fehlgeschlagen");
    }
    if (got) *got = n;
    return nhal_status_ok();
}

static uint32_t ready_now(nhal_ipc_socket* s, uint32_t events) {
    uint32_t r = 0;
    if (s->server) {
        if ((events & NHAL_IPC_READABLE) && pending_state(s->pipe) == 1) r |= NHAL_IPC_READABLE;
        return r;
    }
    DWORD avail = 0;
    const BOOL ok = PeekNamedPipe(s->pipe, NULL, 0, NULL, &avail, NULL);
    if ((events & NHAL_IPC_READABLE) && (!ok || avail)) r |= NHAL_IPC_READABLE; /* geschlossen: recv() meldet es */
    if (events & NHAL_IPC_WRITABLE) r |= NHAL_IPC_WRITABLE; /* Bytemodus: Schreiben geht, solange Platz ist */
    return r;
}

static nhal_status ls_wait(nhal_ipc_socket* s, uint32_t events, uint64_t timeout_ns, uint32_t* ready) {
    if (ready) *ready = 0;
    if (!s || !events || (events & ~(uint32_t)(NHAL_IPC_READABLE | NHAL_IPC_WRITABLE)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Socket oder Ereignisse fehlen");
    const ULONGLONG start = GetTickCount64();
    const ULONGLONG limit = timeout_ns == UINT64_MAX ? ~0ull : (timeout_ns + 999999u) / 1000000u;
    for (;;) {
        const uint32_t r = ready_now(s, events);
        if (r) {
            if (ready) *ready = r;
            return nhal_status_ok();
        }
        if (GetTickCount64() - start >= limit) return nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen");
        Sleep(1);
    }
}

static void ls_close(nhal_ipc_socket* s) {
    if (!s) return;
    /* Kein FlushFileBuffers: das wartet, bis die Gegenstelle alles gelesen hat,
     * und blockiert ewig, wenn sie im selben Thread erst danach liest. Was schon
     * geschrieben ist, bleibt im Puffer der Pipe und kann noch gelesen werden. */
    CloseHandle(s->pipe);
    g_alloc->free(g_alloc->user, s, sizeof *s);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_ipc_local_socket_v1 table = {
    sizeof(nhal_ipc_local_socket_v1), ls_listen, ls_accept, ls_connect, ls_send, ls_recv, ls_wait, ls_close,
};

const nhal_feature_impl nhal_impl_ipc_local_socket = { 1u, feature_init, feature_shutdown, &table };
