/*
 * gfx.raytracing – gemeinsame Prüfungen der Backends (Metal, Vulkan, D3D12).
 */
#ifndef NHAL_COMMON_GFX_RAYTRACING_CHECK_H
#define NHAL_COMMON_GFX_RAYTRACING_CHECK_H

#include "nhal/features/gfx/raytracing.h"

#include <stddef.h>

/* Prüft eine BLAS-Beschreibung (Dreiecke oder AABBs); NULL = in Ordnung, sonst der Grund. */
static inline const char* nhal_rt_check_blas(const nhal_gfx_blas_desc* d) {
    if (d->aabbs) {
        if (d->vertices || d->indices) return "AABB-BLAS: vertices und indices bleiben NULL";
        if (!(d->aabbs->usage & NHAL_GFX_BUFFER_VERTEX)) return "AABB-Puffer braucht Usage VERTEX";
        if (d->aabb_stride < 24u || d->aabb_stride % 8u || d->aabb_offset % 8u || !d->aabb_count)
            return "aabb_stride ≥ 24 und Vielfaches von 8, Offset durch 8 teilbar, aabb_count > 0";
        const uint64_t bytes = (uint64_t)d->aabb_stride * (d->aabb_count - 1u) + 24u;
        if (d->aabb_offset > d->aabbs->size || bytes > d->aabbs->size - d->aabb_offset)
            return "AABBs reichen über den Puffer hinaus";
        return NULL;
    }
    if (!d->vertices || !(d->vertices->usage & NHAL_GFX_BUFFER_VERTEX))
        return "BLAS braucht einen Vertex-Puffer mit Usage VERTEX";
    if (d->vertex_stride < 12u || d->vertex_stride % 4u || d->vertex_offset % 4u || !d->vertex_count)
        return "vertex_stride ≥ 12 und Vielfaches von 4, Offset durch 4 teilbar";
    const uint64_t vbytes = (uint64_t)d->vertex_stride * (d->vertex_count - 1u) + 12u;
    if (d->vertex_offset > d->vertices->size || vbytes > d->vertices->size - d->vertex_offset)
        return "Vertices reichen über den Puffer hinaus";
    if (!d->triangle_count) return "triangle_count ist 0";
    if (d->indices) {
        const uint64_t isz = d->index_format == NHAL_GFX_INDEX_UINT32 ? 4u : 2u;
        if (!(d->indices->usage & NHAL_GFX_BUFFER_INDEX) || d->index_offset % isz || d->index_offset > d->indices->size ||
            (uint64_t)d->triangle_count * 3u * isz > d->indices->size - d->index_offset)
            return "Index-Puffer: Usage INDEX, Offset oder Größe ungültig";
    } else if ((uint64_t)d->triangle_count * 3u > d->vertex_count) {
        return "Ohne Indizes braucht jedes Dreieck drei eigene Vertices";
    }
    return NULL;
}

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
