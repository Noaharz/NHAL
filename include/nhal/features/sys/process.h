/*
 * sys.process, Version 1: Kennzahlen des eigenen Prozesses.
 *
 * resident_bytes: Arbeitsspeicher, den dieser Prozess gerade im RAM belegt
 * (für Speicherwachen und Streaming-Regler, die vor dem Auslagern bremsen
 * sollen).
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Gezählt wird, was das System dem Prozess im RAM zurechnet – nicht die
 *     Summe eigener Allokationen. Nur reservierter, nie beschriebener
 *     Speicher zählt nicht mit.
 *   - Fehlt die Zahl auf einer Plattform, wird das Feature dort abgelehnt;
 *     0 bedeutet nie „unbekannt".
 *
 * Plattformabhängig (jeweils die Zahl, die das System selbst anzeigt):
 *   - macOS: phys_footprint (task_info TASK_VM_INFO), dieselbe Zahl wie die
 *     Aktivitätsanzeige; zählt auch komprimierten Speicher mit.
 *   - Linux: RSS aus /proc/self/statm (ohne ausgelagerte Seiten).
 *   - Windows: WorkingSetSize aus GetProcessMemoryInfo (wie der Task-Manager
 *     unter „Arbeitssatz").
 *   - Xernel: abgelehnt, xlibc meldet den Speicher eines Prozesses noch nicht.
 *   - Web: abgelehnt, der Browser verrät den Speicher eines Tabs nicht.
 */
#ifndef NHAL_FEATURES_SYS_PROCESS_H
#define NHAL_FEATURES_SYS_PROCESS_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_sys_process_v1 {
    uint32_t struct_size;
    nhal_status (*resident_bytes)(uint64_t* out);
} nhal_sys_process_v1;

static inline const nhal_sys_process_v1* nhal_get_sys_process_v1(const nhal_context* ctx) {
    return (const nhal_sys_process_v1*)nhal_get(ctx, NHAL_FEATURE_SYS_PROCESS, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_SYS_PROCESS_H */
