/*
 * gfx.raytracing – gemeinsame Prüfungen der Backends (Metal, Vulkan, D3D12).
 */
#ifndef NHAL_COMMON_GFX_RAYTRACING_CHECK_H
#define NHAL_COMMON_GFX_RAYTRACING_CHECK_H

#include "nhal/features/gfx/raytracing.h"

#include <stddef.h>

/* NULL = in Ordnung, sonst der Grund. */
static inline const char* nhal_rt_check_build(const nhal_gfx_tlas_build* b, uint32_t max_instances) {
    if (!b || b->struct_size < sizeof *b) return "build fehlt oder struct_size zu klein";
    if (!b->count || b->count > max_instances || !b->instances) return "Instanzen fehlen oder mehr als max_instances";
    if (b->instance_ids)
        for (uint32_t i = 0; i < b->count; ++i)
            if (b->instance_ids[i] > 0xFFFFFFu) return "instance_ids: höchstens 24 Bit (0..0xFFFFFF)";
    return NULL;
}

/* Refit einer TLAS: gleiche Zahl und gleiche BLAS je Instanz wie beim letzten Bau. */
static inline const char* nhal_rt_check_refit(bool allow_update, bool built, uint32_t last_count,
                                              const void* const* last_blas, const nhal_gfx_tlas_build* b) {
    if (!allow_update) return "Refit verlangt allow_update beim Anlegen";
    if (!built || !last_blas) return "Refit erst nach einem Bau";
    if (b->count != last_count) return "Refit: andere Zahl an Instanzen als beim letzten Bau";
    for (uint32_t i = 0; i < b->count; ++i)
        if ((const void*)b->instances[i].blas != last_blas[i]) return "Refit: andere BLAS als beim letzten Bau";
    return NULL;
}

#endif /* NHAL_COMMON_GFX_RAYTRACING_CHECK_H */
