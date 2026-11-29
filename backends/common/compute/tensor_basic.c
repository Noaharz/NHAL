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

static nhal_status binary(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out, bool multiply) {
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
        z[i] = multiply ? x[i] * v : x[i] + v;
    }
    return nhal_status_ok();
}

static nhal_status t_add(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out) { return binary(a, b, out, false); }
static nhal_status t_mul(const nhal_tensor* a, const nhal_tensor* b, nhal_tensor* out) { return binary(a, b, out, true); }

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

static nhal_status t_sum_last(const nhal_tensor* a, nhal_tensor* out) {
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
        float s = 0.0f;
        for (uint64_t i = 0; i < row; ++i) s += a->data[r * row + i];
        out->data[r] = s;
    }
    return nhal_status_ok();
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
    const float* A = a->data;
    const float* B = b->data;
    float* C = out->data;
    const uint64_t lda = a->shape[1], ldb = b->shape[1];
    for (uint64_t i = 0; i < M; ++i) {
        for (uint64_t j = 0; j < N; ++j) C[i * N + j] = 0.0f;
        for (uint64_t k = 0; k < K; ++k) { /* i-k-j: B zeilenweise, gut für den Cache */
            const float av = ta ? A[k * lda + i] : A[i * lda + k];
            if (tb) {
                for (uint64_t j = 0; j < N; ++j) C[i * N + j] += av * B[j * ldb + k];
            } else {
                const float* brow = B + k * ldb;
                for (uint64_t j = 0; j < N; ++j) C[i * N + j] += av * brow[j];
            }
        }
    }
    return nhal_status_ok();
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_status_ok();
}

static const nhal_compute_tensor_basic_v1 table = {
    sizeof(nhal_compute_tensor_basic_v1), t_matmul, t_add, t_mul, t_scale, t_relu, t_softmax, t_sum_last, t_count,
};

const nhal_feature_impl nhal_impl_compute_tensor_basic = { 1u, feature_init, NULL, &table };
