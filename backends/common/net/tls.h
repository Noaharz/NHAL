/*
 * TLS-Client und -Server über einem verbundenen, nicht blockierenden Socket –
 * mit der TLS-Bibliothek des Systems (intern, für net.websocket und net.tls):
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
 *
 * Server (nur mit NHAL_TLS_SERVER vor dem Einbinden):
 *   tls_srv_new     Zertifikat und Schlüssel laden (einmal je Listener)
 *   tls_srv_free    wenn refs auf 0 fällt (Listener und Verbindungen zählen)
 *   tls_new_server  Server-Seite einer angenommenen Verbindung
 */
#ifndef NHAL_COMMON_NET_TLS_H
#define NHAL_COMMON_NET_TLS_H

#include <stdio.h>
#include <stdlib.h>

typedef struct nhal_tls nhal_tls;
#if defined(NHAL_TLS_SERVER)
typedef struct tls_srv tls_srv;
#if !defined(__linux__)
#include "common/net/tls_key.h"
#endif
#endif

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

#if defined(NHAL_TLS_SERVER)
struct tls_srv {
    long refs;
    CFArrayRef certs; /* Identität, danach Zwischenzertifikate */
};

static void tls_srv_free(tls_srv* v) {
    if (!v) return;
    if (v->certs) CFRelease(v->certs);
    g_alloc->free(g_alloc->user, v, sizeof *v);
}

/* Seit macOS 10.12 im System, in älteren SDK-Headern aber nicht deklariert. */
extern SecIdentityRef SecIdentityCreate(CFAllocatorRef allocator, SecCertificateRef certificate, SecKeyRef privateKey);

/* Privaten Schlüssel als SecKey; NULL + *why bei Fehler. */
static SecKeyRef st_load_key(const char* key_file, nhal_status* why) {
    size_t size = 0;
    char* pem = tls_read_file(key_file, &size);
    if (!pem) {
        *why = nhal_status_error(NHAL_ERR_NOT_FOUND, "key_file ließ sich nicht lesen");
        return NULL;
    }
    tls_key* k = (tls_key*)g_alloc->alloc(g_alloc->user, sizeof *k, _Alignof(tls_key));
    SecKeyRef key = NULL;
    *why = k ? tls_key_parse(pem, k) : nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Schlüssel");
    memset(pem, 0, size);
    tls_free_mem(pem);
    if (why->code) {
        if (k) g_alloc->free(g_alloc->user, k, sizeof *k);
        return NULL;
    }
    unsigned char raw[1 + 3 * 48];
    const unsigned char* bytes = k->pkcs1;
    size_t len = k->pkcs1_len;
    if (k->kind == TLS_KEY_EC) {
        len = tls_key_x963(k, raw, sizeof raw);
        bytes = raw;
    }
    CFDataRef data = len ? CFDataCreate(NULL, bytes, (CFIndex)len) : NULL;
    const void* keys[] = { kSecAttrKeyType, kSecAttrKeyClass };
    const void* vals[] = { k->kind == TLS_KEY_RSA ? kSecAttrKeyTypeRSA : kSecAttrKeyTypeECSECPrimeRandom, kSecAttrKeyClassPrivate };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, keys, vals, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (data && attrs) key = SecKeyCreateWithData(data, attrs, NULL);
    if (attrs) CFRelease(attrs);
    if (data) CFRelease(data);
    memset(raw, 0, sizeof raw);
    memset(k, 0, sizeof *k);
    g_alloc->free(g_alloc->user, k, sizeof *k);
    if (!key) *why = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "key_file: Schlüssel ließ sich nicht laden");
    return key;
}

static nhal_status tls_srv_new(const char* cert_file, const char* key_file, tls_srv** out) {
    *out = NULL;
    size_t size = 0;
    char* pem = tls_read_file(cert_file, &size);
    if (!pem) return nhal_status_error(NHAL_ERR_NOT_FOUND, "cert_file ließ sich nicht lesen");
    CFMutableArrayRef chain = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    unsigned char der[16384];
    size_t pos = 0, n;
    while (chain && (n = tls_next_der(pem, &pos, der, sizeof der)) > 0) {
        CFDataRef data = CFDataCreate(NULL, der, (CFIndex)n);
        SecCertificateRef cert = data ? SecCertificateCreateWithData(NULL, data) : NULL;
        if (cert) {
            CFArrayAppendValue(chain, cert);
            CFRelease(cert);
        }
        if (data) CFRelease(data);
    }
    tls_free_mem(pem);
    if (!chain || !CFArrayGetCount(chain)) {
        if (chain) CFRelease(chain);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "cert_file enthält kein Zertifikat");
    }
    nhal_status why = nhal_status_ok();
    SecKeyRef key = st_load_key(key_file, &why);
    if (!key) {
        CFRelease(chain);
        return why;
    }
    /* Öffentliche Schlüssel vergleichen; ältere macOS-Versionen prüfen das in SecIdentityCreate nicht. */
    SecCertificateRef leaf = (SecCertificateRef)CFArrayGetValueAtIndex(chain, 0);
    SecKeyRef cert_pub = SecCertificateCopyKey(leaf);
    SecKeyRef key_pub = SecKeyCopyPublicKey(key);
    CFDataRef a = cert_pub ? SecKeyCopyExternalRepresentation(cert_pub, NULL) : NULL;
    CFDataRef b = key_pub ? SecKeyCopyExternalRepresentation(key_pub, NULL) : NULL;
    const bool same = a && b && CFEqual(a, b);
    if (a) CFRelease(a);
    if (b) CFRelease(b);
    if (cert_pub) CFRelease(cert_pub);
    if (key_pub) CFRelease(key_pub);
    SecIdentityRef id = same ? SecIdentityCreate(NULL, leaf, key) : NULL;
    CFRelease(key);
    if (!id) {
        CFRelease(chain);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schlüssel passt nicht zum Zertifikat");
    }
    CFArraySetValueAtIndex(chain, 0, id); /* Blatt durch die Identität ersetzen */
    CFRelease(id);
    tls_srv* v = (tls_srv*)g_alloc->alloc(g_alloc->user, sizeof *v, _Alignof(tls_srv));
    if (!v) {
        CFRelease(chain);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den TLS-Server");
    }
    memset(v, 0, sizeof *v);
    v->certs = chain;
    *out = v;
    return nhal_status_ok();
}

static nhal_status tls_new_server(sock_t fd, tls_srv* v, nhal_tls** out) {
    *out = NULL;
    nhal_tls* t = (nhal_tls*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tls));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für TLS");
    memset(t, 0, sizeof *t);
    t->fd = fd;
    t->ctx = SSLCreateContext(NULL, kSSLServerSide, kSSLStreamType);
    if (!t->ctx || SSLSetIOFuncs(t->ctx, st_read, st_write) || SSLSetConnection(t->ctx, t) ||
        SSLSetCertificate(t->ctx, v->certs)) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SecureTransport ließ sich nicht einrichten");
    }
    SSLSetProtocolVersionMin(t->ctx, kTLSProtocol12);
    *out = t;
    return nhal_status_ok();
}
#endif /* NHAL_TLS_SERVER */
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
    /* Server (optional) */
    const void* (*server_method)(void);
    int (*use_chain)(void*, const char*);
    int (*use_key)(void*, const char*, int);
    int (*check_key)(const void*);
    void (*set_pw_cb)(void*, int (*)(char*, int, int, void*));
    int (*accept)(void*);
    void (*clear_err)(void);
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
    SYM(server_method, "TLS_server_method");
    SYM(use_chain, "SSL_CTX_use_certificate_chain_file");
    SYM(use_key, "SSL_CTX_use_PrivateKey_file");
    SYM(check_key, "SSL_CTX_check_private_key");
    SYM(set_pw_cb, "SSL_CTX_set_default_passwd_cb");
    SYM(accept, "SSL_accept");
    SYM(clear_err, "ERR_clear_error"); /* libcrypto, über die Abhängigkeit von libssl */
#undef SYM
    O.ok = O.method && O.ctx_new && O.ctx_free && O.ctx_ctrl && O.def_paths && O.load_loc && O.set_verify && O.ssl_new &&
           O.ssl_free && O.set_fd && O.ctrl && O.set1_host && O.connect && O.read && O.write && O.get_error && O.shutdown && O.version;
    return O.ok; /* die Bibliothek bleibt geladen */
}

struct nhal_tls {
    void* ctx;
    void* ssl;
    bool server;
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
    const int r = t->server ? O.accept(t->ssl) : O.connect(t->ssl);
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

#if defined(NHAL_TLS_SERVER)
struct tls_srv {
    long refs;
    void* ctx;
};

static void tls_srv_free(tls_srv* v) {
    if (!v) return;
    if (v->ctx) O.ctx_free(v->ctx);
    g_alloc->free(g_alloc->user, v, sizeof *v);
}

static int ossl_no_password(char* buf, int size, int rw, void* user) {
    (void)buf, (void)size, (void)rw, (void)user;
    return 0; /* nie nach einem Passwort fragen */
}

/* Lesbar? Verschlüsselter Schlüssel? 0 = in Ordnung. */
static nhal_status ossl_check_file(const char* path, bool key) {
    size_t size = 0;
    char* pem = tls_read_file(path, &size);
    if (!pem) return nhal_status_error(NHAL_ERR_NOT_FOUND, key ? "key_file ließ sich nicht lesen" : "cert_file ließ sich nicht lesen");
    const bool enc = key && (strstr(pem, "ENCRYPTED PRIVATE KEY") || strstr(pem, "Proc-Type: 4,ENCRYPTED"));
    memset(pem, 0, size);
    tls_free_mem(pem);
    if (enc) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Verschlüsselte Schlüssel werden nicht unterstützt");
    return nhal_status_ok();
}

static nhal_status tls_srv_new(const char* cert_file, const char* key_file, tls_srv** out) {
    *out = NULL;
    if (!ossl_load()) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "OpenSSL 3 (libssl.so.3) ist nicht installiert");
    if (!O.server_method || !O.use_chain || !O.use_key || !O.check_key || !O.set_pw_cb || !O.accept || !O.clear_err)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "OpenSSL ohne Server-Funktionen");
    nhal_status s = ossl_check_file(cert_file, false);
    if (s.code) return s;
    if ((s = ossl_check_file(key_file, true)).code) return s;
    tls_srv* v = (tls_srv*)g_alloc->alloc(g_alloc->user, sizeof *v, _Alignof(tls_srv));
    if (!v) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den TLS-Server");
    memset(v, 0, sizeof *v);
    v->ctx = O.ctx_new(O.server_method());
    if (!v->ctx) {
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SSL_CTX_new fehlgeschlagen");
    }
    O.set_pw_cb(v->ctx, ossl_no_password);
    O.ctx_ctrl(v->ctx, 123 /* SSL_CTRL_SET_MIN_PROTO_VERSION */, 0x0303 /* TLS 1.2 */, NULL);
    if (O.use_chain(v->ctx, cert_file) != 1) {
        O.clear_err(); /* sonst stören die Einträge später SSL_get_error */
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "cert_file enthält kein brauchbares Zertifikat");
    }
    if (O.use_key(v->ctx, key_file, 1 /* SSL_FILETYPE_PEM */) != 1 || O.check_key(v->ctx) != 1) {
        O.clear_err();
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schlüssel fehlt, ist beschädigt oder passt nicht zum Zertifikat");
    }
    *out = v;
    return nhal_status_ok();
}

static nhal_status tls_new_server(sock_t fd, tls_srv* v, nhal_tls** out) {
    *out = NULL;
    nhal_tls* t = (nhal_tls*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tls));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für TLS");
    memset(t, 0, sizeof *t);
    t->server = true;
    t->ssl = O.ssl_new(v->ctx); /* hält den Kontext selbst fest */
    if (!t->ssl || O.set_fd(t->ssl, fd) != 1) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SSL_new fehlgeschlagen");
    }
    *out = t;
    return nhal_status_ok();
}
#endif /* NHAL_TLS_SERVER */

/* ══ Windows: SChannel ════════════════════════════════════════════════ */
#elif defined(_WIN32)
#include "common/net/tls_schannel.h"
#endif

#endif /* NHAL_COMMON_NET_TLS_H */
