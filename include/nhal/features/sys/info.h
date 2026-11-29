/*
 * sys.info, Version 1: Was für ein System ist das?
 *
 * Alle Texte sind UTF-8 und abgeschlossen. Unbekanntes bleibt leer bzw. 0 –
 * NHAL rät nicht. Wo ein Wert nur geschätzt ist, steht das daneben.
 *
 * Plattformabhängig:
 *   - macOS: sysctl (Produktversion, CPU-Name, Kerne, RAM, Cache-Zeile).
 *   - Linux: uname, sysconf, /proc/cpuinfo; physische Kerne bleiben 0.
 *   - Web: Der Browser verrät wenig: logische Kerne aus
 *     navigator.hardwareConcurrency, RAM nur in Chromium (navigator.deviceMemory,
 *     auf Zweierpotenzen in GiB gerundet, memory_is_estimate = true),
 *     os_version ist der User-Agent. page_size ist die WebAssembly-Seite (64 KiB).
 */
#ifndef NHAL_FEATURES_SYS_INFO_H
#define NHAL_FEATURES_SYS_INFO_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_sys_info_data {
    char os_name[32];    /* "macOS", "Linux", "Web" */
    char os_version[128];
    char arch[16];       /* "arm64", "x86_64", "wasm32" … */
    char cpu_name[128];
    uint32_t logical_cores;
    uint32_t physical_cores;
    uint64_t memory_bytes; /* gesamter Arbeitsspeicher */
    bool memory_is_estimate;
    uint32_t page_size;
    uint32_t cache_line; /* Bytes, 0 = unbekannt */
} nhal_sys_info_data;

typedef struct nhal_sys_info_v1 {
    uint32_t struct_size;
    nhal_status (*get)(nhal_sys_info_data* out);
} nhal_sys_info_v1;

static inline const nhal_sys_info_v1* nhal_get_sys_info_v1(const nhal_context* ctx) {
    return (const nhal_sys_info_v1*)nhal_get(ctx, NHAL_FEATURE_SYS_INFO, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_SYS_INFO_H */
