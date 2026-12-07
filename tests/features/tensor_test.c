/* compute.tensor_basic: matmul (auch transponiert, groß gegen die einfache Schleife), Broadcast, ReLU,
 * Softmax, Summen, Fehlerfälle; dazu sub, div, sigmoid, tanh, gelu, layer_norm, max_last, transpose. */
#include "nhal/features/compute/tensor_basic.h"
#include "check.h"

#include <string.h>

static const nhal_compute_tensor_basic_v1* T;

static bool approx(float a, float b, float eps) { return a - b < eps && b - a < eps; }

static nhal_tensor t2(float* d, uint32_t r, uint32_t c) { nhal_tensor t = { d, 2, { r, c, 0, 0 } }; return t; }
static nhal_tensor t1(float* d, uint32_t n) { nhal_tensor t = { d, 1, { n, 0, 0, 0 } }; return t; }

/* Relativer Fehler mit Untergrenze 1 im Nenner für kleine Werte; für Werte nahe 0 rel = true. */
static bool close_rel(float got, double want, double tol, bool rel) {
    double d = (double)got - want;
    if (d < 0) d = -d;
    double m = want < 0 ? -want : want;
    if (!rel && m < 1.0) m = 1.0;
    return d <= tol * m;
}

static void more_ops(void) {
    CHECK(T->struct_size >= sizeof(nhal_compute_tensor_basic_v1));
    /* sub, div mit Broadcast */
    float x[6] = { 1, 2, 3, 4, 5, 6 }, row[3] = { 1, 2, 4 }, y[6];
    nhal_tensor X = t2(x, 2, 3), R = t1(row, 3), Y = t2(y, 2, 3);
    CHECK_OK(T->sub(&X, &R, &Y));
    CHECK(y[0] == 0 && y[1] == 0 && y[2] == -1 && y[3] == 3 && y[5] == 2);
    CHECK_OK(T->div(&X, &R, &Y));
    CHECK(y[0] == 1 && y[2] == 0.75f && y[4] == 2.5f && y[5] == 1.5f);
    CHECK(T->div(&X, &Y, &R).code == NHAL_ERR_INVALID_ARGUMENT);

    /* sigmoid, tanh, gelu gegen Werte aus libm (doppelte Genauigkeit) */
    float v[8] = { 0.5f, 1.0f, -1e-4f, 3.0f, 2.0f, -30.0f, 1.0f, -3.0f }, w[8];
    nhal_tensor V = t1(v, 8), W = t1(w, 8);
    CHECK_OK(T->tanh_op(&V, &W));
    CHECK(close_rel(w[0], 0.46211715726000974, 3e-7, true) && close_rel(w[1], 0.7615941559557649, 3e-7, true));
    CHECK(close_rel(w[2], -9.999999966666667e-05, 3e-7, true)); /* nahe 0 ohne Auslöschung */
    CHECK(close_rel(w[3], 0.9950547536867305, 3e-7, true));
    CHECK_OK(T->sigmoid(&V, &W));
    CHECK(close_rel(w[4], 0.8807970779778823, 3e-7, true) && close_rel(w[5], 9.357622968839299e-14, 1e-6, true));
    CHECK(w[0] > 0.6224f && w[0] < 0.6225f);
    CHECK_OK(T->gelu(&V, &W));
    CHECK(close_rel(w[6], 0.8411919906082768, 3e-7, true) && close_rel(w[7], -0.0036373920817729943, 1e-5, true));
    float big[4] = { 1e30f, -1e30f, 40.0f, -40.0f }, bo[4];
    nhal_tensor BG = t1(big, 4), BO = t1(bo, 4);
    CHECK_OK(T->tanh_op(&BG, &BO));
    CHECK(bo[0] == 1.0f && bo[1] == -1.0f && bo[2] == 1.0f && bo[3] == -1.0f);
    CHECK_OK(T->sigmoid(&BG, &BO));
    CHECK(bo[0] == 1.0f && bo[1] == 0.0f);
    /* tanh(x) = 2·sigmoid(2x) − 1 über einen Bereich, und ungerade */
    float sw[201], st[201], ss[201];
    for (int i = 0; i < 201; ++i) sw[i] = (float)(i - 100) * 0.07f;
    nhal_tensor SW = t1(sw, 201), ST = t1(st, 201), SS = t1(ss, 201);
    CHECK_OK(T->tanh_op(&SW, &ST));
    for (int i = 0; i < 201; ++i) sw[i] *= 2.0f;
    CHECK_OK(T->sigmoid(&SW, &SS));
    int off = 0;
    for (int i = 0; i < 201; ++i) {
        off += !close_rel(st[i], 2.0 * ss[i] - 1.0, 2e-6, false);
        off += st[i] != -st[200 - i];
    }
    CHECK(off == 0);

    /* layer_norm, max_last, transpose */
    float ln[8] = { 1, 2, 3, 4, -2, -2, -2, -2 }, lo[8];
    nhal_tensor LN = t2(ln, 2, 4), LO = t2(lo, 2, 4);
    CHECK_OK(T->layer_norm(&LN, 0.0f, &LO));
    CHECK(close_rel(lo[0], -1.3416407864998738, 1e-6, true) && close_rel(lo[2], 0.4472135954999579, 1e-6, true));
    CHECK(lo[4] != lo[4]); /* konstante Zeile mit eps 0: 0/0 */
    CHECK_OK(T->layer_norm(&LN, 1e-5f, &LO));
    CHECK(lo[4] == 0.0f && lo[7] == 0.0f);
    CHECK(T->layer_norm(&LN, -1.0f, &LO).code == NHAL_ERR_INVALID_ARGUMENT);
    float mx[2];
    nhal_tensor MX = t1(mx, 2);
    CHECK_OK(T->max_last(&LN, &MX));
    CHECK(mx[0] == 4 && mx[1] == -2);
    float tr[6];
    nhal_tensor TR = t2(tr, 3, 2);
    CHECK_OK(T->transpose(&X, &TR));
    CHECK(tr[0] == 1 && tr[1] == 4 && tr[2] == 2 && tr[3] == 5 && tr[4] == 3 && tr[5] == 6);
    CHECK(T->transpose(&X, &X).code == NHAL_ERR_INVALID_ARGUMENT);

    /* großes matmul in Blöcken gegen die einfache Schleife (Ränder: keine Vielfachen der Blöcke) */
    enum { BM = 70, BK = 131, BN = 67 };
    static float ga[BM * BK], gb[BK * BN], gc[BM * BN], gt[BN * BK];
    for (int i = 0; i < BM * BK; ++i) ga[i] = (float)((i * 37) % 23) / 7.0f - 1.5f;
    for (int i = 0; i < BK * BN; ++i) gb[i] = (float)((i * 11) % 17) / 5.0f - 1.6f;
    nhal_tensor GA = t2(ga, BM, BK), GB = t2(gb, BK, BN), GC = t2(gc, BM, BN), GT = t2(gt, BN, BK);
    CHECK_OK(T->transpose(&GB, &GT));
    for (int pass = 0; pass < 2; ++pass) {
        CHECK_OK(T->matmul(&GA, pass ? &GT : &GB, &GC, pass ? NHAL_TENSOR_TRANSPOSE_B : 0u));
        int wrong = 0;
        for (int i = 0; i < BM; ++i)
            for (int j = 0; j < BN; ++j) {
                double s = 0.0;
                for (int k = 0; k < BK; ++k) s += (double)ga[i * BK + k] * gb[k * BN + j];
                wrong += !close_rel(gc[i * BN + j], s, 1e-5, false);
            }
        CHECK(wrong == 0);
    }
}

int main(void) {
    const nhal_request req = { NHAL_FEATURE_COMPUTE_TENSOR_BASIC, 1u, NHAL_REQUIRED };
    const nhal_manifest m = { &req, 1 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    CHECK_OK(nhal_init(&info, &ctx));
    T = nhal_get_compute_tensor_basic_v1(ctx);
    if (!T) return check_report("tensor_test");

    /* matmul: [2,3]·[3,2] */
    float a[6] = { 1, 2, 3, 4, 5, 6 }, b[6] = { 7, 8, 9, 10, 11, 12 }, c[4];
    nhal_tensor A = t2(a, 2, 3), B = t2(b, 3, 2), C = t2(c, 2, 2);
    CHECK_OK(T->matmul(&A, &B, &C, 0));
    CHECK(c[0] == 58 && c[1] == 64 && c[2] == 139 && c[3] == 154);
    /* transponiert: aᵀ [3,2] als A, mit b als [3,2] → aᵀ·… nein: Aᵀ·Bᵀ = (B·A)ᵀ */
    float ct[9];
    nhal_tensor CT = t2(ct, 3, 3);
    CHECK_OK(T->matmul(&A, &B, &CT, NHAL_TENSOR_TRANSPOSE_A | NHAL_TENSOR_TRANSPOSE_B)); /* [3,2]·[2,3] */
    CHECK(ct[0] == 1 * 7 + 4 * 8 && ct[1] == 1 * 9 + 4 * 10 && ct[8] == 3 * 11 + 6 * 12);
    float bt[6] = { 7, 9, 11, 8, 10, 12 }; /* b transponiert gespeichert [2,3] */
    nhal_tensor BT = t2(bt, 2, 3);
    CHECK_OK(T->matmul(&A, &BT, &C, NHAL_TENSOR_TRANSPOSE_B));
    CHECK(c[0] == 58 && c[3] == 154);
    CHECK(T->matmul(&A, &A, &C, 0).code == NHAL_ERR_INVALID_ARGUMENT);   /* K passt nicht */
    CHECK(T->matmul(&A, &B, &A, 0).code == NHAL_ERR_INVALID_ARGUMENT);   /* falsche out-Form */
    nhal_tensor CA = t2(a, 2, 2);
    CHECK(T->matmul(&A, &B, &CA, 0).code == NHAL_ERR_INVALID_ARGUMENT);  /* in place */

    /* add mit Bias pro Spalte, mul mit Skalar, in place */
    float bias[3] = { 10, 20, 30 }, two = 2, x[6];
    memcpy(x, a, sizeof x);
    nhal_tensor X = t2(x, 2, 3), BIAS = t1(bias, 3), TWO = t1(&two, 1);
    CHECK_OK(T->add(&X, &BIAS, &X));
    CHECK(x[0] == 11 && x[2] == 33 && x[3] == 14 && x[5] == 36);
    CHECK_OK(T->mul(&X, &TWO, &X));
    CHECK(x[0] == 22 && x[5] == 72);
    float wrong[2] = { 0, 0 };
    nhal_tensor WRONG = t1(wrong, 2);
    CHECK(T->add(&X, &WRONG, &X).code == NHAL_ERR_INVALID_ARGUMENT);
    CHECK(x[0] == 22); /* bei Fehler unverändert */
    CHECK_OK(T->scale(&X, 0.5f, &X));
    CHECK(x[0] == 11);

    /* relu */
    float r[4] = { -1, 0, 2.5f, -0.0f };
    nhal_tensor R = t1(r, 4);
    CHECK_OK(T->relu(&R, &R));
    CHECK(r[0] == 0 && r[1] == 0 && r[2] == 2.5f);

    /* softmax: Zeilen summieren zu 1, stabil bei großen Werten, Gleichverteilung */
    float s[6] = { 1, 2, 3, 1000, 1000, 1000 }, so[6], sums[2];
    nhal_tensor S = t2(s, 2, 3), SO = t2(so, 2, 3), SUMS = t1(sums, 2);
    CHECK_OK(T->softmax(&S, &SO));
    CHECK_OK(T->sum_last(&SO, &SUMS));
    CHECK(approx(sums[0], 1, 1e-6f) && approx(sums[1], 1, 1e-6f));
    CHECK(approx(so[0], 0.09003057f, 1e-6f) && approx(so[2], 0.66524096f, 1e-6f));
    CHECK(approx(so[3], 1.0f / 3.0f, 1e-6f));
    CHECK(T->sum_last(&SO, &S).code == NHAL_ERR_INVALID_ARGUMENT);

    /* Rang 4 und element_count */
    float big[2 * 3 * 4 * 5];
    nhal_tensor BIG = { big, 4, { 2, 3, 4, 5 } };
    CHECK(T->element_count(&BIG) == 120);
    nhal_tensor BAD = { big, 5, { 1, 1, 1, 1 } };
    CHECK(T->element_count(&BAD) == 0 && T->relu(&BAD, &BAD).code == NHAL_ERR_INVALID_ARGUMENT);
    for (int i = 0; i < 120; ++i) big[i] = (float)(i % 7) - 3.0f;
    CHECK_OK(T->softmax(&BIG, &BIG)); /* in place */
    float rows[24];
    nhal_tensor ROWS = { rows, 3, { 2, 3, 4, 0 } };
    CHECK_OK(T->sum_last(&BIG, &ROWS));
    bool all = true;
    for (int i = 0; i < 24; ++i) all = all && approx(rows[i], 1, 1e-5f);
    CHECK(all);

    more_ops();
    printf("tensor_test: matmul (auch in Blöcken), Broadcast, ReLU, Softmax, Summen, sub/div, sigmoid/tanh/gelu, "
           "layer_norm, max_last, transpose geprüft\n");
    nhal_shutdown(ctx);
    return check_report("tensor_test");
}
