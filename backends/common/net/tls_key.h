/*
 * Private Schlüssel aus PEM für den TLS-Server (intern, aus tls.h).
 *
 * Gelesen werden unverschlüsselte Schlüssel:
 *   „PRIVATE KEY“      PKCS#8 mit RSA oder EC
 *   „RSA PRIVATE KEY“  PKCS#1
 *   „EC PRIVATE KEY“   SEC1 (RFC 5915)
 * EC: Kurven P-256 und P-384; der öffentliche Punkt muss im Schlüssel stehen
 * (so schreiben ihn openssl und die üblichen Werkzeuge).
 *
 * Daraus entstehen die Formen, die die Systeme verlangen: PKCS#1 bzw.
 * X9.63 (04 ‖ X ‖ Y ‖ d) für macOS, PKCS#8 für Windows. Linux liest die
 * Dateien selbst über OpenSSL.
 */
#ifndef NHAL_COMMON_NET_TLS_KEY_H
#define NHAL_COMMON_NET_TLS_KEY_H

#include "nhal/nhal_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { TLS_KEY_RSA = 1, TLS_KEY_EC = 2, TLS_KEY_DER_CAP = 8192 };

typedef struct tls_key {
    int kind;
    unsigned char der[TLS_KEY_DER_CAP]; /* Inhalt des PEM-Blocks */
    size_t der_len;
    bool pkcs8; /* der ist schon PKCS#8 */
    const unsigned char* pkcs1; /* RSA */
    size_t pkcs1_len;
    const unsigned char* sec1; /* EC: ganzer ECPrivateKey */
    size_t sec1_len;
    const unsigned char* d; /* EC: geheimer Skalar */
    size_t d_len;
    const unsigned char* pub; /* EC: 04 ‖ X ‖ Y */
    size_t pub_len;
    int curve_bits; /* 256 oder 384 */
} tls_key;

static const unsigned char k_oid_rsa[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01 };
static const unsigned char k_oid_ec[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01 };
static const unsigned char k_oid_p256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };
static const unsigned char k_oid_p384[] = { 0x2B, 0x81, 0x04, 0x00, 0x22 };

/* Ein Element (Tag, Länge, Inhalt) ab *pos; false bei falschem Tag oder Ende. */
static inline bool der_take(const unsigned char* p, size_t n, size_t* pos, unsigned char tag, const unsigned char** val,
                            size_t* len) {
    size_t i = *pos;
    if (i + 2 > n || p[i] != tag) return false;
    ++i;
    size_t l = p[i++];
    if (l & 0x80u) {
        const size_t k = l & 0x7Fu;
        if (k == 0 || k > 4 || i + k > n) return false;
        l = 0;
        for (size_t j = 0; j < k; ++j) l = (l << 8) | p[i++];
    }
    if (l > n - i) return false;
    *val = p + i;
    *len = l;
    *pos = i + l;
    return true;
}

/* Inhalt des ersten PEM-Blocks mit genau diesem Namen als DER; 0 = keiner. */
static inline size_t pem_block(const char* pem, const char* label, unsigned char* out, size_t cap) {
    char begin[64], end[64];
    snprintf(begin, sizeof begin, "-----BEGIN %s-----", label);
    snprintf(end, sizeof end, "-----END %s-----", label);
    const char* b = strstr(pem, begin);
    if (!b) return 0;
    const char* e = strstr(b, end);
    if (!e) return 0;
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (const char* p = b + strlen(begin); p < e; ++p) {
        const char c = *p;
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                    : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0) continue;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return 0;
            out[n++] = (unsigned char)(acc >> bits);
        }
    }
    return n;
}

static inline bool oid_is(const unsigned char* v, size_t n, const unsigned char* oid, size_t oid_len) {
    return n == oid_len && memcmp(v, oid, n) == 0;
}

/* SEC1 ECPrivateKey: SEQUENCE { INTEGER 1, OCTET STRING d, [0] OID?, [1] BIT STRING? } */
static inline bool parse_sec1(tls_key* k, const unsigned char* p, size_t n) {
    size_t pos = 0, l;
    const unsigned char *seq, *v;
    if (!der_take(p, n, &pos, 0x30, &seq, &l)) return false;
    k->sec1 = p;
    k->sec1_len = pos;
    const size_t sn = l;
    size_t i = 0;
    if (!der_take(seq, sn, &i, 0x02, &v, &l)) return false;
    if (!der_take(seq, sn, &i, 0x04, &k->d, &k->d_len)) return false;
    while (i < sn) {
        const unsigned char tag = seq[i];
        if (!der_take(seq, sn, &i, tag, &v, &l)) return false;
        size_t j = 0;
        const unsigned char* w;
        size_t wl;
        if (tag == 0xA0 && der_take(v, l, &j, 0x06, &w, &wl)) {
            if (oid_is(w, wl, k_oid_p256, sizeof k_oid_p256)) k->curve_bits = 256;
            else if (oid_is(w, wl, k_oid_p384, sizeof k_oid_p384)) k->curve_bits = 384;
            else return false;
        } else if (tag == 0xA1 && der_take(v, l, &j, 0x03, &w, &wl) && wl > 2 && w[0] == 0 && w[1] == 0x04) {
            k->pub = w + 1;
            k->pub_len = wl - 1;
        }
    }
    return true;
}

/* NHAL_OK, sonst Grund. pem = ganzer Dateiinhalt. */
static inline nhal_status tls_key_parse(const char* pem, tls_key* k) {
    memset(k, 0, sizeof *k);
    if (strstr(pem, "ENCRYPTED PRIVATE KEY") || strstr(pem, "Proc-Type: 4,ENCRYPTED"))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Verschlüsselte Schlüssel werden nicht unterstützt");
    size_t n;
    if ((n = pem_block(pem, "PRIVATE KEY", k->der, sizeof k->der)) > 0) {
        k->der_len = n;
        k->pkcs8 = true;
        size_t pos = 0, l, i = 0;
        const unsigned char *seq, *v, *alg, *priv;
        size_t al, pl;
        if (!der_take(k->der, n, &pos, 0x30, &seq, &l)) goto bad;
        const size_t sn = l;
        if (!der_take(seq, sn, &i, 0x02, &v, &l)) goto bad;
        if (!der_take(seq, sn, &i, 0x30, &alg, &al)) goto bad;
        if (!der_take(seq, sn, &i, 0x04, &priv, &pl)) goto bad;
        size_t j = 0;
        const unsigned char* oid;
        size_t ol;
        if (!der_take(alg, al, &j, 0x06, &oid, &ol)) goto bad;
        if (oid_is(oid, ol, k_oid_rsa, sizeof k_oid_rsa)) {
            k->kind = TLS_KEY_RSA;
            k->pkcs1 = priv;
            k->pkcs1_len = pl;
            return nhal_status_ok();
        }
        if (!oid_is(oid, ol, k_oid_ec, sizeof k_oid_ec)) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Nur RSA- und EC-Schlüssel");
        const unsigned char* curve;
        size_t cl;
        if (!der_take(alg, al, &j, 0x06, &curve, &cl)) goto bad;
        k->kind = TLS_KEY_EC;
        if (oid_is(curve, cl, k_oid_p256, sizeof k_oid_p256)) k->curve_bits = 256;
        else if (oid_is(curve, cl, k_oid_p384, sizeof k_oid_p384)) k->curve_bits = 384;
        else return nhal_status_error(NHAL_ERR_UNSUPPORTED, "EC nur mit P-256 oder P-384");
        if (!parse_sec1(k, priv, pl)) goto bad;
    } else if ((n = pem_block(pem, "RSA PRIVATE KEY", k->der, sizeof k->der)) > 0) {
        k->der_len = n;
        k->kind = TLS_KEY_RSA;
        k->pkcs1 = k->der;
        k->pkcs1_len = n;
        return nhal_status_ok();
    } else if ((n = pem_block(pem, "EC PRIVATE KEY", k->der, sizeof k->der)) > 0) {
        k->der_len = n;
        k->kind = TLS_KEY_EC;
        if (!parse_sec1(k, k->der, n)) goto bad;
        if (!k->curve_bits) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "EC-Schlüssel ohne Kurve");
    } else {
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "key_file enthält keinen privaten Schlüssel");
    }
    if (!k->pub || k->pub_len != 1u + 2u * (size_t)(k->curve_bits / 8))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "EC-Schlüssel ohne öffentlichen Punkt");
    return nhal_status_ok();
bad:
    return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "key_file: Schlüssel ist beschädigt");
}

/* DER-Kopf (Tag + Länge) schreiben; Bytes. */
static inline size_t der_head(unsigned char* o, unsigned char tag, size_t len) {
    size_t i = 0;
    o[i++] = tag;
    if (len < 0x80) {
        o[i++] = (unsigned char)len;
    } else if (len < 0x100) {
        o[i++] = 0x81;
        o[i++] = (unsigned char)len;
    } else {
        o[i++] = 0x82;
        o[i++] = (unsigned char)(len >> 8);
        o[i++] = (unsigned char)len;
    }
    return i;
}

/* PKCS#8 (für Windows). 0 = passt nicht in cap. */
static inline size_t tls_key_pkcs8(const tls_key* k, unsigned char* out, size_t cap) {
    if (k->pkcs8) {
        if (k->der_len > cap) return 0;
        memcpy(out, k->der, k->der_len);
        return k->der_len;
    }
    unsigned char alg[32];
    size_t al = 0;
    if (k->kind == TLS_KEY_RSA) {
        al += der_head(alg + al, 0x06, sizeof k_oid_rsa);
        memcpy(alg + al, k_oid_rsa, sizeof k_oid_rsa);
        al += sizeof k_oid_rsa;
        alg[al++] = 0x05; /* NULL */
        alg[al++] = 0x00;
    } else {
        const unsigned char* c = k->curve_bits == 256 ? k_oid_p256 : k_oid_p384;
        const size_t cl = k->curve_bits == 256 ? sizeof k_oid_p256 : sizeof k_oid_p384;
        al += der_head(alg + al, 0x06, sizeof k_oid_ec);
        memcpy(alg + al, k_oid_ec, sizeof k_oid_ec);
        al += sizeof k_oid_ec;
        al += der_head(alg + al, 0x06, cl);
        memcpy(alg + al, c, cl);
        al += cl;
    }
    const unsigned char* priv = k->kind == TLS_KEY_RSA ? k->pkcs1 : k->sec1;
    const size_t pl = k->kind == TLS_KEY_RSA ? k->pkcs1_len : k->sec1_len;
    unsigned char h1[4], h2[4], h3[4];
    const size_t l1 = der_head(h1, 0x30, al);
    const size_t l2 = der_head(h2, 0x04, pl);
    const size_t body = 3u + l1 + al + l2 + pl; /* INTEGER 0 + Algorithmus + Schlüssel */
    const size_t l3 = der_head(h3, 0x30, body);
    if (l3 + body > cap) return 0;
    size_t i = 0;
    memcpy(out + i, h3, l3);
    i += l3;
    out[i++] = 0x02;
    out[i++] = 0x01;
    out[i++] = 0x00;
    memcpy(out + i, h1, l1);
    i += l1;
    memcpy(out + i, alg, al);
    i += al;
    memcpy(out + i, h2, l2);
    i += l2;
    memcpy(out + i, priv, pl);
    return i + pl;
}

/* EC als X9.63 (04 ‖ X ‖ Y ‖ d, d auf Kurvenlänge gebracht) für macOS. 0 = Fehler. */
static inline size_t tls_key_x963(const tls_key* k, unsigned char* out, size_t cap) {
    const size_t cb = (size_t)k->curve_bits / 8u;
    if (k->kind != TLS_KEY_EC || k->pub_len + cb > cap) return 0;
    memcpy(out, k->pub, k->pub_len);
    const unsigned char* d = k->d;
    size_t dl = k->d_len;
    while (dl > cb && *d == 0) {
        ++d;
        --dl;
    }
    if (dl > cb) return 0;
    memset(out + k->pub_len, 0, cb - dl);
    memcpy(out + k->pub_len + cb - dl, d, dl);
    return k->pub_len + cb;
}

#endif /* NHAL_COMMON_NET_TLS_KEY_H */
