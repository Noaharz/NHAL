/*
 * compute.tensor_gpu – plattformunabhängig auf der Tabelle von gfx.device.
 *
 * Ein Shader-Modul mit einem Einstiegspunkt je Rechenart; jede ist ein
 * Compute-Pass mit einem Thread je Ergebniswert (softmax, layer_norm,
 * sum_last und max_last: je Zeile). tanh und gelu klemmen das Argument von
 * tanh auf ±15 (dort ist es in float schon ±1; manche GPUs liefern sonst NaN). matmul rechnet in Kacheln: eine Gruppe (64 Threads) je 8×8-Block
 * von out; Stücke von a und b (8×8) laden die Threads gemeinsam in den
 * Gruppenspeicher. Jeder Thread summiert seinen Wert weiter über q
 * aufsteigend – dieselbe Reihenfolge wie ohne Kacheln. Die Kachel ergibt sich
 * aus der Gruppen-ID (nb = Kacheln je Zeile), damit die Barrieren in
 * gleichförmigem Kontrollfluss liegen. Bindungen: Slot 0 = a, Slot 1 = b (sonst ein kleiner Platzhalter),
 * Slot 2 = Ziel; Größen und Faktor als Push-Konstanten (32 Bytes).
 * Große Tensoren verteilen sich über zwei Dispatch-Achsen (höchstens 65535
 * Gruppen je Achse): Index = y · stride + x.
 */
#include "nhal/features/compute/tensor_gpu.h"
#include "nhal/nhal_backend.h"

#include <string.h>

#define WG 64u

enum { OP_MATMUL, OP_ADD, OP_MUL, OP_SCALE, OP_RELU, OP_SOFTMAX, OP_SUM, OP_SUB, OP_DIV, OP_SIGMOID, OP_TANH, OP_GELU,
       OP_LNORM, OP_MAX, OP_TRANSPOSE, OP_COUNT };
static const char* const k_entries[OP_COUNT] = { "t_matmul", "t_add",  "t_mul",  "t_scale", "t_relu",
                                                 "t_softmax", "t_sum", "t_sub",  "t_div",   "t_sigmoid",
                                                 "t_tanh",   "t_gelu", "t_lnorm", "t_max",  "t_transpose" };

/* Push-Konstanten (32 Bytes, gleiche Reihenfolge in allen Sprachen). */
typedef struct params {
    uint32_t total, m, n, k, flags, nb, stride;
    float f;
} params;

/* ── Shader ────────────────────────────────────────────────────────────── */

static const char* const k_msl[2] = {
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct P { uint total, m, n, k, flags, nb, stride; float f; };\n"
    "#define ARGS device const float* a [[buffer(0)]], device const float* b [[buffer(1)]], device float* o [[buffer(2)]], "
    "constant P& p [[buffer(30)]], uint2 gid [[thread_position_in_grid]]\n"
    "#define IDX uint i = gid.y * p.stride + gid.x; if (i >= p.total) return;\n"
    "kernel void t_matmul(device const float* a [[buffer(0)]], device const float* b [[buffer(1)]],\n"
    "                     device float* o [[buffer(2)]], constant P& p [[buffer(30)]],\n"
    "                     uint2 wg [[threadgroup_position_in_grid]], uint l [[thread_index_in_threadgroup]]) {\n"
    "    threadgroup float As[64]; threadgroup float Bs[64];\n"
    "    uint g = wg.y * (p.stride / 64u) + wg.x; if (g * 64u >= p.total) return;\n"
    "    uint lr = l / 8u, lc = l % 8u, r = (g / p.nb) * 8u + lr, c = (g % p.nb) * 8u + lc; float s = 0.0;\n"
    "    for (uint t = 0; t < p.k; t += 8u) {\n"
    "        uint qa = t + lc, qb = t + lr;\n"
    "        As[l] = (r < p.m && qa < p.k) ? ((p.flags & 1u) ? a[qa * p.m + r] : a[r * p.k + qa]) : 0.0;\n"
    "        Bs[l] = (c < p.n && qb < p.k) ? ((p.flags & 2u) ? b[c * p.k + qb] : b[qb * p.n + c]) : 0.0;\n"
    "        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "        uint e = min(8u, p.k - t);\n"
    "        for (uint q = 0; q < e; ++q) s += As[lr * 8u + q] * Bs[q * 8u + lc];\n"
    "        threadgroup_barrier(mem_flags::mem_threadgroup); }\n"
    "    if (r < p.m && c < p.n) o[r * p.n + c] = s; }\n"
    "kernel void t_add(ARGS) { IDX o[i] = a[i] + b[i % p.nb]; }\n"
    "kernel void t_mul(ARGS) { IDX o[i] = a[i] * b[i % p.nb]; }\n"
    "kernel void t_scale(ARGS) { IDX o[i] = a[i] * p.f; }\n"
    "kernel void t_relu(ARGS) { IDX o[i] = max(a[i], 0.0f); }\n"
    "kernel void t_softmax(ARGS) { IDX uint base = i * p.k; float mx = a[base];\n"
    "    for (uint q = 1; q < p.k; ++q) mx = max(mx, a[base + q]);\n"
    "    float s = 0.0; for (uint q = 0; q < p.k; ++q) { float e = exp(a[base + q] - mx); o[base + q] = e; s += e; }\n"
    "    for (uint q = 0; q < p.k; ++q) o[base + q] = o[base + q] / s; }\n",
    "kernel void t_sum(ARGS) { IDX uint base = i * p.k; float s = 0.0;\n"
    "    for (uint q = 0; q < p.k; ++q) s += a[base + q]; o[i] = s; }\n"
    "kernel void t_sub(ARGS) { IDX o[i] = a[i] - b[i % p.nb]; }\n"
    "kernel void t_div(ARGS) { IDX o[i] = a[i] / b[i % p.nb]; }\n"
    "kernel void t_sigmoid(ARGS) { IDX o[i] = 1.0 / (1.0 + precise::exp(-a[i])); }\n"
    "kernel void t_tanh(ARGS) { IDX o[i] = precise::tanh(clamp(a[i], -15.0f, 15.0f)); }\n"
    "kernel void t_gelu(ARGS) { IDX float x = a[i];\n"
    "    o[i] = x / (1.0 + precise::exp(clamp(-1.5957691216f * (x + 0.044715f * x * x * x), -80.0f, 80.0f))); }\n"
    "kernel void t_lnorm(ARGS) { IDX uint base = i * p.k; float s = 0.0;\n"
    "    for (uint q = 0; q < p.k; ++q) s += a[base + q]; float mean = s / float(p.k); float v = 0.0;\n"
    "    for (uint q = 0; q < p.k; ++q) { float d = a[base + q] - mean; v += d * d; }\n"
    "    float inv = 1.0 / precise::sqrt(v / float(p.k) + p.f);\n"
    "    for (uint q = 0; q < p.k; ++q) o[base + q] = (a[base + q] - mean) * inv; }\n"
    "kernel void t_max(ARGS) { IDX uint base = i * p.k; float s = a[base];\n"
    "    for (uint q = 1; q < p.k; ++q) s = max(s, a[base + q]); o[i] = s; }\n"
    "kernel void t_transpose(ARGS) { IDX o[i] = a[(i % p.m) * p.n + i / p.m]; }\n"
};

static const char* const k_wgsl[2] = {
    "struct P { total: u32, m: u32, n: u32, k: u32, flags: u32, nb: u32, stride: u32, f: f32 };\n"
    "@group(0) @binding(0) var<storage, read> a: array<f32>;\n"
    "@group(0) @binding(1) var<storage, read> b: array<f32>;\n"
    "@group(0) @binding(2) var<storage, read_write> o: array<f32>;\n"
    "@group(3) @binding(0) var<uniform> p: P;\n"
    "fn idx(g: vec3<u32>) -> u32 { return g.y * p.stride + g.x; }\n"
    "var<workgroup> As: array<f32, 64>;\n"
    "var<workgroup> Bs: array<f32, 64>;\n"
    "@compute @workgroup_size(64) fn t_matmul(@builtin(workgroup_id) wg: vec3<u32>,\n"
    "                                         @builtin(local_invocation_index) l: u32) {\n"
    "    let g = wg.y * (p.stride / 64u) + wg.x; if (g * 64u >= p.total) { return; }\n"
    "    let lr = l / 8u; let lc = l % 8u; let r = (g / p.nb) * 8u + lr; let c = (g % p.nb) * 8u + lc; var s = 0.0;\n"
    "    for (var t = 0u; t < p.k; t += 8u) {\n"
    "        let qa = t + lc; let qb = t + lr;\n"
    "        var x = 0.0; if (r < p.m && qa < p.k) { if ((p.flags & 1u) != 0u) { x = a[qa * p.m + r]; } else { x = a[r * p.k + qa]; } }\n"
    "        var y = 0.0; if (c < p.n && qb < p.k) { if ((p.flags & 2u) != 0u) { y = b[c * p.k + qb]; } else { y = b[qb * p.n + c]; } }\n"
    "        As[l] = x; Bs[l] = y;\n"
    "        workgroupBarrier();\n"
    "        let e = min(8u, p.k - t);\n"
    "        for (var q = 0u; q < e; q++) { s += As[lr * 8u + q] * Bs[q * 8u + lc]; }\n"
    "        workgroupBarrier(); }\n"
    "    if (r < p.m && c < p.n) { o[r * p.n + c] = s; } }\n"
    "@compute @workgroup_size(64) fn t_add(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = a[i] + b[i % p.nb]; }\n"
    "@compute @workgroup_size(64) fn t_mul(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = a[i] * b[i % p.nb]; }\n"
    "@compute @workgroup_size(64) fn t_scale(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = a[i] * p.f; }\n"
    "@compute @workgroup_size(64) fn t_relu(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = max(a[i], 0.0); }\n"
    "@compute @workgroup_size(64) fn t_softmax(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; }\n"
    "    let base = i * p.k; var mx = a[base];\n"
    "    for (var q = 1u; q < p.k; q++) { mx = max(mx, a[base + q]); }\n"
    "    var s = 0.0; for (var q = 0u; q < p.k; q++) { let e = exp(a[base + q] - mx); o[base + q] = e; s += e; }\n"
    "    for (var q = 0u; q < p.k; q++) { o[base + q] = o[base + q] / s; } }\n",
    "@compute @workgroup_size(64) fn t_sum(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; }\n"
    "    let base = i * p.k; var s = 0.0; for (var q = 0u; q < p.k; q++) { s += a[base + q]; } o[i] = s; }\n"
    "@compute @workgroup_size(64) fn t_sub(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = a[i] - b[i % p.nb]; }\n"
    "@compute @workgroup_size(64) fn t_div(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = a[i] / b[i % p.nb]; }\n"
    "@compute @workgroup_size(64) fn t_sigmoid(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = 1.0 / (1.0 + exp(-a[i])); }\n"
    "@compute @workgroup_size(64) fn t_tanh(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = tanh(clamp(a[i], -15.0, 15.0)); }\n"
    "@compute @workgroup_size(64) fn t_gelu(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } let x = a[i];\n"
    "    o[i] = x / (1.0 + exp(clamp(-1.5957691216 * (x + 0.044715 * x * x * x), -80.0, 80.0))); }\n"
    "@compute @workgroup_size(64) fn t_lnorm(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; }\n"
    "    let base = i * p.k; var s = 0.0; for (var q = 0u; q < p.k; q++) { s += a[base + q]; }\n"
    "    let mean = s / f32(p.k); var v = 0.0;\n"
    "    for (var q = 0u; q < p.k; q++) { let d = a[base + q] - mean; v += d * d; }\n"
    "    let inv = 1.0 / sqrt(v / f32(p.k) + p.f);\n"
    "    for (var q = 0u; q < p.k; q++) { o[base + q] = (a[base + q] - mean) * inv; } }\n"
    "@compute @workgroup_size(64) fn t_max(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; }\n"
    "    let base = i * p.k; var s = a[base]; for (var q = 1u; q < p.k; q++) { s = max(s, a[base + q]); } o[i] = s; }\n"
    "@compute @workgroup_size(64) fn t_transpose(@builtin(global_invocation_id) g: vec3<u32>) {\n"
    "    let i = idx(g); if (i >= p.total) { return; } o[i] = a[(i % p.m) * p.n + i / p.m]; }\n"
};

static const char* const k_hlsl[2] = {
    "StructuredBuffer<float> a : register(t0, space0);\n"
    "StructuredBuffer<float> b : register(t1, space0);\n"
    "RWStructuredBuffer<float> o : register(u2, space0);\n"
    "cbuffer P : register(b0, space3) { uint total, m, n, k, flags, nb, stride; float f; };\n"
    "#define KERNEL(name) [numthreads(NHAL_WORKGROUP_SIZE)] void name(uint3 g : SV_DispatchThreadID)\n"
    "#define IDX uint i = g.y * stride + g.x; if (i >= total) return;\n"
    "groupshared float As[64]; groupshared float Bs[64];\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void t_matmul(uint3 wg : SV_GroupID, uint l : SV_GroupIndex) {\n"
    "    uint g = wg.y * (stride / 64u) + wg.x; if (g * 64u >= total) return;\n"
    "    uint lr = l / 8u, lc = l % 8u, r = (g / nb) * 8u + lr, c = (g % nb) * 8u + lc; float s = 0.0;\n"
    "    for (uint t = 0; t < k; t += 8u) {\n"
    "        uint qa = t + lc, qb = t + lr;\n"
    "        float x = 0.0, y = 0.0;\n"
    "        if (r < m && qa < k) x = (flags & 1u) ? a[qa * m + r] : a[r * k + qa];\n"
    "        if (c < n && qb < k) y = (flags & 2u) ? b[c * k + qb] : b[qb * n + c];\n"
    "        As[l] = x; Bs[l] = y;\n"
    "        GroupMemoryBarrierWithGroupSync();\n"
    "        uint e = min(8u, k - t);\n"
    "        for (uint q = 0; q < e; ++q) s += As[lr * 8u + q] * Bs[q * 8u + lc];\n"
    "        GroupMemoryBarrierWithGroupSync(); }\n"
    "    if (r < m && c < n) o[r * n + c] = s; }\n"
    "KERNEL(t_add) { IDX o[i] = a[i] + b[i % nb]; }\n"
    "KERNEL(t_mul) { IDX o[i] = a[i] * b[i % nb]; }\n"
    "KERNEL(t_scale) { IDX o[i] = a[i] * f; }\n"
    "KERNEL(t_relu) { IDX o[i] = max(a[i], 0.0); }\n"
    "KERNEL(t_softmax) { IDX uint base = i * k; float mx = a[base];\n"
    "    for (uint q = 1; q < k; ++q) mx = max(mx, a[base + q]);\n"
    "    float s = 0.0; for (uint q2 = 0; q2 < k; ++q2) { float e = exp(a[base + q2] - mx); o[base + q2] = e; s += e; }\n"
    "    for (uint q3 = 0; q3 < k; ++q3) o[base + q3] = o[base + q3] / s; }\n",
    "KERNEL(t_sum) { IDX uint base = i * k; float s = 0.0;\n"
    "    for (uint q = 0; q < k; ++q) s += a[base + q]; o[i] = s; }\n"
    "KERNEL(t_sub) { IDX o[i] = a[i] - b[i % nb]; }\n"
    "KERNEL(t_div) { IDX o[i] = a[i] / b[i % nb]; }\n"
    "KERNEL(t_sigmoid) { IDX o[i] = 1.0 / (1.0 + exp(-a[i])); }\n"
    "KERNEL(t_tanh) { IDX o[i] = tanh(clamp(a[i], -15.0, 15.0)); }\n"
    "KERNEL(t_gelu) { IDX float x = a[i];\n"
    "    o[i] = x / (1.0 + exp(clamp(-1.5957691216 * (x + 0.044715 * x * x * x), -80.0, 80.0))); }\n"
    "KERNEL(t_lnorm) { IDX uint base = i * k; float s = 0.0;\n"
    "    for (uint q = 0; q < k; ++q) s += a[base + q]; float mean = s / (float)k; float v = 0.0;\n"
    "    for (uint q2 = 0; q2 < k; ++q2) { float d = a[base + q2] - mean; v += d * d; }\n"
    "    float inv = 1.0 / sqrt(v / (float)k + f);\n"
    "    for (uint q3 = 0; q3 < k; ++q3) o[base + q3] = (a[base + q3] - mean) * inv; }\n"
    "KERNEL(t_max) { IDX uint base = i * k; float s = a[base];\n"
    "    for (uint q = 1; q < k; ++q) s = max(s, a[base + q]); o[i] = s; }\n"
    "KERNEL(t_transpose) { IDX o[i] = a[(i % m) * n + i / m]; }\n"
};

static const char* const k_glsl[2] = {
    "layout(set = 0, binding = 0) readonly buffer A { float a[]; };\n"
    "layout(set = 0, binding = 1) readonly buffer B { float b[]; };\n"
    "layout(set = 0, binding = 2) buffer O { float o[]; };\n"
    "layout(push_constant) uniform P { uint total, m, n, k, flags, nb, stride; float f; } p;\n"
    "uint idx() { return gl_GlobalInvocationID.y * p.stride + gl_GlobalInvocationID.x; }\n"
    "shared float As[64]; shared float Bs[64];\n"
    "void t_matmul() { uint g = gl_WorkGroupID.y * (p.stride / 64u) + gl_WorkGroupID.x; if (g * 64u >= p.total) return;\n"
    "    uint l = gl_LocalInvocationIndex, lr = l / 8u, lc = l % 8u;\n"
    "    uint r = (g / p.nb) * 8u + lr, c = (g % p.nb) * 8u + lc; float s = 0.0;\n"
    "    for (uint t = 0u; t < p.k; t += 8u) {\n"
    "        uint qa = t + lc, qb = t + lr; float x = 0.0, y = 0.0;\n"
    "        if (r < p.m && qa < p.k) x = (p.flags & 1u) != 0u ? a[qa * p.m + r] : a[r * p.k + qa];\n"
    "        if (c < p.n && qb < p.k) y = (p.flags & 2u) != 0u ? b[c * p.k + qb] : b[qb * p.n + c];\n"
    "        As[l] = x; Bs[l] = y;\n"
    "        barrier();\n"
    "        uint e = min(8u, p.k - t);\n"
    "        for (uint q = 0u; q < e; ++q) s += As[lr * 8u + q] * Bs[q * 8u + lc];\n"
    "        barrier(); }\n"
    "    if (r < p.m && c < p.n) o[r * p.n + c] = s; }\n"
    "void t_add() { uint i = idx(); if (i >= p.total) return; o[i] = a[i] + b[i % p.nb]; }\n"
    "void t_mul() { uint i = idx(); if (i >= p.total) return; o[i] = a[i] * b[i % p.nb]; }\n"
    "void t_scale() { uint i = idx(); if (i >= p.total) return; o[i] = a[i] * p.f; }\n"
    "void t_relu() { uint i = idx(); if (i >= p.total) return; o[i] = max(a[i], 0.0); }\n"
    "void t_softmax() { uint i = idx(); if (i >= p.total) return; uint base = i * p.k; float mx = a[base];\n"
    "    for (uint q = 1u; q < p.k; ++q) mx = max(mx, a[base + q]);\n"
    "    float s = 0.0; for (uint q = 0u; q < p.k; ++q) { float e = exp(a[base + q] - mx); o[base + q] = e; s += e; }\n"
    "    for (uint q = 0u; q < p.k; ++q) o[base + q] = o[base + q] / s; }\n",
    "void t_sum() { uint i = idx(); if (i >= p.total) return; uint base = i * p.k; float s = 0.0;\n"
    "    for (uint q = 0u; q < p.k; ++q) s += a[base + q]; o[i] = s; }\n"
    "void t_sub() { uint i = idx(); if (i >= p.total) return; o[i] = a[i] - b[i % p.nb]; }\n"
    "void t_div() { uint i = idx(); if (i >= p.total) return; o[i] = a[i] / b[i % p.nb]; }\n"
    "void t_sigmoid() { uint i = idx(); if (i >= p.total) return; o[i] = 1.0 / (1.0 + exp(-a[i])); }\n"
    "void t_tanh() { uint i = idx(); if (i >= p.total) return; o[i] = tanh(clamp(a[i], -15.0, 15.0)); }\n"
    "void t_gelu() { uint i = idx(); if (i >= p.total) return; float x = a[i];\n"
    "    o[i] = x / (1.0 + exp(clamp(-1.5957691216 * (x + 0.044715 * x * x * x), -80.0, 80.0))); }\n"
    "void t_lnorm() { uint i = idx(); if (i >= p.total) return; uint base = i * p.k; float s = 0.0;\n"
    "    for (uint q = 0u; q < p.k; ++q) s += a[base + q]; float mean = s / float(p.k); float v = 0.0;\n"
    "    for (uint q = 0u; q < p.k; ++q) { float d = a[base + q] - mean; v += d * d; }\n"
    "    float inv = 1.0 / sqrt(v / float(p.k) + p.f);\n"
    "    for (uint q = 0u; q < p.k; ++q) o[base + q] = (a[base + q] - mean) * inv; }\n"
    "void t_max() { uint i = idx(); if (i >= p.total) return; uint base = i * p.k; float s = a[base];\n"
    "    for (uint q = 1u; q < p.k; ++q) s = max(s, a[base + q]); o[i] = s; }\n"
    "void t_transpose() { uint i = idx(); if (i >= p.total) return; o[i] = a[(i % p.m) * p.n + i / p.m]; }\n"
};

/* ── Zustand ───────────────────────────────────────────────────────────── */

struct nhal_tensor_gpu_context {
    const nhal_gfx_device_v2* G;
    char* src[4]; /* zusammengesetzte Quelltexte (MSL, WGSL, HLSL, GLSL) */
    size_t src_bytes[4];
    nhal_gfx_shader* shader;
    nhal_gfx_pipeline* pipelines[OP_COUNT];
    nhal_gfx_buffer* dummy;
};

struct nhal_gpu_tensor {
    nhal_tensor_gpu_context* ctx;
    nhal_gfx_buffer* buf;
    uint32_t rank;
    uint32_t shape[NHAL_TENSOR_MAX_RANK];
    uint64_t count;
};

static const nhal_allocator* g_alloc;

static nhal_status bad(const char* why) { return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why); }

static uint64_t count_of(uint32_t rank, const uint32_t* shape) {
    if (!shape || rank < 1 || rank > NHAL_TENSOR_MAX_RANK) return 0;
    uint64_t n = 1;
    for (uint32_t i = 0; i < rank; ++i) {
        if (!shape[i]) return 0;
        n *= shape[i];
        if (n > 0x3FFFFFFFull) return 0; /* Index bleibt in uint32, Puffer unter 4 GiB */
    }
    return n;
}

/* ── Anlegen ───────────────────────────────────────────────────────────── */

static void ctx_destroy(nhal_tensor_gpu_context* c) {
    if (!c) return;
    for (int i = 0; i < OP_COUNT; ++i) c->G->pipeline_destroy(c->pipelines[i]);
    c->G->shader_destroy(c->shader);
    c->G->buffer_destroy(c->dummy);
    for (int i = 0; i < 4; ++i)
        if (c->src[i]) g_alloc->free(g_alloc->user, c->src[i], c->src_bytes[i]);
    g_alloc->free(g_alloc->user, c, sizeof *c);
}

static nhal_status ctx_create(const nhal_gfx_device_v2* G, nhal_tensor_gpu_context** out) {
    if (!out) return bad("out ist NULL");
    *out = NULL;
    if (!G) return bad("device fehlt");
    nhal_status s = G->ready();
    if (s.code) return s;
    nhal_tensor_gpu_context* c = (nhal_tensor_gpu_context*)g_alloc->alloc(g_alloc->user, sizeof *c, _Alignof(nhal_tensor_gpu_context));
    if (!c) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Kontext");
    memset(c, 0, sizeof *c);
    c->G = G;
    /* Quelltexte stehen in zwei Teilen (ISO C garantiert nur 4095 Zeichen je Literal). */
    const char* const* parts[4] = { k_msl, k_wgsl, k_hlsl, k_glsl };
    for (int i = 0; i < 4; ++i) {
        const size_t n0 = strlen(parts[i][0]), n1 = strlen(parts[i][1]);
        c->src_bytes[i] = n0 + n1 + 1u;
        c->src[i] = (char*)g_alloc->alloc(g_alloc->user, c->src_bytes[i], 1);
        if (!c->src[i]) {
            ctx_destroy(c);
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Shader-Quelltexte");
        }
        memcpy(c->src[i], parts[i][0], n0);
        memcpy(c->src[i] + n0, parts[i][1], n1 + 1u);
    }
    const nhal_gfx_shader_desc sd = { c->src[0], c->src[1], c->src[2], NULL, 0, c->src[3] };
    if ((s = G->shader_create(&sd, &c->shader)).code) {
        ctx_destroy(c);
        return s;
    }
    nhal_gfx_binding_desc b[3];
    memset(b, 0, sizeof b);
    for (uint32_t i = 0; i < 3; ++i) {
        b[i].slot = i;
        b[i].kind = i < 2 ? NHAL_GFX_BIND_READ_STORAGE_BUFFER : NHAL_GFX_BIND_STORAGE_BUFFER;
        b[i].stages = NHAL_GFX_STAGE_COMPUTE;
    }
    for (int op = 0; op < OP_COUNT; ++op) {
        nhal_gfx_compute_pipeline_desc pd;
        memset(&pd, 0, sizeof pd);
        pd.shader = c->shader;
        pd.entry = k_entries[op];
        pd.binding_count = 3;
        pd.bindings = b;
        pd.constants_size = sizeof(params);
        pd.workgroup_size[0] = WG;
        pd.workgroup_size[1] = pd.workgroup_size[2] = 1;
        if ((s = G->compute_pipeline_create(&pd, &c->pipelines[op])).code) {
            ctx_destroy(c);
            return s;
        }
    }
    const nhal_gfx_buffer_desc dd = { 256, NHAL_GFX_BUFFER_STORAGE };
    if ((s = G->buffer_create(&dd, NULL, &c->dummy)).code) {
        ctx_destroy(c);
        return s;
    }
    *out = c;
    return nhal_status_ok();
}

static nhal_status t_create(nhal_tensor_gpu_context* c, uint32_t rank, const uint32_t shape[NHAL_TENSOR_MAX_RANK],
                            const float* init, nhal_gpu_tensor** out) {
    if (!out) return bad("out ist NULL");
    *out = NULL;
    if (!c) return bad("Kontext fehlt");
    const uint64_t n = count_of(rank, shape);
    if (!n) return bad("Form ungültig (Rang 1–4, keine Achse 0, höchstens 2^30 Elemente)");
    nhal_gpu_tensor* t = (nhal_gpu_tensor*)g_alloc->alloc(g_alloc->user, sizeof *t, _Alignof(nhal_gpu_tensor));
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Tensor");
    memset(t, 0, sizeof *t);
    const nhal_gfx_buffer_desc bd = { n * 4u, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC | NHAL_GFX_BUFFER_COPY_DST };
    const nhal_status s = c->G->buffer_create(&bd, init, &t->buf);
    if (s.code) {
        g_alloc->free(g_alloc->user, t, sizeof *t);
        return s;
    }
    t->ctx = c;
    t->rank = rank;
    memcpy(t->shape, shape, rank * sizeof shape[0]);
    t->count = n;
    *out = t;
    return nhal_status_ok();
}

static void t_destroy(nhal_gpu_tensor* t) {
    if (!t) return;
    t->ctx->G->buffer_destroy(t->buf);
    g_alloc->free(g_alloc->user, t, sizeof *t);
}

static uint64_t t_count(const nhal_gpu_tensor* t) { return t ? t->count : 0; }

static nhal_status t_upload(nhal_gpu_tensor* t, const float* data) {
    if (!t || !data) return bad("Tensor oder Daten fehlen");
    return t->ctx->G->buffer_write(t->buf, 0, data, t->count * 4u);
}

static nhal_status t_download(nhal_gpu_tensor* t, float* dst, nhal_gfx_read_fn done, void* user) {
    if (!t || !dst) return bad("Tensor oder Ziel fehlen");
    return t->ctx->G->buffer_read(t->buf, 0, t->count * 4u, dst, done, user);
}

/* ── Rechnen ───────────────────────────────────────────────────────────── */

static bool same_shape(const nhal_gpu_tensor* a, const nhal_gpu_tensor* b) {
    if (a->rank != b->rank) return false;
    for (uint32_t i = 0; i < a->rank; ++i)
        if (a->shape[i] != b->shape[i]) return false;
    return true;
}

/* Ein Compute-Pass mit total Threads. */
static nhal_status run(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, int op, const nhal_gpu_tensor* a,
                       const nhal_gpu_tensor* b, nhal_gpu_tensor* out, params p) {
    if (!cmd) return bad("Befehlsliste fehlt");
    const nhal_gfx_device_v2* G = c->G;
    const uint32_t groups = (p.total + WG - 1u) / WG;
    const uint32_t gx = groups < 65535u ? groups : 65535u;
    const uint32_t gy = (groups + gx - 1u) / gx;
    p.stride = gx * WG;
    nhal_gfx_pass* pass = G->compute_pass_begin(cmd, NULL);
    if (!pass) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Compute-Pass ließ sich nicht öffnen (Fehler steht in der Liste)");
    G->pass_set_pipeline(pass, c->pipelines[op]);
    G->pass_set_buffer(pass, 0, a->buf, 0, 0);
    G->pass_set_buffer(pass, 1, b ? b->buf : c->dummy, 0, 0);
    G->pass_set_buffer(pass, 2, out->buf, 0, 0);
    G->pass_set_constants(pass, &p, sizeof p);
    G->pass_dispatch(pass, gx, gy, 1);
    G->pass_end(pass);
    return nhal_status_ok();
}

static nhal_status check_pair(nhal_tensor_gpu_context* c, const nhal_gpu_tensor* a, const nhal_gpu_tensor* out) {
    if (!c || !a || !out) return bad("Kontext, Quelle oder Ziel fehlt");
    if (a->ctx != c || out->ctx != c) return bad("Tensor gehört zu einem anderen Kontext");
    if (a == out) return bad("Ziel und Quelle müssen verschiedene Tensoren sein");
    return nhal_status_ok();
}

static nhal_status op_matmul(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                             const nhal_gpu_tensor* b, nhal_gpu_tensor* out, uint32_t flags) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    if (!b || b->ctx != c || b == out) return bad("b fehlt oder ist das Ziel");
    if (flags & ~3u) return bad("Ungültige Flags");
    if (a->rank != 2 || b->rank != 2 || out->rank != 2) return bad("matmul braucht Rang 2");
    const uint32_t m = (flags & NHAL_TENSOR_TRANSPOSE_A) ? a->shape[1] : a->shape[0];
    const uint32_t k = (flags & NHAL_TENSOR_TRANSPOSE_A) ? a->shape[0] : a->shape[1];
    const uint32_t kb = (flags & NHAL_TENSOR_TRANSPOSE_B) ? b->shape[1] : b->shape[0];
    const uint32_t n = (flags & NHAL_TENSOR_TRANSPOSE_B) ? b->shape[0] : b->shape[1];
    if (k != kb || out->shape[0] != m || out->shape[1] != n) return bad("Formen passen nicht zu out[M,N] = a[M,K] · b[K,N]");
    const uint32_t tiles_n = (n + 7u) / 8u, tiles = ((m + 7u) / 8u) * tiles_n;
    if ((uint64_t)tiles * WG > 0xFFFFFFFFull) return bad("matmul zu groß");
    const params p = { tiles * WG, m, n, k, flags, tiles_n, 0, 0.0f }; /* ein Thread je Platz in einer Kachel */
    return run(c, cmd, OP_MATMUL, a, b, out, p);
}

static nhal_status elementwise(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, int op, const nhal_gpu_tensor* a,
                               const nhal_gpu_tensor* b, nhal_gpu_tensor* out) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    if (!b || b->ctx != c || b == out) return bad("b fehlt oder ist das Ziel");
    if (!same_shape(a, out)) return bad("out braucht die Form von a");
    bool ok = b->count == 1u || same_shape(a, b);
    if (!ok && b->rank <= a->rank) { /* Form der letzten Achsen von a */
        ok = true;
        for (uint32_t i = 0; i < b->rank; ++i) ok = ok && b->shape[i] == a->shape[a->rank - b->rank + i];
    }
    if (!ok) return bad("b passt nicht (gleiche Form, letzte Achsen von a oder ein Element)");
    const params p = { (uint32_t)a->count, 0, 0, 0, 0, (uint32_t)b->count, 0, 0.0f };
    return run(c, cmd, op, a, b, out, p);
}

static nhal_status op_sub(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                          const nhal_gpu_tensor* b, nhal_gpu_tensor* out) {
    return elementwise(c, cmd, OP_SUB, a, b, out);
}

static nhal_status op_div(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                          const nhal_gpu_tensor* b, nhal_gpu_tensor* out) {
    return elementwise(c, cmd, OP_DIV, a, b, out);
}

static nhal_status op_add(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                          const nhal_gpu_tensor* b, nhal_gpu_tensor* out) {
    return elementwise(c, cmd, OP_ADD, a, b, out);
}

static nhal_status op_mul(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                          const nhal_gpu_tensor* b, nhal_gpu_tensor* out) {
    return elementwise(c, cmd, OP_MUL, a, b, out);
}

static nhal_status unary(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, int op, const nhal_gpu_tensor* a,
                         nhal_gpu_tensor* out, float f) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    if (!same_shape(a, out)) return bad("out braucht die Form von a");
    const params p = { (uint32_t)a->count, 0, 0, 0, 0, 0, 0, f };
    return run(c, cmd, op, a, NULL, out, p);
}

static nhal_status op_scale(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a, float f,
                            nhal_gpu_tensor* out) {
    return unary(c, cmd, OP_SCALE, a, out, f);
}

static nhal_status op_relu(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                           nhal_gpu_tensor* out) {
    return unary(c, cmd, OP_RELU, a, out, 0.0f);
}

static nhal_status op_sigmoid(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                              nhal_gpu_tensor* out) {
    return unary(c, cmd, OP_SIGMOID, a, out, 0.0f);
}

static nhal_status op_tanh(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                           nhal_gpu_tensor* out) {
    return unary(c, cmd, OP_TANH, a, out, 0.0f);
}

static nhal_status op_gelu(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                           nhal_gpu_tensor* out) {
    return unary(c, cmd, OP_GELU, a, out, 0.0f);
}

static nhal_status op_transpose(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                                nhal_gpu_tensor* out) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    if (a->rank != 2 || out->rank != 2 || out->shape[0] != a->shape[1] || out->shape[1] != a->shape[0])
        return bad("transpose braucht Rang 2 und out[N, M] zu a[M, N]");
    const params p = { (uint32_t)a->count, a->shape[0], a->shape[1], 0, 0, 0, 0, 0.0f };
    return run(c, cmd, OP_TRANSPOSE, a, NULL, out, p);
}

static nhal_status op_layer_norm(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a, float eps,
                                 nhal_gpu_tensor* out) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    if (!same_shape(a, out)) return bad("out braucht die Form von a");
    if (!(eps >= 0.0f)) return bad("eps muss ≥ 0 sein");
    const uint32_t len = a->shape[a->rank - 1u];
    const params p = { (uint32_t)(a->count / len), 0, 0, len, 0, 0, 0, eps };
    return run(c, cmd, OP_LNORM, a, NULL, out, p);
}

static nhal_status op_softmax(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                              nhal_gpu_tensor* out) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    if (!same_shape(a, out)) return bad("out braucht die Form von a");
    const uint32_t len = a->shape[a->rank - 1u];
    const params p = { (uint32_t)(a->count / len), 0, 0, len, 0, 0, 0, 0.0f };
    return run(c, cmd, OP_SOFTMAX, a, NULL, out, p);
}

static nhal_status reduce_last(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, int op, const nhal_gpu_tensor* a,
                               nhal_gpu_tensor* out) {
    nhal_status s = check_pair(c, a, out);
    if (s.code) return s;
    const uint32_t len = a->shape[a->rank - 1u];
    bool ok;
    if (a->rank == 1) {
        ok = out->count == 1u;
    } else {
        ok = out->rank == a->rank - 1u;
        for (uint32_t i = 0; ok && i < out->rank; ++i) ok = out->shape[i] == a->shape[i];
    }
    if (!ok) return bad("out braucht die Form von a ohne die letzte Achse");
    const params p = { (uint32_t)(a->count / len), 0, 0, len, 0, 0, 0, 0.0f };
    return run(c, cmd, op, a, NULL, out, p);
}

static nhal_status op_sum_last(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                               nhal_gpu_tensor* out) {
    return reduce_last(c, cmd, OP_SUM, a, out);
}

static nhal_status op_max_last(nhal_tensor_gpu_context* c, nhal_gfx_commands* cmd, const nhal_gpu_tensor* a,
                               nhal_gpu_tensor* out) {
    return reduce_last(c, cmd, OP_MAX, a, out);
}

/* ── Feature ───────────────────────────────────────────────────────────── */

static nhal_status feature_init(const nhal_allocator* allocator) {
    g_alloc = allocator;
    return nhal_status_ok();
}

static void feature_shutdown(void) { g_alloc = NULL; }

static const nhal_compute_tensor_gpu_v1 table = {
    sizeof(nhal_compute_tensor_gpu_v1),
    ctx_create, ctx_destroy, t_create, t_destroy, t_count, t_upload, t_download,
    op_matmul, op_add, op_mul, op_scale, op_relu, op_softmax, op_sum_last,
    op_sub, op_div, op_sigmoid, op_tanh, op_gelu, op_layer_norm, op_max_last, op_transpose,
};

const nhal_feature_impl nhal_impl_compute_tensor_gpu = { 1u, feature_init, feature_shutdown, &table };
