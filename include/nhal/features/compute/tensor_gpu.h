/*
 * compute.tensor_gpu, Version 1: dieselben Rechenarten wie compute.tensor_basic,
 * aber auf der GPU (über gfx.device, Compute-Shader).
 *
 * Plattformunabhängig: nutzt nur gfx.device (Version 2) und bringt seine
 * Shader selbst mit (MSL, WGSL, HLSL, GLSL). Läuft überall, wo gfx.device läuft.
 *
 * Ablauf:
 *   create(device, &ctx)
 *   tensor_create(ctx, 2, shape, daten, &a)      // Puffer auf der GPU
 *   commands_begin(&c)
 *   matmul(ctx, c, a, b, out, 0); relu(ctx, c, out, out2) …   // aufzeichnen
 *   commands_submit(c)
 *   download(out2, ziel, fertig, user)           // Meldung über device->poll()
 *
 * Semantik wie compute.tensor_basic (Formen, Broadcast, Rang 1–4), mit zwei
 * Unterschieden (matmul rechnet in 8×8-Kacheln im Gruppenspeicher):
 *   - Ziel und Quelle müssen verschiedene Tensoren sein (auch elementweise):
 *     WebGPU erlaubt einen Puffer nicht zugleich lesend und schreibend.
 *   - Summen laufen auf der GPU in fester Reihenfolge, aber exp, Division und
 *     Rundung folgen der GPU: Ergebnisse weichen von der CPU-Variante im
 *     Rahmen von float32 ab (Test: relativ 1e-4).
 * Fehler in den Formen kommen sofort als NHAL_ERR_INVALID_ARGUMENT, die Liste
 * bleibt dann unverändert. Jede Rechenart ist ein eigener Compute-Pass;
 * gfx.device setzt die Barrieren dazwischen.
 */
#ifndef NHAL_FEATURES_COMPUTE_TENSOR_GPU_H
#define NHAL_FEATURES_COMPUTE_TENSOR_GPU_H

#include "nhal/features/compute/tensor_basic.h"
#include "nhal/features/gfx/device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_tensor_gpu_context nhal_tensor_gpu_context;
typedef struct nhal_gpu_tensor nhal_gpu_tensor;

typedef struct nhal_compute_tensor_gpu_v1 {
    uint32_t struct_size;
    /* device: die Tabelle aus nhal_get_gfx_device_v2; muss ready() sein. */
    nhal_status (*create)(const nhal_gfx_device_v2* device, nhal_tensor_gpu_context** out);
    void (*destroy)(nhal_tensor_gpu_context* ctx);

    /* init: NULL (Nullen) oder genau so viele Elemente, wie die Form hat. */
    nhal_status (*tensor_create)(nhal_tensor_gpu_context* ctx, uint32_t rank, const uint32_t shape[NHAL_TENSOR_MAX_RANK],
                                 const float* init, nhal_gpu_tensor** out);
    void (*tensor_destroy)(nhal_gpu_tensor* t);
    uint64_t (*element_count)(const nhal_gpu_tensor* t);
    /* Wirkt vor allen danach abgeschickten Befehlslisten (wie buffer_write). */
    nhal_status (*upload)(nhal_gpu_tensor* t, const float* data);
    /* Liest nach der bisher abgeschickten Arbeit; done kommt aus device->poll(). */
    nhal_status (*download)(nhal_gpu_tensor* t, float* dst, nhal_gfx_read_fn done, void* user);

    nhal_status (*matmul)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                          const nhal_gpu_tensor* b, nhal_gpu_tensor* out, uint32_t flags);
    nhal_status (*add)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                       const nhal_gpu_tensor* b, nhal_gpu_tensor* out);
    nhal_status (*mul)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                       const nhal_gpu_tensor* b, nhal_gpu_tensor* out);
    nhal_status (*scale)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a, float factor,
                         nhal_gpu_tensor* out);
    nhal_status (*relu)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                        nhal_gpu_tensor* out);
    nhal_status (*softmax)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                           nhal_gpu_tensor* out);
    nhal_status (*sum_last)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                            nhal_gpu_tensor* out);

    /* Neu, hinten angehängt (vorhanden, wenn struct_size sie abdeckt); Bedeutung wie in tensor_basic.h. */
    nhal_status (*sub)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                       const nhal_gpu_tensor* b, nhal_gpu_tensor* out);
    nhal_status (*div)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                       const nhal_gpu_tensor* b, nhal_gpu_tensor* out);
    nhal_status (*sigmoid)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                           nhal_gpu_tensor* out);
    nhal_status (*tanh_op)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                        nhal_gpu_tensor* out);
    nhal_status (*gelu)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                        nhal_gpu_tensor* out);
    nhal_status (*layer_norm)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a, float eps,
                              nhal_gpu_tensor* out);
    nhal_status (*max_last)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                            nhal_gpu_tensor* out);
    nhal_status (*transpose)(nhal_tensor_gpu_context* ctx, nhal_gfx_commands* c, const nhal_gpu_tensor* a,
                             nhal_gpu_tensor* out);
} nhal_compute_tensor_gpu_v1;

static inline const nhal_compute_tensor_gpu_v1* nhal_get_compute_tensor_gpu_v1(const nhal_context* ctx) {
    return (const nhal_compute_tensor_gpu_v1*)nhal_get(ctx, NHAL_FEATURE_COMPUTE_TENSOR_GPU, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_COMPUTE_TENSOR_GPU_H */
