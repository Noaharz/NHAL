/*
 * sys.random, Version 1: sichere Zufallszahlen vom Betriebssystem.
 *
 * Semantik (gleich auf allen Plattformen):
 *   - fill() füllt den Puffer mit kryptografisch sicheren Zufallsbytes
 *     (geeignet für Schlüssel, Token, Nonces). Es kommt immer alles oder ein
 *     Fehler; nie weniger Bytes und nie schwächerer Ersatz.
 *   - below() liefert eine gleichverteilte Zahl in [0, bound) ohne
 *     Modulo-Verzerrung; bound 0 ist ein Fehler.
 *   - Beide sind threadsicher und blockieren nach dem Start des Systems nie.
 *
 * Plattformabhängig:
 *   - macOS: arc4random_buf (vom Kernel gespeist).
 *   - Linux: getrandom(), bei sehr alten Kerneln /dev/urandom.
 *   - Windows: BCryptGenRandom (Systemquelle).
 *   - Web: crypto.getRandomValues über getentropy von Emscripten.
 *   - Xernel: geplant, Xernel hat noch keine Zufallsquelle.
 */
#ifndef NHAL_FEATURES_SYS_RANDOM_H
#define NHAL_FEATURES_SYS_RANDOM_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_sys_random_v1 {
    uint32_t struct_size;
    nhal_status (*fill)(void* buffer, size_t size);
    nhal_status (*below)(uint64_t bound, uint64_t* out);
} nhal_sys_random_v1;

static inline const nhal_sys_random_v1* nhal_get_sys_random_v1(const nhal_context* ctx) {
    return (const nhal_sys_random_v1*)nhal_get(ctx, NHAL_FEATURE_SYS_RANDOM, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_SYS_RANDOM_H */
