/*
 * compute.tensor_basic, Version 1: Grundrechenarten auf float32-Tensoren (CPU).
 *
 * Semantik (gleich auf allen Plattformen):
 *   - Tensoren sind Sichten auf Speicher der App: dicht, zeilenweise (die
 *     letzte Achse liegt hintereinander), Rang 1–4. NHAL legt nichts an.
 *   - Ziel und Quelle dürfen bei elementweisen Operationen derselbe Speicher
 *     sein (in place); bei matmul nicht.
 *   - Broadcast (add, mul): b hat dieselbe Form wie a oder die Form der
 *     letzten Achsen von a (z. B. a [8, 16], b [16] = Bias pro Spalte) oder
 *     genau ein Element.
 *   - Summen laufen in fester Reihenfolge (aufsteigender Index). Gleiche
 *     Eingaben ergeben auf einer Plattform immer dasselbe Ergebnis; zwischen
 *     Plattformen kann das letzte Bit abweichen (fused multiply-add).
 *   - softmax ist numerisch stabil (Maximum abgezogen); exp rechnet NHAL
 *     selbst (relativer Fehler < 2e-7), ohne libm. sigmoid, tanh und gelu
 *     bauen darauf auf (tanh nahe 0 über expm1, ohne Auslöschung).
 *   - matmul rechnet in Blöcken (gepackte Stücke, vier Zeilen auf einmal),
 *     jede Summe aber weiter über k aufsteigend: dieselben Bits wie die
 *     einfache Schleife, nur schneller (besonders mit TRANSPOSE_B).
 *   - Fehler (falsche Formen, NULL) kommen sofort als NHAL_ERR_INVALID_ARGUMENT;
 *     das Ziel bleibt dann unverändert.
 *   - Single-threaded; mehrere Threads dürfen gleichzeitig rechnen.
 */
#ifndef NHAL_FEATURES_COMPUTE_TENSOR_BASIC_H
#define NHAL_FEATURES_COMPUTE_TENSOR_BASIC_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NHAL_TENSOR_MAX_RANK 4u

typedef struct nhal_tensor {
    float* data;
    uint32_t rank;                         /* 1..NHAL_TENSOR_MAX_RANK */
    uint32_t shape[NHAL_TENSOR_MAX_RANK];  /* shape[0] = äußerste Achse */
} nhal_tensor;

enum { NHAL_TENSOR_TRANSPOSE_A = 1u << 0, NHAL_TENSOR_TRANSPOSE_B = 1u << 1 };

typedef struct nhal_compute_tensor_basic_v1 {
    uint32_t struct_size;
    /* Rang 2: out[M,N] = op(a) · op(b); op = transponiert, wenn das Flag gesetzt ist. */
    nhal_status (*matmul)(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out, uint32_t flags);
    nhal_status (*add)(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out);
    nhal_status (*mul)(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out);
    nhal_status (*scale)(const nhal_tensor* a, float factor, nhal_tensor* out);
    nhal_status (*relu)(const nhal_tensor* a, nhal_tensor* out);
    /* Über die letzte Achse; out hat dieselbe Form wie a. */
    nhal_status (*softmax)(const nhal_tensor* a, nhal_tensor* out);
    /* Über die letzte Achse; out hat die Form von a ohne die letzte Achse (Rang 1 → ein Element). */
    nhal_status (*sum_last)(const nhal_tensor* a, nhal_tensor* out);
    uint64_t (*element_count)(const nhal_tensor* t); /* 0 bei ungültiger Form */

    /* Neu, hinten angehängt (vorhanden, wenn struct_size sie abdeckt): */
    /* a − b und a / b, Broadcast wie add. */
    nhal_status (*sub)(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out);
    nhal_status (*div)(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out);
    nhal_status (*sigmoid)(const nhal_tensor* a, nhal_tensor* out);
    nhal_status (*tanh_op)(const nhal_tensor* a, nhal_tensor* out); /* Name ohne Konflikt mit tgmath.h */
    /* GELU in der tanh-Näherung: 0,5·x·(1 + tanh(√(2/π)·(x + 0,044715·x³))),
     * gerechnet als x / (1 + e^(−2z)) – gleichwertig, ohne Auslöschung. */
    nhal_status (*gelu)(const nhal_tensor* a, nhal_tensor* out);
    /* Über die letzte Achse: (x − Mittel) / √(Varianz + eps), Varianz ohne Korrektur.
     * Skalierung und Verschiebung pro Spalte danach mit mul/add (Broadcast). */
    nhal_status (*layer_norm)(const nhal_tensor* a, float eps, nhal_tensor* out);
    /* Maximum über die letzte Achse; out wie bei sum_last. */
    nhal_status (*max_last)(const nhal_tensor* a, nhal_tensor* out);
    /* Rang 2: out[N, M] = aᵀ; nicht in place. */
    nhal_status (*transpose)(const nhal_tensor* a, nhal_tensor* out);
} nhal_compute_tensor_basic_v1;

static inline const nhal_compute_tensor_basic_v1* nhal_get_compute_tensor_basic_v1(const nhal_context* ctx) {
    return (const nhal_compute_tensor_basic_v1*)nhal_get(ctx, NHAL_FEATURE_COMPUTE_TENSOR_BASIC, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_COMPUTE_TENSOR_BASIC_H */
