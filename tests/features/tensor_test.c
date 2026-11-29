/* compute.tensor_basic: matmul (auch transponiert), Broadcast, ReLU, Softmax, Summen, Fehlerfälle. */
#include "nhal/features/compute/tensor_basic.h"
#include "check.h"

#include <string.h>

static const nhal_compute_tensor_basic_v1* T;

static bool approx(float a, float b, float eps) { return a - b < eps && b - a < eps; }

static nhal_tensor t2(float* d, uint32_t r, uint32_t c) { nhal_tensor t = { d, 2, { r, c, 0, 0 } }; return t; }
static nhal_tensor t1(float* d, uint32_t n) { nhal_tensor t = { d, 1, { n, 0, 0, 0 } }; return t; }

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

    printf("tensor_test: matmul, Broadcast, ReLU, Softmax, Summen geprüft\n");
    nhal_shutdown(ctx);
    return check_report("tensor_test");
}
