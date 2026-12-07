/*
 * compute.tensor_basic – plattformunabhängig (reines C11, ohne libm, ohne Heap).
 */
#include "nhal/features/compute/tensor_basic.h"
#include "nhal/nhal_backend.h"

#define BAD(msg) nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, msg)

static uint64_t count(const nhal_tensor* t) {
    if (!t || !t->data || t->rank < 1u || t->rank > NHAL_TENSOR_MAX_RANK) return 0;
    uint64_t n = 1;
    for (uint32_t i = 0; i < t->rank; ++i) {
        if (!t->shape[i]) return 0;
        n *= t->shape[i];
        if (n > (1ull << 40)) return 0; /* gegen Überlauf und Unsinn */
    }
    return n;
}

static bool same_shape(const nhal_tensor* a, const nhal_tensor* b) {
    if (a->rank != b->rank) return false;
    for (uint32_t i = 0; i < a->rank; ++i) {
        if (a->shape[i] != b->shape[i]) return false;
    }
    return true;
}

/* b passt zu a, wenn gleich, gleich den letzten Achsen von a, oder ein Element. Liefert die Länge von b. */
static uint64_t broadcast_len(const nhal_tensor* a, const nhal_tensor* b) {
    const uint64_t nb = count(b);
    if (!nb) return 0;
    if (nb == 1) return 1;
    if (b->rank > a->rank) return 0;
    const uint32_t off = a->rank - b->rank;
    for (uint32_t i = 0; i < b->rank; ++i) {
        if (b->shape[i] != a->shape[off + i]) return 0;
    }
    return nb;
}

static uint64_t t_count(const nhal_tensor* t) { return count(t); }

typedef enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV } bin_op;

static nhal_status binary(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out, bin_op op) {
    const uint64_t na = count(a);
    if (!na || !count(out) || !b) return BAD("Tensor fehlt oder hat eine ungültige Form");
    if (!same_shape(a, out)) return BAD("out muss dieselbe Form wie a haben");
    const uint64_t nb = broadcast_len(a, b);
    if (!nb) return BAD("b passt nicht zu a (gleich, letzte Achsen oder ein Element)");
    const float* x = a->data;
    const float* y = b->data;
    float* z = out->data;
    for (uint64_t i = 0; i < na; ++i) {
        const float v = y[nb == 1 ? 0 : i % nb];
        switch (op) {
        case OP_ADD: z[i] = x[i] + v; break;
        case OP_SUB: z[i] = x[i] - v; break;
        case OP_MUL: z[i] = x[i] * v; break;
        default: z[i] = x[i] / v; break;
        }
    }
    return nhal_status_ok();
}

static nhal_status t_add(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out) { return binary(a, b, out, OP_ADD); }
static nhal_status t_sub(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out) { return binary(a, b, out, OP_SUB); }
static nhal_status t_mul(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out) { return binary(a, b, out, OP_MUL); }
static nhal_status t_div(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out) { return binary(a, b, out, OP_DIV); }

static nhal_status t_scale(const nhal_tensor* a, float f, nhal_tensor* out) {
    const uint64_t n = count(a);
    if (!n || !count(out) || !same_shape(a, out)) return BAD("a und out brauchen dieselbe gültige Form");
    for (uint64_t i = 0; i < n; ++i) out->data[i] = a->data[i] * f;
    return nhal_status_ok();
}

static nhal_status t_relu(const nhal_tensor* a, nhal_tensor* out) {
    const uint64_t n = count(a);
    if (!n || !count(out) || !same_shape(a, out)) return BAD("a und out brauchen dieselbe gültige Form");
    for (uint64_t i = 0; i < n; ++i) out->data[i] = a->data[i] > 0.0f ? a->data[i] : 0.0f;
    return nhal_status_ok();
}

/* exp ohne libm: e^x = 2^k · e^r mit |r| ≤ ln2/2, Polynom 7. Grades für e^r. */
static float exp_f(float x) {
    if (x != x) return x;            /* NaN */
    if (x > 88.72f) {
        union { uint32_t u; float f; } inf;
        inf.u = 0x7f800000u; /* +∞ ohne Division durch 0 (MSVC lehnt die ab) */
        return inf.f;
    }
    if (x < -103.97f) return 0.0f;
    const float ln2 = 0.69314718056f;
    const float kf = x / ln2 + (x >= 0.0f ? 0.5f : -0.5f);
    const int k = (int)kf;
    const float r = x - (float)k * 0.693145751953125f - (float)k * 1.428606765330187e-06f;
    float p = 1.0f / 5040.0f;
    p = p * r + 1.0f / 720.0f;
    p = p * r + 1.0f / 120.0f;
    p = p * r + 1.0f / 24.0f;
    p = p * r + 1.0f / 6.0f;
    p = p * r + 0.5f;
    p = p * r + 1.0f;
    p = p * r + 1.0f;
    /* 2^k über den Exponenten; bei sehr kleinem k in zwei Schritten (denormal) */
    int e = k;
    float scale = 1.0f;
    while (e > 127) { scale *= 1.7014118e38f; e -= 127; }
    while (e < -126) { scale *= 1.1754944e-38f; e += 126; }
    union { uint32_t u; float f; } b;
    b.u = (uint32_t)(e + 127) << 23;
    return p * b.f * scale;
}

/* e^x − 1 ohne Auslöschung nahe 0: Taylor bis x⁸ für |x| < ln2/2, sonst über exp_f. */
static float expm1_f(float x) {
    if (x > -0.34657359f && x < 0.34657359f) {
        float p = 1.0f / 40320.0f;
        p = p * x + 1.0f / 5040.0f;
        p = p * x + 1.0f / 720.0f;
        p = p * x + 1.0f / 120.0f;
        p = p * x + 1.0f / 24.0f;
        p = p * x + 1.0f / 6.0f;
        p = p * x + 0.5f;
        p = p * x + 1.0f;
        return p * x;
    }
    return exp_f(x) - 1.0f;
}

/* Mit |x| gerechnet, Vorzeichen danach: exakt ungerade. */
static float tanh_f(float x) {
    const float ax = x < 0.0f ? -x : x;
    float t = 1.0f; /* ab 9 (auch ∞) ist tanh in float 1 */
    if (!(ax > 9.0f)) {
        const float e = expm1_f(2.0f * ax);
        t = e / (e + 2.0f);
    }
    if (x != x) return x;
    return x < 0.0f ? -t : t;
}

static float sigmoid_f(float x) { return 1.0f / (1.0f + exp_f(-x)); }

/* 0,5·x·(1 + tanh z) = x / (1 + e^(−2z)): ohne Auslöschung für negative x. */
static float gelu_f(float x) { return x / (1.0f + exp_f(-1.5957691216f * (x + 0.044715f * x * x * x))); }

/* Quadratwurzel ohne libm: Startwert über den Exponenten, dann Newton (vier Schritte reichen für float). */
static float sqrt_f(float x) {
    union { float f; uint32_t u; } v;
    if (x == 0.0f || x > 3.4e38f) return x; /* 0 und +∞ */
    if (!(x > 0.0f)) {                       /* negativ oder NaN */
        v.u = 0x7fc00000u;
        return v.f;
    }
    v.f = x;
    v.u = (v.u >> 1) + 0x1FC00000u;
    float y = v.f;
    for (int i = 0; i < 4; ++i) y = 0.5f * (y + x / y);
    return y;
}

typedef float (*unary_fn)(float);

static nhal_status map(const nhal_tensor* a, nhal_tensor* out, unary_fn f) {
    const uint64_t n = count(a);
    if (!n || !count(out) || !same_shape(a, out)) return BAD("a und out brauchen dieselbe gültige Form");
    for (uint64_t i = 0; i < n; ++i) out->data[i] = f(a->data[i]);
    return nhal_status_ok();
}

static nhal_status t_sigmoid(const nhal_tensor* a, nhal_tensor* out) { return map(a, out, sigmoid_f); }
static nhal_status t_tanh(const nhal_tensor* a, nhal_tensor* out) { return map(a, out, tanh_f); }
static nhal_status t_gelu(const nhal_tensor* a, nhal_tensor* out) { return map(a, out, gelu_f); }

static nhal_status t_layer_norm(const nhal_tensor* a, float eps, nhal_tensor* out) {
    const uint64_t n = count(a);
    if (!n || !count(out) || !same_shape(a, out)) return BAD("a und out brauchen dieselbe gültige Form");
    if (!(eps >= 0.0f)) return BAD("eps muss ≥ 0 sein");
    const uint64_t row = a->shape[a->rank - 1u];
    for (uint64_t base = 0; base < n; base += row) {
        const float* x = a->data + base;
        float* y = out->data + base;
        float s = 0.0f;
        for (uint64_t i = 0; i < row; ++i) s += x[i];
        const float mean = s / (float)row;
        float v = 0.0f;
        for (uint64_t i = 0; i < row; ++i) v += (x[i] - mean) * (x[i] - mean);
        const float inv = 1.0f / sqrt_f(v / (float)row + eps);
        for (uint64_t i = 0; i < row; ++i) y[i] = (x[i] - mean) * inv;
    }
    return nhal_status_ok();
}

static nhal_status t_transpose(const nhal_tensor* a, nhal_tensor* out) {
    if (!count(a) || !count(out) || a->rank != 2u || out->rank != 2u) return BAD("transpose braucht Rang 2");
    if (out->shape[0] != a->shape[1] || out->shape[1] != a->shape[0]) return BAD("out muss die Form [N, M] haben");
    if (out->data == a->data) return BAD("transpose nicht in place");
    const uint64_t M = a->shape[0], N = a->shape[1];
    for (uint64_t ib = 0; ib < M; ib += 32) /* in Blöcken, damit beide Seiten im Cache bleiben */
        for (uint64_t jb = 0; jb < N; jb += 32)
            for (uint64_t i = ib; i < M && i < ib + 32; ++i)
                for (uint64_t j = jb; j < N && j < jb + 32; ++j) out->data[j * M + i] = a->data[i * N + j];
    return nhal_status_ok();
}

static nhal_status t_softmax(const nhal_tensor* a, nhal_tensor* out) {
    const uint64_t n = count(a);
    if (!n || !count(out) || !same_shape(a, out)) return BAD("a und out brauchen dieselbe gültige Form");
    const uint64_t row = a->shape[a->rank - 1u];
    for (uint64_t base = 0; base < n; base += row) {
        const float* x = a->data + base;
        float* y = out->data + base;
        float m = x[0];
        for (uint64_t i = 1; i < row; ++i) m = x[i] > m ? x[i] : m;
        float s = 0.0f;
        for (uint64_t i = 0; i < row; ++i) {
            y[i] = exp_f(x[i] - m);
            s += y[i];
        }
        const float inv = 1.0f / s;
        for (uint64_t i = 0; i < row; ++i) y[i] *= inv;
    }
    return nhal_status_ok();
}

static nhal_status reduce_last(const nhal_tensor* a, nhal_tensor* out, bool maximum) {
    const uint64_t n = count(a);
    if (!n || !count(out)) return BAD("Tensor fehlt oder hat eine ungültige Form");
    const uint64_t row = a->shape[a->rank - 1u];
    const uint64_t rows = n / row;
    bool ok = count(out) == rows;
    if (a->rank > 1u) {
        ok = ok && out->rank == a->rank - 1u;
        for (uint32_t i = 0; ok && i + 1u < a->rank; ++i) ok = out->shape[i] == a->shape[i];
    }
    if (!ok) return BAD("out muss die Form von a ohne die letzte Achse haben");
    for (uint64_t r = 0; r < rows; ++r) {
        const float* x = a->data + r * row;
        float s = maximum ? x[0] : 0.0f;
        if (maximum) {
            for (uint64_t i = 1; i < row; ++i) s = x[i] > s ? x[i] : s;
        } else {
            for (uint64_t i = 0; i < row; ++i) s += x[i];
        }
        out->data[r] = s;
    }
    return nhal_status_ok();
}

static nhal_status t_sum_last(const nhal_tensor* a, nhal_tensor* out) { return reduce_last(a, out, false); }
static nhal_status t_max_last(const nhal_tensor* a, nhal_tensor* out) { return reduce_last(a, out, true); }

/* matmul in Blöcken: Spalten in Stücken von MM_NB, k in Stücken von MM_KB, je vier Zeilen auf einmal.
 * Die Stücke von op(a) und op(b) werden vorher dicht kopiert (Transponieren kostet so nichts mehr).
 * Jedes Ergebnis summiert k weiter streng aufsteigend – dieselbe Reihenfolge und damit dieselben
 * Bits wie die einfache Schleife. Stack: (MM_KB · MM_NB + MM_MR · MM_KB) · 4 Bytes ≈ 17 KiB. */
enum { MM_MR = 4, MM_KB = 64, MM_NB = 64 };

static void mm_tiled(const float* A, const float* B, float* C, uint64_t M, uint64_t N, uint64_t K, uint64_t lda,
                     uint64_t ldb, bool ta, bool tb) {
    float bp[MM_KB * MM_NB];
    float ap[MM_MR * MM_KB];
    for (uint64_t jb = 0; jb < N; jb += MM_NB) {
        const uint64_t nb = N - jb < MM_NB ? N - jb : MM_NB;
        for (uint64_t kb = 0; kb < K; kb += MM_KB) {
            const uint64_t kc = K - kb < MM_KB ? K - kb : MM_KB;
            for (uint64_t k = 0; k < kc; ++k) {
                float* dst = bp + k * MM_NB;
                if (tb) {
                    for (uint64_t j = 0; j < nb; ++j) dst[j] = B[(jb + j) * ldb + kb + k];
                } else {
                    const float* src = B + (kb + k) * ldb + jb;
                    for (uint64_t j = 0; j < nb; ++j) dst[j] = src[j];
                }
            }
            for (uint64_t i = 0; i < M; i += MM_MR) {
                const uint64_t mr = M - i < MM_MR ? M - i : MM_MR;
                for (uint64_t r = 0; r < mr; ++r) {
                    for (uint64_t k = 0; k < kc; ++k)
                        ap[r * MM_KB + k] = ta ? A[(kb + k) * lda + i + r] : A[(i + r) * lda + kb + k];
                    if (kb == 0) {
                        float* c = C + (i + r) * N + jb;
                        for (uint64_t j = 0; j < nb; ++j) c[j] = 0.0f;
                    }
                }
                if (mr == MM_MR) {
                    float* restrict c0 = C + i * N + jb;
                    float* restrict c1 = c0 + N;
                    float* restrict c2 = c1 + N;
                    float* restrict c3 = c2 + N;
                    for (uint64_t k = 0; k < kc; ++k) {
                        const float a0 = ap[k], a1 = ap[MM_KB + k], a2 = ap[2 * MM_KB + k], a3 = ap[3 * MM_KB + k];
                        const float* restrict brow = bp + k * MM_NB;
                        for (uint64_t j = 0; j < nb; ++j) {
                            const float bv = brow[j];
                            c0[j] += a0 * bv;
                            c1[j] += a1 * bv;
                            c2[j] += a2 * bv;
                            c3[j] += a3 * bv;
                        }
                    }
                } else {
                    for (uint64_t r = 0; r < mr; ++r) {
                        float* restrict c = C + (i + r) * N + jb;
                        for (uint64_t k = 0; k < kc; ++k) {
                            const float av = ap[r * MM_KB + k];
                            const float* restrict brow = bp + k * MM_NB;
                            for (uint64_t j = 0; j < nb; ++j) c[j] += av * brow[j];
                        }
                    }
                }
            }
        }
    }
}

static nhal_status t_matmul(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out, uint32_t flags) {
    if (!count(a) || !count(b) || !count(out) || a->rank != 2u || b->rank != 2u || out->rank != 2u)
        return BAD("matmul braucht drei gültige Tensoren mit Rang 2");
    if (flags & ~(uint32_t)(NHAL_TENSOR_TRANSPOSE_A | NHAL_TENSOR_TRANSPOSE_B)) return BAD("Unbekannte Flags");
    const bool ta = (flags & NHAL_TENSOR_TRANSPOSE_A) != 0, tb = (flags & NHAL_TENSOR_TRANSPOSE_B) != 0;
    const uint64_t M = ta ? a->shape[1] : a->shape[0], K = ta ? a->shape[0] : a->shape[1];
    const uint64_t KB = tb ? b->shape[1] : b->shape[0], N = tb ? b->shape[0] : b->shape[1];
    if (K != KB) return BAD("Innere Dimensionen passen nicht (K)");
    if (out->shape[0] != M || out->shape[1] != N) return BAD("out muss die Form [M, N] haben");
    if (out->data == a->data || out->data == b->data) return BAD("matmul nicht in place");
    mm_tiled(a->data, b->data, out->data, M, N, K, a->shape[1], b->shape[1], ta, tb);
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static const nhal_compute_tensor_basic_v1 table = {
    sizeof(nhal_compute_tensor_basic_v1), t_matmul, t_add, t_mul, t_scale, t_relu, t_softmax, t_sum_last, t_count,
    t_sub, t_div, t_sigmoid, t_tanh, t_gelu, t_layer_norm, t_max_last, t_transpose,
};

const nhal_feature_impl nhal_impl_compute_tensor_basic = { 1u, feature_init, NULL, &table };
