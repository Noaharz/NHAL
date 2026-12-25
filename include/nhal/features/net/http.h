/*
 * net.http, Version 1: HTTP/1.1-Client (http:// und https://).
 *
 * Ablauf: start() schickt eine Anfrage los und kehrt sofort zurück. Danach
 * holt die App mit status() den Statuscode, mit header()/headers() die
 * Kopfzeilen der Antwort und mit read() den Inhalt, Stück für Stück, wie er
 * ankommt. wait() wartet mit Frist darauf. close() bricht ab bzw. gibt frei.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Alles ist nicht blockierend; jeder Aufruf treibt die Anfrage weiter.
 *     status() und read() liefern NHAL_ERR_BUSY, solange noch nichts da ist.
 *     read() liefert NHAL_OK mit *received = 0, wenn der Inhalt vollständig
 *     gelesen ist (wie fs.file); capacity muss dafür größer als 0 sein.
 *   - Scheitert die Anfrage (Name unbekannt: NHAL_ERR_NOT_FOUND; keine
 *     Verbindung, TLS-Fehler, Frist überschritten: NHAL_ERR_UNAVAILABLE;
 *     kaputte Antwort: NHAL_ERR_IO), melden das alle weiteren Aufrufe.
 *     Statuscodes wie 404 oder 500 sind kein Fehler, sondern eine Antwort.
 *   - https:// prüft immer Zertifikatskette und Rechnernamen (wie net.tls),
 *     gegen die Zertifikate des Systems oder ca_file.
 *   - Der Inhalt kommt so, wie der Server ihn schickt; NHAL bittet nicht um
 *     Kompression. Chunked-Kodierung löst NHAL auf, Content-Length und Ende
 *     der Verbindung beenden den Inhalt.
 *   - Weiterleitungen (301, 302, 303, 307, 308) folgt NHAL nur mit
 *     NHAL_HTTP_FOLLOW_REDIRECTS, höchstens 5-mal; bei 303 (und 301/302
 *     nach POST) als GET ohne Inhalt. Sonst sind sie eine Antwort mit
 *     Location-Kopfzeile.
 *   - Kopfzeilen der App: "Name: Wert" ohne Zeilenumbruch. Host,
 *     Content-Length und Connection setzt NHAL selbst.
 *   - timeout_ns gilt für die ganze Anfrage (0 = 30 s). Danach scheitert sie.
 *   - Ein Griff darf nicht gleichzeitig aus mehreren Threads benutzt werden.
 *
 * Plattformabhängig:
 *   - macOS/Linux/Windows: eigener Client über TCP; TLS über die Bibliothek
 *     des Systems (SecureTransport, OpenSSL 3, SChannel), wie net.tls. Der
 *     Name wird beim Start aufgelöst; das blockiert kurz.
 *   - Web: fetch() des Browsers. Es gelten die Regeln des Browsers (CORS,
 *     verbotene Kopfzeilen, nur Kopfzeilen, die der Server freigibt). Der
 *     Browser verrät Weiterleitungen nicht: ohne FOLLOW_REDIRECTS scheitert
 *     eine Anfrage, die weitergeleitet wird, mit NHAL_ERR_UNSUPPORTED.
 *     ca_file: NHAL_ERR_UNSUPPORTED. Unbekannter Name und abgelehnte
 *     Verbindung sind beide NHAL_ERR_UNAVAILABLE. wait() blockiert nicht (die
 *     Antwort kommt in der Ereignisschleife).
 *   - Xernel: siehe Plattform-Matrix.
 */
#ifndef NHAL_FEATURES_NET_HTTP_H
#define NHAL_FEATURES_NET_HTTP_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_http_request nhal_http_request;

enum { NHAL_HTTP_FOLLOW_REDIRECTS = 1u << 0 };

/* wait(): worauf gewartet wird bzw. was bereit ist. */
enum {
    NHAL_HTTP_HEADERS = 1u << 0, /* Statuscode und Kopfzeilen sind da */
    NHAL_HTTP_BODY = 1u << 1     /* read() liefert etwas (Daten oder das Ende) */
};

typedef struct nhal_http_desc {
    uint32_t struct_size;       /* sizeof(nhal_http_desc) */
    const char* method;         /* NULL = "GET" */
    const char* url;            /* http://… oder https://… */
    const char* const* headers; /* "Name: Wert", mit NULL beendet; NULL = keine */
    const void* body;
    size_t body_size;
    uint32_t flags;             /* NHAL_HTTP_* */
    const char* ca_file;        /* PEM mit vertrauenswürdigen Zertifikaten; NULL = System */
    uint64_t timeout_ns;        /* ganze Anfrage; 0 = 30 s */
} nhal_http_desc;

/* Rückruf von headers(); false bricht ab. Texte gelten nur während des Aufrufs. */
typedef bool (*nhal_http_header_fn)(void* user, const char* name, const char* value);

typedef struct nhal_net_http_v1 {
    uint32_t struct_size;
    nhal_status (*start)(const nhal_http_desc* desc, nhal_http_request** out);
    /* NHAL_OK = *code gefüllt; NHAL_ERR_BUSY = Kopf noch nicht da. */
    nhal_status (*status)(nhal_http_request* r, uint32_t* code);
    /* Groß-/Kleinschreibung egal; mehrfach vorhandene mit ", " verbunden.
     * Fehlt sie: NHAL_ERR_NOT_FOUND. *length ohne Nullbyte; zu klein:
     * NHAL_ERR_INVALID_ARGUMENT mit der nötigen Länge. */
    nhal_status (*header)(nhal_http_request* r, const char* name, char* buf, size_t capacity, size_t* length);
    nhal_status (*headers)(nhal_http_request* r, nhal_http_header_fn fn, void* user);
    /* NHAL_OK mit *received > 0 = Daten, = 0 = Ende; NHAL_ERR_BUSY = gerade nichts. */
    nhal_status (*read)(nhal_http_request* r, void* buffer, size_t capacity, size_t* received);
    /* events: NHAL_HTTP_HEADERS und/oder NHAL_HTTP_BODY. NHAL_OK = bereit
     * (*ready sagt was); NHAL_ERR_BUSY = Zeit um; sonst der Fehler der Anfrage. */
    nhal_status (*wait)(nhal_http_request* r, uint32_t events, uint64_t timeout_ns, uint32_t* ready);
    void (*close)(nhal_http_request* r);
} nhal_net_http_v1;

static inline const nhal_net_http_v1* nhal_get_net_http_v1(const nhal_context* ctx) {
    return (const nhal_net_http_v1*)nhal_get(ctx, NHAL_FEATURE_NET_HTTP, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_NET_HTTP_H */
