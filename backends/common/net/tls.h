/*
 * TLS-Client über einem verbundenen, nicht blockierenden Socket – mit der
 * TLS-Bibliothek des Systems (intern, für net.websocket und net.tls):
 *   macOS    SecureTransport (veraltet, aber vorhanden; ohne Socket-Wechsel)
 *   Linux    OpenSSL 3, zur Laufzeit geladen (libssl.so.3)
 *   Windows  SChannel (SSPI)
 * Geprüft werden Kette und Rechnername; ca_file fügt eigene Wurzeln hinzu.
 *
 * Einbinden nach common/net/sock.h und einem `g_alloc`.
 *   tls_new        nhal_status
 *   tls_handshake  1 = fertig, 0 = später weiter, -1 = Fehler
 *   tls_write      >0 Bytes, 0 = würde blockieren, -1 = Fehler
 *   tls_read       >0 Bytes, 0 = würde blockieren, -1 = Fehler oder Ende
 *   tls_version    nach dem Handshake 12 oder 13, sonst 0
 */
#ifndef NHAL_COMMON_NET_TLS_H
#define NHAL_COMMON_NET_TLS_H

#include <stdio.h>
#include <stdlib.h>

typedef struct nhal_tls nhal_tls;

/* PEM-Datei lesen (höchstens 1 MiB). Ergebnis mit tls_free_mem freigeben. */
static inline char* tls_read_file(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    char* d = (char*)g_alloc->alloc(g_alloc->user, (1u << 20) + 1u, 16);
    size_t n = d ? fread(d, 1, 1u << 20, f) : 0;
    fclose(f);
    if (!d) return NULL;
    d[n] = '\0';
    *size = n;
    return d;
}
static inline void tls_free_mem(char* d) {
    if (d) g_alloc->free(g_alloc->user, d, (1u << 20) + 1u);
}

/* Nächstes Zertifikat aus PEM als DER; *pos wandert weiter. 0 = keins mehr. */
static inline size_t tls_next_der(const char* pem, size_t* pos, unsigned char* out, size_t cap) {
    static const char begin[] = "-----BEGIN CERTIFICATE-----";
    const char* b = strstr(pem + *pos, begin);
    if (!b) return 0;
    const char* e = strstr(b, "-----END CERTIFICATE-----");
    if (!e) return 0;
    *pos = (size_t)(e - pem) + 25u;
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (const char* p = b + sizeof begin - 1; p < e; ++p) {
        const char c = *p;
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0) continue;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n < cap) out[n++] = (unsigned char)(acc >> bits);
        }
    }
    return n;
}

/* ══ macOS: SecureTransport ═══════════════════════════════════════════ */
#if defined(__APPLE__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Security/SecureTransport.h>
#include <Security/Security.h>

struct nhal_tls {
    SSLContextRef ctx;
    sock_t fd;
    CFArrayRef anchors; /* NULL = nur System */
};

static OSStatus st_read(SSLConnectionRef c, void* data, size_t* len) {
    const nhal_tls* t = (const nhal_tls*)c;
    size_t got = 0;
    while (got < *len) {
        const ssize_t n = recv(t->fd, (char*)data + got, *len - got, 0);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        *len = got;
        if (n == 0) return errSSLClosedGraceful;
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? errSSLWouldBlock : errSSLClosedAbort;
    }
    return noErr;
}

static OSStatus st_write(SSLConnectionRef c, const void* data, size_t* len) {
    const nhal_tls* t = (const nhal_tls*)c;
    size_t done = 0;
    while (done < *len) {
        const ssize_t n = send(t->fd, (const char*)data + done, *len - done, 0);
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        *len = done;
        return (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ? errSSLWouldBlock : errSSLClosedAbort;
    }
    return noErr;
}

static void tls_free(nhal_tls* t) {
    if (!t) return;
    if (t->ctx) {
        SSLClose(t->ctx);
        CFRelease(t->ctx);
    }
    if (t->anchors) CFRelease(t->anchors);
    g_alloc->free(g_alloc->user, t, sizeof *t);
}

static nhal_status tls_new(sock_t fd, const char* host, const char* ca_file, nhal_tls** out) {
    *out = NULL;
    nhal_tls* t = (nhal_tls*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tls));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für TLS");
    memset(t, 0, sizeof *t);
    t->fd = fd;
    if (ca_file) {
        size_t size = 0;
        char* pem = tls_read_file(ca_file, &size);
        if (!pem) {
            tls_free(t);
            return nhal_status_error(NHAL_ERR_NOT_FOUND, "ca_file ließ sich nicht lesen");
        }
        CFMutableArrayRef arr = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        unsigned char der[16384];
        size_t pos = 0, n;
        while ((n = tls_next_der(pem, &pos, der, sizeof der)) > 0) {
            CFDataRef data = CFDataCreate(NULL, der, (CFIndex)n);
            SecCertificateRef cert = data ? SecCertificateCreateWithData(NULL, data) : NULL;
            if (cert) {
                CFArrayAppendValue(arr, cert);
                CFRelease(cert);
            }
            if (data) CFRelease(data);
        }
        tls_free_mem(pem);
        if (!CFArrayGetCount(arr)) {
            CFRelease(arr);
            tls_free(t);
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ca_file enthält kein Zertifikat");
        }
        t->anchors = arr;
    }
    t->ctx = SSLCreateContext(NULL, kSSLClientSide, kSSLStreamType);
    if (!t->ctx || SSLSetIOFuncs(t->ctx, st_read, st_write) || SSLSetConnection(t->ctx, t) ||
        SSLSetPeerDomainName(t->ctx, host, strlen(host)) ||
        (t->anchors && SSLSetSessionOption(t->ctx, kSSLSessionOptionBreakOnServerAuth, true))) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SecureTransport ließ sich nicht einrichten");
    }
    SSLSetProtocolVersionMin(t->ctx, kTLSProtocol12);
    *out = t;
    return nhal_status_ok();
}

static int tls_handshake(nhal_tls* t) {
    for (;;) {
        const OSStatus s = SSLHandshake(t->ctx);
        if (s == noErr) return 1;
        if (s == errSSLWouldBlock) return 0;
        if (s != errSSLPeerAuthCompleted) return -1;
        /* eigene Wurzeln: Kette selbst prüfen (Rechnername steckt in der Policy) */
        SecTrustRef trust = NULL;
        if (SSLCopyPeerTrust(t->ctx, &trust) || !trust) return -1;
        SecTrustSetAnchorCertificates(trust, t->anchors);
        SecTrustSetAnchorCertificatesOnly(trust, false);
        const bool ok = SecTrustEvaluateWithError(trust, NULL);
        CFRelease(trust);
        if (!ok) return -1;
    }
}

static long tls_write(nhal_tls* t, const void* p, size_t n) {
    size_t done = 0;
    const OSStatus s = SSLWrite(t->ctx, p, n, &done);
    if (done) return (long)done;
    return s == errSSLWouldBlock ? 0 : -1;
}

static long tls_read(nhal_tls* t, void* p, size_t n) {
    size_t got = 0;
    const OSStatus s = SSLRead(t->ctx, p, n, &got);
    if (got) return (long)got;
    return s == errSSLWouldBlock ? 0 : -1;
}

static inline uint32_t tls_version(nhal_tls* t) {
    SSLProtocol p = kSSLProtocolUnknown;
    if (SSLGetNegotiatedProtocolVersion(t->ctx, &p)) return 0;
    return p == kTLSProtocol13 ? 13u : p == kTLSProtocol12 ? 12u : 0u;
}
#pragma clang diagnostic pop

/* ══ Linux: OpenSSL 3, zur Laufzeit ═══════════════════════════════════ */
#elif defined(__linux__)
#include <dlfcn.h>

static struct {
    bool tried, ok;
    const void* (*method)(void);
    void* (*ctx_new)(const void*);
    void (*ctx_free)(void*);
    long (*ctx_ctrl)(void*, int, long, void*);
    int (*def_paths)(void*);
    int (*load_loc)(void*, const char*, const char*);
    void (*set_verify)(void*, int, void*);
    void* (*ssl_new)(void*);
    void (*ssl_free)(void*);
    int (*set_fd)(void*, int);
    long (*ctrl)(void*, int, long, void*);
    int (*set1_host)(void*, const char*);
    int (*connect)(void*);
    int (*read)(void*, void*, int);
    int (*write)(void*, const void*, int);
    int (*get_error)(const void*, int);
    int (*shutdown)(void*);
    int (*version)(const void*);
} O;

static bool ossl_load(void) {
    if (O.tried) return O.ok;
    O.tried = true;
    void* lib = dlopen("libssl.so.3", RTLD_NOW);
    if (!lib) lib = dlopen("libssl.so", RTLD_NOW);
    if (!lib) return false;
#define SYM(field, name) *(void**)(&O.field) = dlsym(lib, name)
    SYM(method, "TLS_client_method");
    SYM(ctx_new, "SSL_CTX_new");
    SYM(ctx_free, "SSL_CTX_free");
    SYM(ctx_ctrl, "SSL_CTX_ctrl");
    SYM(def_paths, "SSL_CTX_set_default_verify_paths");
    SYM(load_loc, "SSL_CTX_load_verify_locations");
    SYM(set_verify, "SSL_CTX_set_verify");
    SYM(ssl_new, "SSL_new");
    SYM(ssl_free, "SSL_free");
    SYM(set_fd, "SSL_set_fd");
    SYM(ctrl, "SSL_ctrl");
    SYM(set1_host, "SSL_set1_host");
    SYM(connect, "SSL_connect");
    SYM(read, "SSL_read");
    SYM(write, "SSL_write");
    SYM(get_error, "SSL_get_error");
    SYM(shutdown, "SSL_shutdown");
    SYM(version, "SSL_version");
#undef SYM
    O.ok = O.method && O.ctx_new && O.ctx_free && O.ctx_ctrl && O.def_paths && O.load_loc && O.set_verify && O.ssl_new &&
           O.ssl_free && O.set_fd && O.ctrl && O.set1_host && O.connect && O.read && O.write && O.get_error && O.shutdown && O.version;
    return O.ok; /* die Bibliothek bleibt geladen */
}

struct nhal_tls {
    void* ctx;
    void* ssl;
};

static void tls_free(nhal_tls* t) {
    if (!t) return;
    if (t->ssl) {
        O.shutdown(t->ssl);
        O.ssl_free(t->ssl);
    }
    if (t->ctx) O.ctx_free(t->ctx);
    g_alloc->free(g_alloc->user, t, sizeof *t);
}

static nhal_status tls_new(sock_t fd, const char* host, const char* ca_file, nhal_tls** out) {
    *out = NULL;
    if (!ossl_load()) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "OpenSSL 3 (libssl.so.3) ist nicht installiert");
    nhal_tls* t = (nhal_tls*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tls));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für TLS");
    memset(t, 0, sizeof *t);
    t->ctx = O.ctx_new(O.method());
    if (!t->ctx) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SSL_CTX_new fehlgeschlagen");
    }
    O.def_paths(t->ctx);
    if (ca_file && O.load_loc(t->ctx, ca_file, NULL) != 1) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ca_file ließ sich nicht laden");
    }
    O.set_verify(t->ctx, 1 /* SSL_VERIFY_PEER */, NULL);
    O.ctx_ctrl(t->ctx, 123 /* SSL_CTRL_SET_MIN_PROTO_VERSION */, 0x0303 /* TLS 1.2 */, NULL);
    t->ssl = O.ssl_new(t->ctx);
    if (!t->ssl || O.set_fd(t->ssl, fd) != 1 || O.set1_host(t->ssl, host) != 1) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SSL_new fehlgeschlagen");
    }
    O.ctrl(t->ssl, 55 /* SSL_CTRL_SET_TLSEXT_HOSTNAME */, 0, (void*)host);
    *out = t;
    return nhal_status_ok();
}

static int tls_handshake(nhal_tls* t) {
    const int r = O.connect(t->ssl);
    if (r == 1) return 1;
    const int e = O.get_error(t->ssl, r);
    return (e == 2 || e == 3) ? 0 : -1; /* WANT_READ / WANT_WRITE */
}

static long tls_write(nhal_tls* t, const void* p, size_t n) {
    const int r = O.write(t->ssl, p, n > 0x40000000u ? 0x40000000 : (int)n);
    if (r > 0) return r;
    const int e = O.get_error(t->ssl, r);
    return (e == 2 || e == 3) ? 0 : -1;
}

static long tls_read(nhal_tls* t, void* p, size_t n) {
    const int r = O.read(t->ssl, p, n > 0x40000000u ? 0x40000000 : (int)n);
    if (r > 0) return r;
    const int e = O.get_error(t->ssl, r);
    return (e == 2 || e == 3) ? 0 : -1;
}

static inline uint32_t tls_version(nhal_tls* t) {
    const int v = O.version(t->ssl);
    return v == 0x0304 ? 13u : v == 0x0303 ? 12u : 0u;
}

/* ══ Windows: SChannel ════════════════════════════════════════════════ */
#elif defined(_WIN32)
#include "common/net/tls_schannel.h"
#endif

#endif /* NHAL_COMMON_NET_TLS_H */
