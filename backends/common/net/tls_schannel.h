/*
 * TLS-Client für Windows über SChannel (SSPI); eingebunden aus tls.h.
 *
 * TLS 1.2 und 1.3 über SCH_CREDENTIALS (ab Windows 10 1809); ältere Systeme
 * fallen auf SCHANNEL_CRED mit TLS 1.2 zurück. Nachrichten nach dem
 * Handshake (TLS 1.3 schickt so Session-Tickets) meldet DecryptMessage als
 * SEC_I_RENEGOTIATE; sie gehen zurück an InitializeSecurityContext. Ohne ca_file prüft
 * SChannel Kette und Rechnername selbst; mit ca_file prüft NHAL beides gegen
 * die eigenen Wurzeln (Kette mit exklusiver Wurzel, Policy SSL).
 *
 * Server (NHAL_TLS_SERVER): AcceptSecurityContext. SChannel arbeitet im
 * Systemprozess und braucht deshalb einen gespeicherten Schlüssel; tls_srv_new
 * legt ihn unter einem eindeutigen Namen im Schlüsselspeicher des Nutzers
 * (Microsoft Software Key Storage Provider) ab, tls_srv_free löscht ihn.
 */
#define SECURITY_WIN32
#ifndef SCHANNEL_USE_BLACKLISTS
#define SCHANNEL_USE_BLACKLISTS /* sonst fehlen SCH_CREDENTIALS und TLS_PARAMETERS */
#endif
#include <security.h>
#include <subauth.h> /* UNICODE_STRING für TLS_PARAMETERS */
#include <schannel.h>
#include <wincrypt.h>
#if defined(NHAL_TLS_SERVER)
#include <bcrypt.h>
#include <ncrypt.h>
#include <wchar.h>
#endif

enum { TLS_ENC_CAP = 16384 + 2048 + 512, TLS_OUT_CAP = 16384 + 2048 + 512 };

struct nhal_tls {
    sock_t fd;
    CredHandle cred;
    CtxtHandle ctx;
    bool have_cred, have_ctx, done, verified;
    bool server; /* cred gehört dem tls_srv */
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

#if defined(NHAL_TLS_SERVER)
static int sch_server_handshake(nhal_tls* t);
#endif

static int tls_handshake(nhal_tls* t) {
#if defined(NHAL_TLS_SERVER)
    if (t->server) return sch_server_handshake(t);
#endif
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
    if (ci.dwProtocol & (SP_PROT_TLS1_3_CLIENT | SP_PROT_TLS1_3_SERVER)) return 13u;
#endif
    return (ci.dwProtocol & (SP_PROT_TLS1_2_CLIENT | SP_PROT_TLS1_2_SERVER)) ? 12u : 0u;
}

#if defined(NHAL_TLS_SERVER)
struct tls_srv {
    long refs;
    CredHandle cred;
    bool have_cred;
    HCERTSTORE store; /* Blatt und Zwischenzertifikate */
    PCCERT_CONTEXT cert;
    NCRYPT_PROV_HANDLE prov;
    NCRYPT_KEY_HANDLE key; /* gespeichert; wird beim Freigeben gelöscht */
};

static void tls_srv_free(tls_srv* v) {
    if (!v) return;
    if (v->have_cred) FreeCredentialsHandle(&v->cred);
    if (v->cert) CertFreeCertificateContext(v->cert);
    if (v->store) CertCloseStore(v->store, 0);
    if (v->key && NCryptDeleteKey(v->key, 0) != ERROR_SUCCESS) NCryptFreeObject(v->key);
    if (v->prov) NCryptFreeObject(v->prov);
    g_alloc->free(g_alloc->user, v, sizeof *v);
}

/* Öffentliche Schlüssel von Zertifikat und privatem Schlüssel gleich? (ohne Magic) */
static bool sch_key_matches(PCCERT_CONTEXT cert, NCRYPT_KEY_HANDLE key) {
    BCRYPT_KEY_HANDLE pub = NULL;
    if (!CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, &cert->pCertInfo->SubjectPublicKeyInfo, 0, NULL, &pub)) return false;
    unsigned char a[2048], b[2048];
    ULONG al = 0;
    DWORD bl = 0;
    const bool got = BCryptExportKey(pub, NULL, BCRYPT_PUBLIC_KEY_BLOB, a, sizeof a, &al, 0) == 0 &&
                     NCryptExportKey(key, 0, BCRYPT_PUBLIC_KEY_BLOB, NULL, b, sizeof b, &bl, 0) == ERROR_SUCCESS;
    BCryptDestroyKey(pub);
    return got && al == bl && al > 4 && memcmp(a + 4, b + 4, al - 4) == 0;
}

static SECURITY_STATUS sch_server_cred(tls_srv* v);

static nhal_status tls_srv_new(const char* cert_file, const char* key_file, tls_srv** out) {
    *out = NULL;
    tls_srv* v = (tls_srv*)g_alloc->alloc(g_alloc->user, sizeof *v, _Alignof(tls_srv));
    if (!v) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den TLS-Server");
    memset(v, 0, sizeof *v);
    /* Zertifikate */
    size_t size = 0;
    char* pem = tls_read_file(cert_file, &size);
    if (!pem) {
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "cert_file ließ sich nicht lesen");
    }
    v->store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    unsigned char der[16384];
    size_t pos = 0, n;
    while (v->store && (n = tls_next_der(pem, &pos, der, sizeof der)) > 0) {
        PCCERT_CONTEXT c = NULL;
        if (CertAddEncodedCertificateToStore(v->store, X509_ASN_ENCODING, der, (DWORD)n, CERT_STORE_ADD_ALWAYS,
                                             v->cert ? NULL : &c))
            if (c) v->cert = c;
    }
    tls_free_mem(pem);
    if (!v->cert) {
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "cert_file enthält kein Zertifikat");
    }
    /* Schlüssel */
    pem = tls_read_file(key_file, &size);
    if (!pem) {
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_NOT_FOUND, "key_file ließ sich nicht lesen");
    }
    tls_key* k = (tls_key*)g_alloc->alloc(g_alloc->user, sizeof *k, _Alignof(tls_key));
    nhal_status st = k ? tls_key_parse(pem, k) : nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Schlüssel");
    memset(pem, 0, size);
    tls_free_mem(pem);
    unsigned char p8[TLS_KEY_DER_CAP + 64];
    const size_t p8_len = st.code ? 0 : tls_key_pkcs8(k, p8, sizeof p8);
    if (k) {
        memset(k, 0, sizeof *k);
        g_alloc->free(g_alloc->user, k, sizeof *k);
    }
    if (st.code) {
        tls_srv_free(v);
        return st;
    }
    static volatile LONG counter;
    wchar_t name[96];
    swprintf(name, 96, L"nhal-tls-%lu-%ld-%llu", (unsigned long)GetCurrentProcessId(), (long)InterlockedIncrement(&counter),
             (unsigned long long)GetTickCount64());
    NCryptBuffer nb = { (ULONG)((wcslen(name) + 1) * sizeof(wchar_t)), NCRYPTBUFFER_PKCS_KEY_NAME, name };
    NCryptBufferDesc nd = { NCRYPTBUFFER_VERSION, 1, &nb };
    SECURITY_STATUS r = p8_len ? NCryptOpenStorageProvider(&v->prov, MS_KEY_STORAGE_PROVIDER, 0) : NTE_BAD_DATA;
    if (r == ERROR_SUCCESS)
        r = NCryptImportKey(v->prov, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, &nd, &v->key, p8, (DWORD)p8_len, NCRYPT_DO_NOT_FINALIZE_FLAG);
    if (r == ERROR_SUCCESS) r = NCryptFinalizeKey(v->key, 0);
    SecureZeroMemory(p8, sizeof p8);
    if (r != ERROR_SUCCESS) {
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "key_file: Schlüssel ließ sich nicht laden");
    }
    if (!sch_key_matches(v->cert, v->key)) {
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Schlüssel passt nicht zum Zertifikat");
    }
    /* Schlüssel ans Zertifikat hängen und Anmeldedaten holen; SChannel
     * erwartet je nach Windows-Version eine andere Schlüsselart. */
    static const DWORD specs[] = { CERT_NCRYPT_KEY_SPEC, 0, AT_KEYEXCHANGE, AT_SIGNATURE };
    r = SEC_E_NO_CREDENTIALS;
    for (size_t i = 0; i < sizeof specs / sizeof specs[0]; ++i) {
        CRYPT_KEY_PROV_INFO info;
        memset(&info, 0, sizeof info);
        info.pwszContainerName = name;
        info.pwszProvName = (LPWSTR)MS_KEY_STORAGE_PROVIDER;
        info.dwKeySpec = specs[i];
        if (!CertSetCertificateContextProperty(v->cert, CERT_KEY_PROV_INFO_PROP_ID, 0, &info)) continue;
        r = sch_server_cred(v);
        if (r == SEC_E_OK) break;
    }
    if (r != SEC_E_OK) {
        static char why[96];
        snprintf(why, sizeof why, "SChannel: AcquireCredentialsHandle (Server) fehlgeschlagen (0x%08lX)", (unsigned long)r);
        tls_srv_free(v);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, why);
    }
    v->have_cred = true;
    *out = v;
    return nhal_status_ok();
}

static SECURITY_STATUS sch_server_cred(tls_srv* v) {
    TimeStamp expiry;
    SECURITY_STATUS r = SEC_E_UNSUPPORTED_FUNCTION;
#if defined(SCH_CREDENTIALS_VERSION) && defined(SP_PROT_TLS1_3_SERVER)
    TLS_PARAMETERS tp;
    memset(&tp, 0, sizeof tp);
    tp.grbitDisabledProtocols = (DWORD) ~(SP_PROT_TLS1_2_SERVER | SP_PROT_TLS1_3_SERVER);
    SCH_CREDENTIALS cr;
    memset(&cr, 0, sizeof cr);
    cr.dwVersion = SCH_CREDENTIALS_VERSION;
    cr.cCreds = 1;
    cr.paCred = &v->cert;
    cr.dwFlags = SCH_USE_STRONG_CRYPTO;
    cr.cTlsParameters = 1;
    cr.pTlsParameters = &tp;
    r = AcquireCredentialsHandleA(NULL, (LPSTR)UNISP_NAME_A, SECPKG_CRED_INBOUND, NULL, &cr, NULL, NULL, &v->cred, &expiry);
#endif
    if (r != SEC_E_OK) { /* älteres Windows oder SDK: nur TLS 1.2 */
        SCHANNEL_CRED sc;
        memset(&sc, 0, sizeof sc);
        sc.dwVersion = SCHANNEL_CRED_VERSION;
        sc.cCreds = 1;
        sc.paCred = &v->cert;
        sc.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER;
        sc.dwFlags = SCH_USE_STRONG_CRYPTO;
        r = AcquireCredentialsHandleA(NULL, (LPSTR)UNISP_NAME_A, SECPKG_CRED_INBOUND, NULL, &sc, NULL, NULL, &v->cred, &expiry);
    }
    return r;
}

static nhal_status tls_new_server(sock_t fd, tls_srv* v, nhal_tls** out) {
    *out = NULL;
    nhal_tls* t = (nhal_tls*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_tls));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für TLS");
    memset(t, 0, sizeof *t);
    t->fd = fd;
    t->server = true;
    t->cred = v->cred; /* have_cred bleibt false: freigeben tut tls_srv_free */
    *out = t;
    return nhal_status_ok();
}

static int sch_server_handshake(nhal_tls* t) {
    const DWORD flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
                        ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM;
    for (;;) {
        if (!sch_flush(t)) return t->eof ? -1 : 0;
        if (t->done) return 1;
        if (sch_fill(t) < 0 && !t->enc_len) return -1;
        if (!t->enc_len) return 0;
        SecBuffer inb[2] = { { (ULONG)t->enc_len, SECBUFFER_TOKEN, t->enc }, { 0, SECBUFFER_EMPTY, NULL } };
        SecBufferDesc ind = { SECBUFFER_VERSION, 2, inb };
        SecBuffer outb = { 0, SECBUFFER_TOKEN, NULL };
        SecBufferDesc outd = { SECBUFFER_VERSION, 1, &outb };
        DWORD attr = 0;
        TimeStamp expiry;
        const SECURITY_STATUS r = AcceptSecurityContext(&t->cred, t->have_ctx ? &t->ctx : NULL, &ind, flags, 0, &t->ctx,
                                                        &outd, &attr, &expiry);
        if (r == SEC_E_INCOMPLETE_MESSAGE) {
            if (outb.pvBuffer) FreeContextBuffer(outb.pvBuffer);
            if (t->eof) return -1;
            return 0;
        }
        if (r != SEC_E_OK && r != SEC_I_CONTINUE_NEEDED) {
            if (outb.pvBuffer) FreeContextBuffer(outb.pvBuffer);
            return -1;
        }
        t->have_ctx = true;
        if (inb[1].BufferType == SECBUFFER_EXTRA && inb[1].cbBuffer) {
            memmove(t->enc, t->enc + t->enc_len - inb[1].cbBuffer, inb[1].cbBuffer);
            t->enc_len = inb[1].cbBuffer;
        } else {
            t->enc_len = 0;
        }
        if (outb.pvBuffer && outb.cbBuffer) {
            const bool ok = sch_queue(t, outb.pvBuffer, outb.cbBuffer);
            FreeContextBuffer(outb.pvBuffer);
            if (!ok) return -1;
        } else if (outb.pvBuffer) {
            FreeContextBuffer(outb.pvBuffer);
        }
        if (r == SEC_E_OK) {
            if (QueryContextAttributes(&t->ctx, SECPKG_ATTR_STREAM_SIZES, &t->sizes) != SEC_E_OK) return -1;
            t->done = true;
            /* Rest wird oben im nächsten Durchlauf gesendet; enc behält Anwendungsdaten */
        }
    }
}
#endif /* NHAL_TLS_SERVER */
