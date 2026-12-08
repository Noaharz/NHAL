/*
 * text/uri-list (RFC 2483) in lokale Dateipfade zerlegen – für Datei-Drops
 * unter Linux (Wayland wl_data_offer, X11 XDND).
 *
 * Zeilen enden mit CRLF oder LF; Zeilen mit '#' am Anfang sind Kommentare.
 * Übernommen werden nur file:-URIs ohne fremden Rechner: file:///pfad,
 * file://localhost/pfad und file:/pfad. %XX wird dekodiert; Pfade mit
 * kodiertem NUL oder länger als der Puffer fallen weg.
 */
#ifndef NHAL_COMMON_WINDOW_URI_LIST_H
#define NHAL_COMMON_WINDOW_URI_LIST_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static inline int nhal_uri_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Nächster Pfad ab *cursor (bis end) nach out; false, wenn keiner mehr kommt. */
static inline bool nhal_uri_list_next(const char** cursor, const char* end, char* out, size_t cap) {
    while (*cursor < end) {
        const char* a = *cursor;
        const char* b = a;
        while (b < end && *b != '\n') ++b;
        *cursor = b < end ? b + 1 : end;
        if (b > a && b[-1] == '\r') --b;
        if (b == a || *a == '#') continue;
        if ((size_t)(b - a) < 6u || memcmp(a, "file:", 5) != 0) continue;
        const char* p = a + 5;
        if (b - p >= 2 && p[0] == '/' && p[1] == '/') {
            p += 2;
            const char* host = p;
            while (p < b && *p != '/') ++p;
            const size_t hl = (size_t)(p - host);
            if (hl && !(hl == 9u && memcmp(host, "localhost", 9) == 0)) continue; /* anderer Rechner */
        }
        if (p >= b || *p != '/') continue;
        size_t n = 0;
        bool ok = true;
        for (; p < b && ok; ++p) {
            char c = *p;
            if (c == '%') {
                const int hi = b - p > 2 ? nhal_uri_hex(p[1]) : -1, lo = b - p > 2 ? nhal_uri_hex(p[2]) : -1;
                if (hi < 0 || lo < 0) {
                    ok = false;
                    break;
                }
                c = (char)(hi * 16 + lo);
                p += 2;
                if (!c) ok = false;
            }
            if (n + 1u >= cap) ok = false;
            else out[n++] = c;
        }
        if (!ok) continue;
        out[n] = '\0';
        return true;
    }
    return false;
}

#endif
