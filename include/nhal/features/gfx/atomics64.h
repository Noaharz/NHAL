/*
 * gfx.atomics64, Version 1: atomares Minimum und Maximum auf uint64 in
 * Storage-Puffern.
 *
 * Typischer Einsatz: Tiefe und ID in einem Wert (Tiefe in den oberen 32 Bit)
 * per atomarem Min/Max schreiben, z. B. für Visibility-Buffer oder
 * Software-Rasterisierung.
 *
 * Das Feature hat keine eigenen Aufrufe: Ist es da, dürfen Compute-Shader
 * die Operationen nutzen. Andere 64-Bit-Atomics (Addieren, Tauschen) gibt es
 * nicht, weil Metal nur Min und Max kann.
 *
 * Shader (Slang, aus nhal.slangh):
 *   NHAL_RESOURCE(RWStructuredBuffer<uint64_t>, zellen, u, 0, 0);
 *   nhal_atomic_max_u64(zellen, index, wert);
 *   nhal_atomic_min_u64(zellen, index, wert);
 * Die Hilfsfunktionen sind nötig, weil Slang für Metal sonst eine Form
 * erzeugt, die Metal nicht übersetzt. Sie geben nichts zurück. Für WGSL gibt
 * es sie nicht; solche Shader beginnen mit
 *   // nhal: targets msl hlsl spirv
 * GLSL (Vulkan): GL_EXT_shader_atomic_int64, atomicMin/atomicMax auf uint64_t.
 *
 * Verfügbarkeit: Metal ab GPU-Familie Apple8 (M2, A15); Vulkan mit
 * shaderBufferInt64Atomics und shaderInt64; D3D12 ab Shader-Modell 6.6 über
 * DXC (dxcompiler.dll und dxil.dll neben der App). Auf D3D12 übersetzt NHAL
 * dann alle Compute-Shader mit DXC (cs_6_6). WebGPU lehnt ab.
 */
#ifndef NHAL_FEATURES_GFX_ATOMICS64_H
#define NHAL_FEATURES_GFX_ATOMICS64_H

#include "nhal/features/gfx/device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_gfx_atomics64_v1 {
    uint32_t struct_size;
} nhal_gfx_atomics64_v1;

static inline const nhal_gfx_atomics64_v1* nhal_get_gfx_atomics64_v1(const nhal_context* ctx) {
    return (const nhal_gfx_atomics64_v1*)nhal_get(ctx, NHAL_FEATURE_GFX_ATOMICS64, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX_ATOMICS64_H */
