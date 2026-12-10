/*
 * gfx.buffer_address, Version 1: GPU-Adressen von Puffern (uint64).
 *
 * Shader lesen und schreiben Puffer über Zeiger statt über Bindungen, etwa
 * Vertex- und Index-Puffer beim Raytracing oder Listen von Puffern in einem
 * Puffer. Die Adresse kommt als uint64 in Push-Konstanten oder einen Puffer;
 * address + n ist Byte n des Puffers.
 *
 * Baut auf gfx.device (Version 2) auf. Jeder Puffer hat eine Adresse, eine
 * eigene Usage braucht es nicht. Die Adresse gilt, bis der Puffer freigegeben
 * wird.
 *
 * Puffer, die ein Shader nur über die Adresse erreicht, meldet pass_use() im
 * Pass an, bevor gezeichnet oder dispatcht wird. Metal macht sie damit für
 * den Pass zugänglich und ordnet Lesen und Schreiben richtig ein; Vulkan
 * braucht das nicht, Aufrufe dort sind erlaubt und kosten nichts. Ohne
 * pass_use ist das Ergebnis auf Metal undefiniert.
 *
 * Shader (Slang): Zeiger wie in C, z. B. float* in einer Konstanten-Struktur.
 * Es gibt sie nur für Metal und SPIR-V; solche Shader beginnen mit der Zeile
 *   // nhal: targets msl spirv
 * damit ./nhal shader keine HLSL- und WGSL-Fassung erzeugt.
 * GLSL (Vulkan): GL_EXT_buffer_reference.
 *
 * Verfügbarkeit: Metal ab macOS 13 (MTLBuffer.gpuAddress); Vulkan mit
 * bufferDeviceAddress und shaderInt64. D3D12 lehnt ab, weil HLSL keine Zeiger
 * kennt, ebenso WebGPU.
 */
#ifndef NHAL_FEATURES_GFX_BUFFER_ADDRESS_H
#define NHAL_FEATURES_GFX_BUFFER_ADDRESS_H

#include "nhal/features/gfx/device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_gfx_buffer_address_v1 {
    uint32_t struct_size;
    /* GPU-Adresse von Byte 0 des Puffers; 0 bei NULL. */
    uint64_t (*address)(nhal_gfx_buffer* buffer);
    /* Puffer, den Shader in diesem Pass über die Adresse erreichen;
     * write = Shader schreiben hinein. Gilt bis pass_end. */
    void (*pass_use)(nhal_gfx_pass* pass, nhal_gfx_buffer* buffer, bool write);
} nhal_gfx_buffer_address_v1;

static inline const nhal_gfx_buffer_address_v1* nhal_get_gfx_buffer_address_v1(const nhal_context* ctx) {
    return (const nhal_gfx_buffer_address_v1*)nhal_get(ctx, NHAL_FEATURE_GFX_BUFFER_ADDRESS, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX_BUFFER_ADDRESS_H */
