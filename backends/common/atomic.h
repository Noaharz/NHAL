/*
 * Atomare 32-Bit-Werte für Backends (intern). C11-Atomics, wo es sie gibt;
 * MSVC (ohne Clang) bekommt Interlocked-Funktionen, weil <stdatomic.h> dort
 * nur mit einem experimentellen Schalter geht. Laden mit Acquire-, Speichern
 * mit Release-Semantik (MSVC: volle Barriere).
 */
#ifndef NHAL_COMMON_ATOMIC_H
#define NHAL_COMMON_ATOMIC_H

#include <stdint.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>

typedef volatile long nhal_atomic_u32;
static inline void nhal_atomic_init(nhal_atomic_u32* a, uint32_t v) { *a = (long)v; }
static inline uint32_t nhal_atomic_load(nhal_atomic_u32* a) { return (uint32_t)_InterlockedOr(a, 0); }
static inline void nhal_atomic_store(nhal_atomic_u32* a, uint32_t v) { _InterlockedExchange(a, (long)v); }

#else
#include <stdatomic.h>

typedef _Atomic uint32_t nhal_atomic_u32;
static inline void nhal_atomic_init(nhal_atomic_u32* a, uint32_t v) { atomic_init(a, v); }
static inline uint32_t nhal_atomic_load(nhal_atomic_u32* a) { return atomic_load_explicit(a, memory_order_acquire); }
static inline void nhal_atomic_store(nhal_atomic_u32* a, uint32_t v) { atomic_store_explicit(a, v, memory_order_release); }

#endif

#endif /* NHAL_COMMON_ATOMIC_H */
