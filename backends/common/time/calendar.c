/*
 * time.calendar – alle Plattformen. Datum rechnet NHAL selbst (Algorithmen
 * für den proleptischen gregorianischen Kalender nach H. Hinnant), vom
 * System kommen nur die Uhr und der Abstand der Zone zu UTC:
 *   POSIX (macOS, Linux, Web, Xernel)  clock_gettime(CLOCK_REALTIME), localtime_r
 *   Windows                            GetSystemTimePreciseAsFileTime,
 *                                      SystemTimeToTzSpecificLocalTimeEx
 */
#if (defined(__linux__) || defined(__EMSCRIPTEN__)) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "nhal/features/time/calendar.h"
#include "nhal/nhal_backend.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

#define NS_PER_S 1000000000ll
#define MIN_YEAR 1678
#define MAX_YEAR 2261

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (m > 2 ? m - 3 : m + 9) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int32_t* year, uint8_t* month, uint8_t* day) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    const unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
    const unsigned m = mp < 10u ? mp + 3u : mp - 9u;
    *year = (int32_t)((int64_t)yoe + era * 400 + (m <= 2u));
    *month = (uint8_t)m;
    *day = (uint8_t)d;
}

static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static unsigned days_in_month(int64_t y, unsigned m) {
    static const unsigned char k[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && leap(y) ? 29u : k[m - 1];
}

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b != 0 && (a < 0) != (b < 0)); }

/* Sekunden seit 1970 (in der Zone) und Nanosekunden in Felder. */
static void split(int64_t secs, uint32_t nanos, int32_t offset, nhal_datetime* out) {
    const int64_t days = floor_div(secs, 86400);
    const int64_t rest = secs - days * 86400;
    civil_from_days(days, &out->year, &out->month, &out->day);
    out->hour = (uint8_t)(rest / 3600);
    out->minute = (uint8_t)(rest / 60 % 60);
    out->second = (uint8_t)(rest % 60);
    out->weekday = (uint8_t)(((days % 7) + 7 + 3) % 7 + 1); /* 1970-01-01 war ein Donnerstag */
    out->yearday = (uint16_t)(days - days_from_civil(out->year, 1, 1) + 1);
    out->nanosecond = nanos;
    out->utc_offset_s = offset;
}

static void split_ns(int64_t unix_ns, int64_t* secs, uint32_t* nanos) {
    *secs = floor_div(unix_ns, NS_PER_S);
    *nanos = (uint32_t)(unix_ns - *secs * NS_PER_S);
}

static nhal_status cal_now(int64_t* unix_ns) {
    if (!unix_ns) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "unix_ns fehlt");
    *unix_ns = 0;
#if defined(_WIN32)
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    const int64_t ticks = (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
    *unix_ns = (ticks - 116444736000000000ll) * 100;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Keine Uhrzeit (CLOCK_REALTIME)");
    *unix_ns = (int64_t)ts.tv_sec * NS_PER_S + ts.tv_nsec;
#endif
    return nhal_status_ok();
}

static nhal_status cal_to_utc(int64_t unix_ns, nhal_datetime* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out fehlt");
    int64_t secs;
    uint32_t nanos;
    split_ns(unix_ns, &secs, &nanos);
    split(secs, nanos, 0, out);
    return nhal_status_ok();
}

/* Abstand der Systemzone zu UTC zum Zeitpunkt secs (UTC). */
static nhal_status local_offset(int64_t secs, int32_t* offset) {
    *offset = 0;
#if defined(_WIN32)
    const int64_t ticks = secs * 10000000ll + 116444736000000000ll;
    FILETIME ft = { (DWORD)(ticks & 0xFFFFFFFFu), (DWORD)((uint64_t)ticks >> 32) };
    SYSTEMTIME utc, local;
    DYNAMIC_TIME_ZONE_INFORMATION tz;
    if (GetDynamicTimeZoneInformation(&tz) == TIME_ZONE_ID_INVALID || !FileTimeToSystemTime(&ft, &utc) ||
        !SystemTimeToTzSpecificLocalTimeEx(&tz, &utc, &local))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zeitzone des Systems ließ sich nicht anwenden");
    const int64_t lsecs = days_from_civil(local.wYear, local.wMonth, local.wDay) * 86400 + local.wHour * 3600 +
                          local.wMinute * 60 + local.wSecond;
    *offset = (int32_t)(lsecs - secs);
#else
    const time_t t = (time_t)secs;
    struct tm lt;
    if (!localtime_r(&t, &lt)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Zeitzone des Systems ließ sich nicht anwenden");
    const int64_t lsecs = days_from_civil((int64_t)lt.tm_year + 1900, (unsigned)lt.tm_mon + 1u, (unsigned)lt.tm_mday) * 86400 +
                          lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
    *offset = (int32_t)(lsecs - secs);
#endif
    return nhal_status_ok();
}

static nhal_status cal_to_local(int64_t unix_ns, nhal_datetime* out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out fehlt");
    int64_t secs;
    uint32_t nanos;
    split_ns(unix_ns, &secs, &nanos);
    int32_t offset = 0;
    const nhal_status s = local_offset(secs, &offset);
    if (!nhal_ok(s)) return s;
    split(secs + offset, nanos, offset, out);
    return nhal_status_ok();
}

static nhal_status cal_from_fields(const nhal_datetime* f, int64_t* unix_ns) {
    if (unix_ns) *unix_ns = 0;
    if (!f || !unix_ns) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "fields und unix_ns sind nötig");
    if (f->year < MIN_YEAR || f->year > MAX_YEAR) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Jahr außerhalb von 1678 … 2261");
    if (f->month < 1 || f->month > 12 || f->day < 1 || f->day > days_in_month(f->year, f->month))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Datum gibt es nicht");
    if (f->hour > 23 || f->minute > 59 || f->second > 59 || f->nanosecond > 999999999u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Uhrzeit außerhalb ihres Bereichs");
    if (f->utc_offset_s < -86400 || f->utc_offset_s > 86400)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "utc_offset_s größer als ein Tag");
    const int64_t secs = days_from_civil(f->year, f->month, f->day) * 86400 + f->hour * 3600 + f->minute * 60 + f->second -
                         f->utc_offset_s;
    *unix_ns = secs * NS_PER_S + f->nanosecond;
    return nhal_status_ok();
}

static const nhal_time_calendar_v1 table = {
    sizeof(nhal_time_calendar_v1), cal_now, cal_to_utc, cal_to_local, cal_from_fields,
};

const nhal_feature_impl nhal_impl_time_calendar = { 1u, NULL, NULL, &table };
