/*
 * sys.stop_request, Version 1: Aufforderungen des Systems, sich zu beenden
 * (SIGTERM, Strg+C, Terminal geschlossen, Abmelden, Herunterfahren), damit
 * Dienste und Programme geordnet aufräumen statt hart zu enden.
 *
 * Ablauf: enable() mit den Gründen, die die App selbst behandeln will. Ab
 * dann beendet das System den Prozess für diese Gründe nicht mehr sofort,
 * sondern NHAL merkt sie sich. Die App fragt mit take() ab oder wartet mit
 * wait() darauf, räumt auf und beendet sich selbst. disable() stellt das
 * Standardverhalten des Systems wieder her.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Gründe sind Bits; take() und wait() liefern alle seit dem letzten
 *     Abholen eingetroffenen und setzen sie zurück. Mehrfaches Eintreffen
 *     desselben Grundes zählt einmal.
 *   - wait() ist aus jedem Thread erlaubt und kehrt mit NHAL_ERR_BUSY zurück,
 *     wenn die Zeit um ist. Die Funktionen sind threadsicher.
 *   - Kann die Plattform einen Grund nicht melden, liefert enable() für
 *     diesen Grund NHAL_ERR_UNSUPPORTED und schaltet nichts ein.
 *   - nhal_shutdown() stellt das Standardverhalten wieder her.
 *
 * Plattformabhängig:
 *   - macOS/Linux: Signale SIGTERM (TERMINATE), SIGINT (INTERRUPT), SIGHUP
 *     (HANGUP). CLOSE, LOGOFF und SHUTDOWN sind UNSUPPORTED: Abmelden und
 *     Herunterfahren kommen dort als SIGTERM an, also als TERMINATE.
 *   - Windows: Konsolenereignisse – Strg+C und Strg+Pause (INTERRUPT),
 *     Konsolenfenster geschlossen (CLOSE), Abmelden (LOGOFF), Herunterfahren
 *     (SHUTDOWN); für Programme ohne Konsole kommen LOGOFF und SHUTDOWN über
 *     ein unsichtbares Fenster (WM_ENDSESSION). Bei CLOSE, LOGOFF und
 *     SHUTDOWN gibt Windows nur wenige Sekunden (Fenster schließen etwa 5 s,
 *     Herunterfahren etwa 5 bis 20 s), dann endet der Prozess trotzdem.
 *     TERMINATE und HANGUP gibt es nicht (UNSUPPORTED): taskkill ohne /F
 *     schickt Fenstern WM_CLOSE (siehe window.basic), Dienste stoppt der
 *     Dienststeuerungs-Manager.
 *   - Web und Xernel: abgelehnt (eine Seite endet ohne Frist; Xernel beendet
 *     Prozesse sofort und kennt keine Signale).
 */
#ifndef NHAL_FEATURES_SYS_STOP_REQUEST_H
#define NHAL_FEATURES_SYS_STOP_REQUEST_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NHAL_STOP_TERMINATE = 1u << 0, /* SIGTERM: Dienst stoppen, kill <pid> */
    NHAL_STOP_INTERRUPT = 1u << 1, /* Strg+C im Terminal */
    NHAL_STOP_HANGUP = 1u << 2,    /* SIGHUP: Terminal weg */
    NHAL_STOP_CLOSE = 1u << 3,     /* Windows: Konsolenfenster geschlossen */
    NHAL_STOP_LOGOFF = 1u << 4,    /* Windows: Nutzer meldet sich ab */
    NHAL_STOP_SHUTDOWN = 1u << 5   /* Windows: System fährt herunter */
};

typedef struct nhal_sys_stop_request_v1 {
    uint32_t struct_size;
    /* Gründe, die diese Plattform melden kann. */
    uint32_t (*supported)(void);
    nhal_status (*enable)(uint32_t reasons);
    nhal_status (*disable)(uint32_t reasons);
    /* Nicht blockierend; *reasons = 0, wenn nichts da ist (trotzdem NHAL_OK). */
    nhal_status (*take)(uint32_t* reasons);
    /* NHAL_OK = mindestens ein Grund (*reasons); NHAL_ERR_BUSY = Zeit um. */
    nhal_status (*wait)(uint64_t timeout_ns, uint32_t* reasons);
} nhal_sys_stop_request_v1;

static inline const nhal_sys_stop_request_v1* nhal_get_sys_stop_request_v1(const nhal_context* ctx) {
    return (const nhal_sys_stop_request_v1*)nhal_get(ctx, NHAL_FEATURE_SYS_STOP_REQUEST, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_SYS_STOP_REQUEST_H */
