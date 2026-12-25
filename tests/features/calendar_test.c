/* time.calendar: feste Zeitpunkte in UTC, Rückrechnung, Grenzen, Ortszeit passt zu UTC + Abstand, now() ist plausibel. */
#include "nhal/features/time/calendar.h"
#include "check.h"

static const nhal_time_calendar_v1* C;
static const int64_t NS = 1000000000ll;

static void expect(int64_t unix_ns, int y, int mo, int d, int h, int mi, int s, int wd, int yd) {
    nhal_datetime t;
    CHECK_OK(C->to_utc(unix_ns, &t));
    const bool ok = t.year == y && t.month == mo && t.day == d && t.hour == h && t.minute == mi && t.second == s &&
                    t.weekday == wd && t.yearday == yd && t.utc_offset_s == 0;
    CHECK(ok);
    if (!ok)
        fprintf(stderr, "%lld -> %d-%02d-%02d %02d:%02d:%02d wd %d yd %d\n", (long long)unix_ns, t.year, t.month, t.day, t.hour,
                t.minute, t.second, t.weekday, t.yearday);
    int64_t back = 0;
    CHECK_OK(C->from_fields(&t, &back));
    CHECK(back == unix_ns);
}

int main(void) {
    const nhal_request req[] = { { NHAL_FEATURE_TIME_CALENDAR, 1u, NHAL_REQUIRED } };
    const nhal_manifest m = { req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    C = nhal_get_time_calendar_v1(ctx);
    CHECK(C != NULL);
    if (C) {
        expect(0, 1970, 1, 1, 0, 0, 0, 4, 1);                       /* Donnerstag */
        expect(951782400ll * NS, 2000, 2, 29, 0, 0, 0, 2, 60);      /* Schalttag, Dienstag */
        expect(1798761599ll * NS, 2026, 12, 31, 23, 59, 59, 4, 365);
        expect(-1ll * NS, 1969, 12, 31, 23, 59, 59, 3, 365);        /* vor 1970 */
        expect(4102444800ll * NS, 2100, 1, 1, 0, 0, 0, 5, 1);       /* 2100 kein Schaltjahr davor */
        expect(-5364662400ll * NS, 1800, 1, 1, 0, 0, 0, 3, 1);
        nhal_datetime t;
        CHECK_OK(C->to_utc(-1, &t)); /* 1 ns vor 1970 */
        CHECK(t.year == 1969 && t.second == 59 && t.nanosecond == 999999999u);

        /* Zone im Feld: 12:00 bei +02:00 ist 10:00 UTC */
        nhal_datetime f = { 2026, 7, 1, 12, 0, 0, 0, 0, 500, 7200 };
        int64_t ns = 0;
        CHECK_OK(C->from_fields(&f, &ns));
        CHECK_OK(C->to_utc(ns, &t));
        CHECK(t.hour == 10 && t.nanosecond == 500 && t.weekday == 3);
        nhal_datetime bad = f;
        bad.month = 2;
        bad.day = 29; /* 2026 ist kein Schaltjahr */
        CHECK(C->from_fields(&bad, &ns).code == NHAL_ERR_INVALID_ARGUMENT);
        bad = f;
        bad.year = 2262;
        CHECK(C->from_fields(&bad, &ns).code == NHAL_ERR_INVALID_ARGUMENT);
        bad = f;
        bad.hour = 24;
        CHECK(C->from_fields(&bad, &ns).code == NHAL_ERR_INVALID_ARGUMENT);

        /* Jetzt: nach 2026-01-01 und vor 2100 */
        int64_t now = 0;
        CHECK_OK(C->now(&now));
        CHECK(now > 1767225600ll * NS && now < 4102444800ll * NS);
        /* Ortszeit = UTC + Abstand (auf die Sekunde) */
        nhal_datetime local, utc;
        CHECK_OK(C->to_local(now, &local));
        CHECK_OK(C->to_utc(now, &utc));
        CHECK(local.utc_offset_s > -14 * 3600 && local.utc_offset_s < 15 * 3600);
        int64_t from_local = 0;
        CHECK_OK(C->from_fields(&local, &from_local));
        CHECK(from_local == now);
        CHECK(local.nanosecond == utc.nanosecond);
        printf("calendar_test: jetzt %04d-%02d-%02d %02d:%02d:%02d (UTC%+d s), Ortszeit %02d:%02d\n", utc.year, utc.month, utc.day,
               utc.hour, utc.minute, utc.second, local.utc_offset_s, local.hour, local.minute);
        CHECK(C->to_utc(0, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
    }
    nhal_shutdown(ctx);
    return check_report("calendar_test");
}
