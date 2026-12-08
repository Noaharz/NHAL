/*
 * Mehrere Versionen eines Features gleichzeitig: Der Kern wird hier mit
 * einer eigenen Registry gebaut (zwei erfundene Features), damit sich
 * prüfen lässt, dass ein Backend neben v3 auch v2 anbieten kann, v1 aber
 * nicht mehr, und dass Backends ohne ältere Tabellen wie bisher gehen.
 */
#include "nhal/nhal_backend.h"

#include <stdio.h>

static int g_failures = 0;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            fprintf(stderr, "%s:%d: CHECK(%s) fehlgeschlagen\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

#define FEATURE_A ((nhal_feature_id)0x1001u)
#define FEATURE_B ((nhal_feature_id)0x1002u)

typedef struct { int v; } table_t;
static const table_t a_v3 = { 3 }, a_v2 = { 2 }, b_v1 = { 1 };
static const void* const a_older[2] = { &a_v2, NULL }; /* v2 ja, v1 nicht mehr */
static int g_inits;

static nhal_status a_init(const nhal_allocator* allocator) {
    (void)allocator;
    ++g_inits;
    return nhal_status_ok();
}

static const nhal_feature_impl impl_a = { 3u, a_init, NULL, &a_v3 };
static const nhal_feature_impl impl_b = { 1u, NULL, NULL, &b_v1 };

/* so erzeugt nhalgen die Registry mit older = 2 für test.a */
const nhal_registry_entry nhal_registry[] = {
    { FEATURE_A, "test.a", 3u, NHAL_SUPPORT_NATIVE, &impl_a, NULL, 0u, a_older, 2u },
    { FEATURE_B, "test.b", 1u, NHAL_SUPPORT_NATIVE, &impl_b, NULL, 0u, NULL, 0u },
};
const size_t nhal_registry_count = 2u;
const nhal_catalog_entry nhal_catalog[] = { { FEATURE_A, "test.a", 3u }, { FEATURE_B, "test.b", 1u } };
const size_t nhal_catalog_count = 2u;
static const nhal_request build_requests[2] = { { FEATURE_A, 3u, NHAL_OPTIONAL }, { FEATURE_B, 1u, NHAL_OPTIONAL } };
const nhal_manifest nhal_build_manifest_data = { build_requests, 2u };

static nhal_status init_with(const nhal_request* r, size_t n, nhal_context** ctx) {
    const nhal_manifest m = { r, n };
    const nhal_init_info info = { sizeof info, &m, NULL };
    return nhal_init(&info, ctx);
}

int main(void) {
    nhal_context* ctx = NULL;

    /* App fordert v2 an: geht, und v3 gibt es im selben Kontext auch */
    const nhal_request old[2] = { { FEATURE_A, 2u, NHAL_REQUIRED }, { FEATURE_B, 1u, NHAL_REQUIRED } };
    CHECK(init_with(old, 2, &ctx).code == NHAL_OK && ctx);
    if (ctx) {
        const table_t* t2 = (const table_t*)nhal_get(ctx, FEATURE_A, 2u);
        const table_t* t3 = (const table_t*)nhal_get(ctx, FEATURE_A, 3u);
        CHECK(t2 && t2->v == 2 && t3 && t3->v == 3);
        CHECK(nhal_get(ctx, FEATURE_A, 1u) == NULL); /* nicht mehr angeboten */
        CHECK(nhal_get(ctx, FEATURE_A, 4u) == NULL); /* neuer als das Backend */
        CHECK(nhal_get(ctx, FEATURE_A, 0u) == NULL);
        const table_t* b = (const table_t*)nhal_get(ctx, FEATURE_B, 1u);
        CHECK(b && b->v == 1 && nhal_get(ctx, FEATURE_B, 2u) == NULL && nhal_get(ctx, FEATURE_B, 0u) == NULL);
        CHECK(g_inits == 1); /* eine Implementierung, ein init */
        nhal_feature_info info;
        CHECK(nhal_query(ctx, FEATURE_A, &info) && info.version == 3u);
        nhal_shutdown(ctx);
        ctx = NULL;
    }

    /* v1 als Pflicht: nicht im Build */
    const nhal_request gone[1] = { { FEATURE_A, 1u, NHAL_REQUIRED } };
    nhal_status s = init_with(gone, 1, &ctx);
    CHECK(s.code == NHAL_ERR_UNSUPPORTED && s.feature == FEATURE_A && !ctx);

    /* v1 optional: App läuft ohne, Grund per nhal_query */
    const nhal_request opt[1] = { { FEATURE_A, 1u, NHAL_OPTIONAL } };
    CHECK(init_with(opt, 1, &ctx).code == NHAL_OK && ctx);
    if (ctx) {
        nhal_feature_info info;
        CHECK(!nhal_query(ctx, FEATURE_A, &info) && info.status.code == NHAL_ERR_UNSUPPORTED);
        CHECK(nhal_get(ctx, FEATURE_A, 2u) == NULL); /* nicht angefordert, nicht aktiv */
        nhal_shutdown(ctx);
    }

    if (g_failures) {
        fprintf(stderr, "versions_test: %d Fehler\n", g_failures);
        return 1;
    }
    printf("versions_test: v3 und v2 gleichzeitig, v1 abgelehnt, Backend ohne ältere Tabellen unverändert\n");
    printf("versions_test: alles in Ordnung\n");
    return 0;
}
