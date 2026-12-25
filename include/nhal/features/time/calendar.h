/*
 * time.calendar, Version 1: Uhrzeit und Datum (Kalenderzeit).
 *
 * Anders als time.monotonic kann diese Uhr springen: wenn der Nutzer sie
 * stellt oder das System sie abgleicht. Für Dauern und Fristen darum immer
 * time.monotonic nehmen, für Zeitstempel, Logs und Anzeige diese hier.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - now() liefert Nanosekunden seit 1970-01-01 00:00:00 UTC (Unix-Zeit,
 *     ohne Schaltsekunden), als int64 (reicht bis zum Jahr 2262).
 *   - to_utc()/to_local() zerlegen eine solche Zeit in Datum und Uhrzeit:
 *     in UTC bzw. in der Zeitzone des Systems, mit dem Abstand zu UTC
 *     (utc_offset_s, mit Sommerzeit) zu diesem Zeitpunkt.
 *   - from_fields() rechnet zurück: die Felder gelten in der Zone
 *     utc_offset_s (0 = UTC); weekday und yearday werden nicht gelesen.
 *     Felder außerhalb ihres Bereichs (Monat 13, 31. April …) sind ein
 *     Fehler, ebenso Jahre außerhalb von 1678 … 2261.
 *   - Zerlegen und Zurückrechnen in UTC sind reine Rechnung und auf allen
 *     Plattformen gleich (proleptischer gregorianischer Kalender).
 *
 * Plattformabhängig:
 *   - Auflösung von now(): macOS/Linux/Xernel Nanosekunden (clock_gettime),
 *     Windows 100 ns (GetSystemTimePreciseAsFileTime), Web 1 ms (Date.now).
 *   - Xernel kennt keine Zeitzonen: to_local() liefert UTC mit Abstand 0.
 *   - Web: Zone des Browsers.
 */
#ifndef NHAL_FEATURES_TIME_CALENDAR_H
#define NHAL_FEATURES_TIME_CALENDAR_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_datetime {
    int32_t year;         /* z. B. 2026 */
    uint8_t month;        /* 1 … 12 */
    uint8_t day;          /* 1 … 31 */
    uint8_t hour;         /* 0 … 23 */
    uint8_t minute;       /* 0 … 59 */
    uint8_t second;       /* 0 … 59 */
    uint8_t weekday;      /* 1 = Montag … 7 = Sonntag (ISO 8601) */
    uint16_t yearday;     /* 1 … 366 */
    uint32_t nanosecond;  /* 0 … 999 999 999 */
    int32_t utc_offset_s; /* Abstand der Zone zu UTC in Sekunden, z. B. 3600 für MEZ */
} nhal_datetime;

typedef struct nhal_time_calendar_v1 {
    uint32_t struct_size;
    nhal_status (*now)(int64_t* unix_ns);
    nhal_status (*to_utc)(int64_t unix_ns, nhal_datetime* out);
    nhal_status (*to_local)(int64_t unix_ns, nhal_datetime* out);
    nhal_status (*from_fields)(const nhal_datetime* fields, int64_t* unix_ns);
} nhal_time_calendar_v1;

static inline const nhal_time_calendar_v1* nhal_get_time_calendar_v1(const nhal_context* ctx) {
    return (const nhal_time_calendar_v1*)nhal_get(ctx, NHAL_FEATURE_TIME_CALENDAR, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_TIME_CALENDAR_H */
