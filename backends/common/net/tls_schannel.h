/*
 * TLS-Client für Windows über SChannel (SSPI); eingebunden aus tls.h.
 *
 * TLS 1.2 und 1.3 über SCH_CREDENTIALS (ab Windows 10 1809); ältere Systeme
 * fallen auf SCHANNEL_CRED mit TLS 1.2 zurück. Nachrichten nach dem
 * Handshake (TLS 1.3 schickt so Session-Tickets) meldet DecryptMessage als
 * SEC_I_RENEGOTIATE; sie gehen zurück an InitializeSecurityContext. Ohne ca_file prüft
 * SChannel Kette und Rechnername selbst; mit ca_file prüft NHAL beides gegen
 * die eigenen Wurzeln (Kette mit exklusiver Wurzel, Policy SSL).
 */
#define SECURITY_WIN32
#ifndef SCHANNEL_USE_BLACKLISTS
#define SCHANNEL_USE_BLACKLISTS /* sonst fehlen SCH_CREDENTIALS und TLS_PARAMETERS */
#endif
#include <security.h>
#include <subauth.h> /* UNICODE_STRING für TLS_PARAMETERS */
#include <schannel.h>
#include <wincrypt.h>

enum { TLS_ENC_CAP = 16384 + 2048 + 512, TLS_OUT_CAP = 16384 + 2048 + 512 };

struct nhal_tls {
    sock_t fd;
    CredHandle cred;
    CtxtHandle ctx;
    bool have_cred, have_ctx, done, verified;
    SecPkgContext_StreamSizes sizes;
    HCERTSTORE anchors;
    char host[256];
    unsigned char enc[TLS_ENC_CAP]; /* empfangen, noch verschlüsselt */
    size_t enc_len;
    unsigned char plain[TLS_ENC_CAP]; /* entschlüsselt, noch nicht abgeholt */
    size_t plain_off, plain_len;
    unsigned char out[TLS_OUT_CAP]; /* noch zu senden */
    size_t out_off, out_len;
    bool eof;
};

static void tls_free(nhal_tls* t) {
    if (!t) return;
    if (t->have_ctx) DeleteSecurityContext(&t->ctx);
    if (t->have_cred) FreeCredentialsHandle(&t->cred);
    if (t->anchors) CertCloseStore(t->anchors, 0);
    g_alloc->free(g_alloc->user, t, sizeof *t);
}

/* Ausstehende Bytes senden; true = alles raus. false + eof bei Fehler. */
static bool sch_flush(nhal_tls* t) {
    while (t->out_off < t->out_len) {
        const int n = send(t->fd, (const char*)t->out + t->out_off, (int)(t->out_len - t->out_off), 0);
        if (n > 0) {
            t->out_off += (size_t)n;
            continue;
        }
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) return false;
        t->eof = true;
        return false;
    }
    t->out_off = t->out_len = 0;
    return true;
}

static bool sch_queue(nhal_tls* t, const void* p, size_t n) {
    if (t->out_len + n > (size_t)TLS_OUT_CAP) return false;
    memcpy(t->out + t->out_len, p, n);
    t->out_len += n;
    return true;
}

/* Liest, was der Socket hat, ans Ende von enc. -1 = Ende/Fehler, sonst Bytes. */
static int sch_fill(nhal_tls* t) {
    if (t->enc_len >= (size_t)TLS_ENC_CAP) return 0;
    const int n = recv(t->fd, (char*)t->enc + t->enc_len, (int)(TLS_ENC_CAP - t->enc_len), 0);
    if (n > 0) {
        t->enc_len += (size_t)n;
        return n;
    }
    if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) return 0;
    t->eof = true;
    return -1;
}

static nhal_status tls_new(sock_t fd, const char* host, const char* ca_file, nhal_tls** out) {
    *out = NULL;
    nhal_tls* t = (nhal_tls*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tls));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für TLS");
    memset(t, 0, sizeof *t);
    t->fd = fd;
    snprintf(t->host, sizeof t->host, "%s", host);
    if (ca_file) {
        size_t size = 0;
        char* pem = tls_read_file(ca_file, &size);
        if (!pem) {
            tls_free(t);
            return nhal_status_error(NHAL_ERR_NOT_FOUND, "ca_file ließ sich nicht lesen");
        }
        t->anchors = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
        unsigned char der[16384];
        size_t pos = 0, n, count = 0;
        while (t->anchors && (n = tls_next_der(pem, &pos, der, sizeof der)) > 0) {
            if (CertAddEncodedCertificateToStore(t->anchors, X509_ASN_ENCODING, der, (DWORD)n, CERT_STORE_ADD_ALWAYS, NULL))
                ++count;
        }
        tls_free_mem(pem);
        if (!count) {
            tls_free(t);
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "ca_file enthält kein Zertifikat");
        }
    }
    const DWORD vflags = SCH_USE_STRONG_CRYPTO | SCH_CRED_NO_DEFAULT_CREDS |
                         (t->anchors ? SCH_CRED_MANUAL_CRED_VALIDATION : SCH_CRED_AUTO_CRED_VALIDATION);
    TimeStamp expiry;
    SECURITY_STATUS r = SEC_E_UNSUPPORTED_FUNCTION;
#if defined(SCH_CREDENTIALS_VERSION) && defined(SP_PROT_TLS1_3_CLIENT)
    TLS_PARAMETERS tp;
    memset(&tp, 0, sizeof tp);
    tp.grbitDisabledProtocols = (DWORD) ~(SP_PROT_TLS1_2_CLIENT | SP_PROT_TLS1_3_CLIENT);
    SCH_CREDENTIALS cr;
    memset(&cr, 0, sizeof cr);
    cr.dwVersion = SCH_CREDENTIALS_VERSION;
    cr.dwFlags = vflags;
    cr.cTlsParameters = 1;
    cr.pTlsParameters = &tp;
    r = AcquireCredentialsHandleA(NULL, (LPSTR)UNISP_NAME_A, SECPKG_CRED_OUTBOUND, NULL, &cr, NULL, NULL, &t->cred, &expiry);
#endif
    if (r != SEC_E_OK) { /* älteres Windows oder SDK: nur TLS 1.2 */
        SCHANNEL_CRED sc;
        memset(&sc, 0, sizeof sc);
        sc.dwVersion = SCHANNEL_CRED_VERSION;
        sc.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
        sc.dwFlags = vflags;
        r = AcquireCredentialsHandleA(NULL, (LPSTR)UNISP_NAME_A, SECPKG_CRED_OUTBOUND, NULL, &sc, NULL, NULL, &t->cred,
                                      &expiry);
    }
    if (r != SEC_E_OK) {
        tls_free(t);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "SChannel: AcquireCredentialsHandle fehlgeschlagen");
    }
    t->have_cred = true;
    *out = t;
    return nhal_status_ok();
}

/* Kette und Rechnername gegen die eigenen Wurzeln prüfen. */
static bool sch_verify(nhal_tls* t) {
    PCCERT_CONTEXT server = NULL;
    if (QueryContextAttributes(&t->ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &server) != SEC_E_OK || !server) return false;
    CERT_CHAIN_ENGINE_CONFIG ec;
    memset(&ec, 0, sizeof ec);
    ec.cbSize = sizeof ec;
    ec.hExclusiveRoot = t->anchors;
    HCERTCHAINENGINE engine = NULL;
    bool ok = false;
    if (CertCreateCertificateChainEngine(&ec, &engine)) {
        CERT_CHAIN_PARA para;
        memset(&para, 0, sizeof para);
        para.cbSize = sizeof para;
        PCCERT_CHAIN_CONTEXT chain = NULL;
        if (CertGetCertificateChain(engine, server, NULL, server->hCertStore, &para, 0, NULL, &chain)) {
            wchar_t wide[256];
            MultiByteToWideChar(CP_UTF8, 0, t->host, -1, wide, 256);
            SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl;
            memset(&ssl, 0, sizeof ssl);
            ssl.cbSize = sizeof ssl;
            ssl.dwAuthType = AUTHTYPE_SERVER;
            ssl.pwszServerName = wide;
            CERT_CHAIN_POLICY_PARA pp;
            memset(&pp, 0, sizeof pp);
            pp.cbSize = sizeof pp;
            pp.pvExtraPolicyPara = &ssl;
            CERT_CHAIN_POLICY_STATUS st;
            memset(&st, 0, sizeof st);
            st.cbSize = sizeof st;
            ok = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &pp, &st) && st.dwError == 0;
            CertFreeCertificateChain(chain);
        }
        CertFreeCertificateChainEngine(engine);
    }
    CertFreeCertificateContext(server);
    return ok;
}

static int tls_handshake(nhal_tls* t) {
    const DWORD flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                        ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;
    for (;;) {
        if (!sch_flush(t)) return t->eof ? -1 : 0;
        if (t->done) return 1;
        SecBuffer outb = { 0, SECBUFFER_TOKEN, NULL };
        SecBufferDesc outd = { SECBUFFER_VERSION, 1, &outb };
        DWORD attr = 0;
        TimeStamp expiry;
        SECURITY_STATUS r;
        if (!t->have_ctx) {
            r = InitializeSecurityContextA(&t->cred, NULL, t->host, flags, 0, 0, NULL, 0, &t->ctx, &outd, &attr, &expiry);
            if (r != SEC_I_CONTINUE_NEEDED) return -1;
            t->have_ctx = true;
        } else {
            if (sch_fill(t) < 0 && !t->enc_len) return -1;
            if (!t->enc_len) return 0;
            SecBuffer inb[2] = { { (ULONG)t->enc_len, SECBUFFER_TOKEN, t->enc }, { 0, SECBUFFER_EMPTY, NULL } };
            SecBufferDesc ind = { SECBUFFER_VERSION, 2, inb };
            r = InitializeSecurityContextA(&t->cred, &t->ctx, t->host, flags, 0, 0, &ind, 0, NULL, &outd, &attr, &expiry);
            if (r == SEC_E_INCOMPLETE_MESSAGE) {
                if (outb.pvBuffer) FreeContextBuffer(outb.pvBuffer);
                if (t->eof) return -1;
                return 0;
            }
            if (r != SEC_E_OK && r != SEC_I_CONTINUE_NEEDED) {
                if (outb.pvBuffer) FreeContextBuffer(outb.pvBuffer);
                return -1;
            }
            /* Nicht verbrauchte Bytes (EXTRA) bleiben vorn in enc */
            if (inb[1].BufferType == SECBUFFER_EXTRA && inb[1].cbBuffer) {
                memmove(t->enc, t->enc + t->enc_len - inb[1].cbBuffer, inb[1].cbBuffer);
                t->enc_len = inb[1].cbBuffer;
            } else {
                t->enc_len = 0;
            }
            if (r == SEC_E_OK) {
                if (t->anchors && !t->verified && !sch_verify(t)) {
                    if (outb.pvBuffer) FreeContextBuffer(outb.pvBuffer);
                    return -1;
                }
                if (QueryContextAttributes(&t->ctx, SECPKG_ATTR_STREAM_SIZES, &t->sizes) != SEC_E_OK) {
                    if (outb.pvBuffer) FreeContextBuffer(outb.pvBuffer);
                    return -1;
                }
                t->verified = true;
                t->done = true;
            }
        }
        if (outb.pvBuffer && outb.cbBuffer) {
            const bool ok = sch_queue(t, outb.pvBuffer, outb.cbBuffer);
            FreeContextBuffer(outb.pvBuffer);
            if (!ok) return -1;
        } else if (outb.pvBuffer) {
            FreeContextBuffer(outb.pvBuffer);
        }
    }
}

static long tls_write(nhal_tls* t, const void* p, size_t n) {
    if (!t->done) { /* Nachverhandlung läuft */
        const int h = tls_handshake(t);
        if (h <= 0) return h;
    }
    if (!sch_flush(t)) return t->eof ? -1 : 0;
    const size_t chunk = n < t->sizes.cbMaximumMessage ? n : t->sizes.cbMaximumMessage;
    const size_t total = t->sizes.cbHeader + chunk + t->sizes.cbTrailer;
    if (total > (size_t)TLS_OUT_CAP) return -1;
    unsigned char* b = t->out;
    memcpy(b + t->sizes.cbHeader, p, chunk);
    SecBuffer bufs[4] = { { t->sizes.cbHeader, SECBUFFER_STREAM_HEADER, b },
                          { (ULONG)chunk, SECBUFFER_DATA, b + t->sizes.cbHeader },
                          { t->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, b + t->sizes.cbHeader + chunk },
                          { 0, SECBUFFER_EMPTY, NULL } };
    SecBufferDesc d = { SECBUFFER_VERSION, 4, bufs };
    if (EncryptMessage(&t->ctx, 0, &d, 0) != SEC_E_OK) return -1;
    t->out_off = 0;
    t->out_len = bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer;
    sch_flush(t); /* Rest geht beim nächsten Aufruf */
    return (long)chunk;
}

static long tls_read(nhal_tls* t, void* p, size_t n) {
    sch_flush(t);
    for (;;) {
        if (!t->done) {
            const int h = tls_handshake(t);
            if (h <= 0) return h;
        }
        if (t->plain_len) {
            const size_t k = n < t->plain_len ? n : t->plain_len;
            memcpy(p, t->plain + t->plain_off, k);
            t->plain_off += k;
            t->plain_len -= k;
            return (long)k;
        }
        if (t->enc_len) {
            SecBuffer bufs[4] = { { (ULONG)t->enc_len, SECBUFFER_DATA, t->enc },
                                  { 0, SECBUFFER_EMPTY, NULL },
                                  { 0, SECBUFFER_EMPTY, NULL },
                                  { 0, SECBUFFER_EMPTY, NULL } };
            SecBufferDesc d = { SECBUFFER_VERSION, 4, bufs };
            const SECURITY_STATUS r = DecryptMessage(&t->ctx, &d, 0, NULL);
            if (r == SEC_E_OK) {
                size_t extra = 0;
                unsigned char* extra_at = NULL;
                for (int i = 0; i < 4; ++i) {
                    if (bufs[i].BufferType == SECBUFFER_DATA && bufs[i].cbBuffer <= (ULONG)TLS_ENC_CAP) {
                        memcpy(t->plain, bufs[i].pvBuffer, bufs[i].cbBuffer);
                        t->plain_off = 0;
                        t->plain_len = bufs[i].cbBuffer;
                    }
                    if (bufs[i].BufferType == SECBUFFER_EXTRA) {
                        extra = bufs[i].cbBuffer;
                        extra_at = (unsigned char*)bufs[i].pvBuffer;
                    }
                }
                if (extra && extra_at) memmove(t->enc, extra_at, extra);
                t->enc_len = extra;
                continue;
            }
            if (r == SEC_I_RENEGOTIATE) {
                /* Nachricht nach dem Handshake: der Rest (EXTRA) gehört InitializeSecurityContext */
                size_t extra = 0;
                unsigned char* extra_at = NULL;
                for (int i = 0; i < 4; ++i) {
                    if (bufs[i].BufferType == SECBUFFER_EXTRA) {
                        extra = bufs[i].cbBuffer;
                        extra_at = (unsigned char*)bufs[i].pvBuffer;
                    }
                }
                if (extra && extra_at) memmove(t->enc, extra_at, extra);
                t->enc_len = extra;
                if (extra) t->done = false; /* sonst ist nichts nachzureichen */
                continue;
            }
            if (r != SEC_E_INCOMPLETE_MESSAGE) return -1; /* auch close_notify (SEC_I_CONTEXT_EXPIRED) */
        }
        const int got = sch_fill(t);
        if (got < 0) return -1;
        if (got == 0) return 0;
    }
}

static inline uint32_t tls_version(nhal_tls* t) {
    if (!t->have_ctx) return 0;
    SecPkgContext_ConnectionInfo ci;
    if (QueryContextAttributes(&t->ctx, SECPKG_ATTR_CONNECTION_INFO, &ci) != SEC_E_OK) return 0;
#if defined(SP_PROT_TLS1_3_CLIENT)
    if (ci.dwProtocol & SP_PROT_TLS1_3_CLIENT) return 13u;
#endif
    return (ci.dwProtocol & SP_PROT_TLS1_2_CLIENT) ? 12u : 0u;
}
