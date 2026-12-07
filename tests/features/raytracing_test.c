/*
 * gfx.raytracing: eine BLAS (ein Dreieck), eine TLAS mit zwei Instanzen
 * (links und rechts verschoben). Ein Compute-Shader schießt pro Pixel einen
 * Strahl entlang −z und schreibt (Instanz-Index + 1) | (eigene ID + 1) << 8
 * (0 = kein Treffer). Geprüft: Treffer links/rechts, Leerraum, Symmetrie, die
 * Regeln vor der GPU; dazu eigene Instanz-IDs, Refit der TLAS (Instanzen
 * vertauscht) und der BLAS (Vertices verschoben); eine BLAS aus einer Box, in
 * der der Shader eine Kugel (Radius 0,3) schneidet. Läuft nur, wo das Feature gebaut wird (macOS, Linux, Windows).
 */
#if defined(__linux__)
#define _DEFAULT_SOURCE /* usleep unter -std=c11 */
#endif

#include "nhal/features/gfx/raytracing.h"
#include "check.h"

#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static const char* k_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "using namespace raytracing;\n"
    "kernel void trace(instance_acceleration_structure as [[buffer(0)]], device uint* out [[buffer(1)]],\n"
    "                  uint2 id [[thread_position_in_grid]]) {\n"
    "    if (id.x >= 32 || id.y >= 32) return;\n"
    "    float2 p = (float2(id) + 0.5) / 16.0 - 1.0;\n"
    "    ray r(float3(p.x, -p.y, 1.0), float3(0.0, 0.0, -1.0), 0.0, 10.0);\n"
    "    intersector<triangle_data, instancing> isect;\n"
    "    intersection_result<triangle_data, instancing> res = isect.intersect(r, as);\n"
    "    out[id.y * 32 + id.x] = res.type == intersection_type::triangle ?\n"
    "        (res.instance_id + 1) | ((res.user_instance_id + 1) << 8) : 0;\n"
    "}\n"
    "kernel void trace_aabb(instance_acceleration_structure as [[buffer(0)]], device uint* out [[buffer(1)]],\n"
    "                       uint2 id [[thread_position_in_grid]]) {\n"
    "    if (id.x >= 32 || id.y >= 32) return;\n"
    "    float2 p = (float2(id) + 0.5) / 16.0 - 1.0;\n"
    "    ray r(float3(p.x, -p.y, 1.0), float3(0.0, 0.0, -1.0), 0.0, 10.0);\n"
    "    intersection_query<instancing> q(r, as);\n"
    "    while (q.next()) {\n"
    "        if (q.get_candidate_intersection_type() != intersection_type::bounding_box) continue;\n"
    "        float3 o = q.get_candidate_ray_origin(), d = q.get_candidate_ray_direction();\n"
    "        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n"
    "        if (disc < 0.0) continue;\n"
    "        float t = (-b - sqrt(disc)) / a;\n"
    "        if (t >= 0.0) q.commit_bounding_box_intersection(t);\n"
    "    }\n"
    "    out[id.y * 32 + id.x] = q.get_committed_intersection_type() == intersection_type::bounding_box ?\n"
    "        (q.get_committed_instance_id() + 1) | ((q.get_committed_user_instance_id() + 1) << 8) : 0;\n"
    "}\n";

/* D3D12: Ray Query im Compute-Shader (DXC, cs_6_5); TLAS als Root-SRV auf t0. */
static const char* k_hlsl =
    "RaytracingAccelerationStructure as : register(t0);\n"
    "RWStructuredBuffer<uint> outv : register(u1);\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void trace(uint3 id : SV_DispatchThreadID) {\n"
    "    if (id.x >= 32 || id.y >= 32) return;\n"
    "    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;\n"
    "    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;\n"
    "    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;\n"
    "    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);\n"
    "    q.Proceed();\n"
    "    uint res = 0;\n"
    "    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)\n"
    "        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);\n"
    "    outv[id.y * 32 + id.x] = res;\n"
    "}\n"
    "[numthreads(NHAL_WORKGROUP_SIZE)] void trace_aabb(uint3 id : SV_DispatchThreadID) {\n"
    "    if (id.x >= 32 || id.y >= 32) return;\n"
    "    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;\n"
    "    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;\n"
    "    RayQuery<RAY_FLAG_NONE> q;\n"
    "    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);\n"
    "    while (q.Proceed()) {\n"
    "        if (q.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE) continue;\n"
    "        float3 o = q.CandidateObjectRayOrigin(), d = q.CandidateObjectRayDirection();\n"
    "        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n"
    "        if (disc < 0.0) continue;\n"
    "        float t = (-b - sqrt(disc)) / a;\n"
    "        if (t >= q.RayTMin() && t <= q.CommittedRayT()) q.CommitProceduralPrimitiveHit(t);\n"
    "    }\n"
    "    uint res = 0;\n"
    "    if (q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT)\n"
    "        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);\n"
    "    outv[id.y * 32 + id.x] = res;\n"
    "}\n";

static const char* k_glsl =
    "#extension GL_EXT_ray_query : require\n"
    "layout(set = 0, binding = 0) uniform accelerationStructureEXT as;\n"
    "layout(set = 0, binding = 1) buffer O { uint outv[]; };\n"
    "void trace() {\n"
    "    uvec2 id = gl_GlobalInvocationID.xy;\n"
    "    if (id.x >= 32u || id.y >= 32u) return;\n"
    "    vec2 p = (vec2(id) + 0.5) / 16.0 - 1.0;\n"
    "    rayQueryEXT rq;\n"
    "    rayQueryInitializeEXT(rq, as, gl_RayFlagsOpaqueEXT, 0xFFu, vec3(p.x, -p.y, 1.0), 0.0, vec3(0.0, 0.0, -1.0), 10.0);\n"
    "    while (rayQueryProceedEXT(rq)) {}\n"
    "    uint r = 0u;\n"
    "    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionTriangleEXT)\n"
    "        r = (uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)) + 1u) |\n"
    "            ((uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true)) + 1u) << 8);\n"
    "    outv[id.y * 32u + id.x] = r;\n"
    "}\n"
    "void trace_aabb() {\n"
    "    uvec2 id = gl_GlobalInvocationID.xy;\n"
    "    if (id.x >= 32u || id.y >= 32u) return;\n"
    "    vec2 p = (vec2(id) + 0.5) / 16.0 - 1.0;\n"
    "    rayQueryEXT rq;\n"
    "    rayQueryInitializeEXT(rq, as, gl_RayFlagsNoneEXT, 0xFFu, vec3(p.x, -p.y, 1.0), 0.0, vec3(0.0, 0.0, -1.0), 10.0);\n"
    "    while (rayQueryProceedEXT(rq)) {\n"
    "        if (rayQueryGetIntersectionTypeEXT(rq, false) != gl_RayQueryCandidateIntersectionAABBEXT) continue;\n"
    "        vec3 o = rayQueryGetIntersectionObjectRayOriginEXT(rq, false);\n"
    "        vec3 d = rayQueryGetIntersectionObjectRayDirectionEXT(rq, false);\n"
    "        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n"
    "        if (disc < 0.0) continue;\n"
    "        float t = (-b - sqrt(disc)) / a;\n"
    "        if (t >= 0.0) rayQueryGenerateIntersectionEXT(rq, t);\n"
    "    }\n"
    "    uint r = 0u;\n"
    "    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionGeneratedEXT)\n"
    "        r = (uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)) + 1u) |\n"
    "            ((uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true)) + 1u) << 8);\n"
    "    outv[id.y * 32u + id.x] = r;\n"
    "}\n";

enum { S = 32 };

static int g_pending;
static uint32_t g_out[S * S];

static void read_done(void* user, nhal_status s) {
    (void)user;
    CHECK_OK(s);
    --g_pending;
}

static uint32_t at(int x, int y) { return g_out[y * S + x]; }

static uint32_t hit(uint32_t index, uint32_t id) { return (index + 1u) | ((id + 1u) << 8); }

static const nhal_gfx_device_v2* G;
static const nhal_gfx_raytracing_v1* R;

/* Strahlen in die TLAS schießen und das Bild nach g_out lesen. */
static void trace(nhal_gfx_commands* c, nhal_gfx_pipeline* pipe, nhal_gfx_accel* tlas, nhal_gfx_buffer* out) {
    nhal_gfx_pass* p = G->compute_pass_begin(c, NULL);
    G->pass_set_pipeline(p, pipe);
    R->pass_set_tlas(p, 0, tlas);
    G->pass_set_buffer(p, 1, out, 0, 0);
    G->pass_dispatch(p, S / 8, S / 8, 1);
    G->pass_end(p);
    uint64_t serial = 0;
    CHECK_OK(G->commands_submit(c, &serial));
    CHECK_OK(G->wait(serial, NHAL_GFX_WAIT_FOREVER));
    memset(g_out, 0xEE, sizeof g_out);
    CHECK_OK(G->buffer_read(out, 0, sizeof g_out, g_out, read_done, NULL));
    ++g_pending;
    for (int i = 0; i < 5000 && g_pending > 0; ++i) {
        G->poll();
        usleep(1000);
    }
    CHECK(g_pending == 0);
}

/* Eine Liste mit genau einem Fehler muss beim Abschicken scheitern. */
static void expect_error(void (*fill)(nhal_gfx_commands*, void*), void* user) {
    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    fill(c, user);
    CHECK(G->commands_submit(c, NULL).code == NHAL_ERR_INVALID_ARGUMENT);
}

typedef struct bad_case {
    nhal_gfx_accel* accel;
    nhal_gfx_tlas_build build;
} bad_case;

static void bad_refit_blas(nhal_gfx_commands* c, void* u) { R->commands_refit_blas(c, ((bad_case*)u)->accel); }
static void bad_build(nhal_gfx_commands* c, void* u) {
    bad_case* b = (bad_case*)u;
    R->commands_build_tlas_ex(c, b->accel, &b->build);
}

/* Box [−0,3; 0,3]³ als BLAS, Instanz bei x = 0,5 mit ID 5; der Shader schneidet eine Kugel (Radius 0,3). */
static void aabbs(nhal_gfx_shader* sh, nhal_gfx_buffer* out) {
    const float box[6] = { -0.3f, -0.3f, -0.3f, 0.3f, 0.3f, 0.3f };
    const nhal_gfx_buffer_desc bdesc = { 32, NHAL_GFX_BUFFER_VERTEX };
    nhal_gfx_buffer* boxes = NULL;
    float padded[8] = { 0 };
    memcpy(padded, box, sizeof box);
    CHECK_OK(G->buffer_create(&bdesc, padded, &boxes));
    nhal_gfx_blas_desc bd;
    memset(&bd, 0, sizeof bd);
    bd.aabbs = boxes;
    bd.aabb_stride = 24;
    bd.aabb_count = 1;
    nhal_gfx_accel *blas = NULL, *tlas = NULL, *none = NULL;
    bd.aabb_stride = 20; /* kein Vielfaches von 8 */
    CHECK(R->blas_create(&bd, &none).code == NHAL_ERR_INVALID_ARGUMENT && !none);
    bd.aabb_stride = 24;
    bd.aabb_count = 2; /* reicht über den Puffer hinaus */
    CHECK(R->blas_create(&bd, &none).code == NHAL_ERR_INVALID_ARGUMENT && !none);
    bd.aabb_count = 1;
    bd.vertices = boxes; /* beides geht nicht */
    CHECK(R->blas_create(&bd, &none).code == NHAL_ERR_INVALID_ARGUMENT && !none);
    bd.vertices = NULL;
    CHECK_OK(R->blas_create(&bd, &blas));
    const nhal_gfx_tlas_desc td = { 1, false };
    CHECK_OK(R->tlas_create(&td, &tlas));
    const nhal_gfx_binding_desc binds[2] = {
        { 0, NHAL_GFX_BIND_ACCELERATION_STRUCTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE },
        { 1, NHAL_GFX_BIND_STORAGE_BUFFER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE },
    };
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = sh;
    cp.entry = "trace_aabb";
    cp.binding_count = 2;
    cp.bindings = binds;
    cp.workgroup_size[0] = cp.workgroup_size[1] = 8;
    cp.workgroup_size[2] = 1;
    nhal_gfx_pipeline* pipe = NULL;
    CHECK_OK(G->compute_pipeline_create(&cp, &pipe));
    if (blas && tlas && pipe) {
        const nhal_gfx_instance inst = { blas, { 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 };
        const uint32_t id = 5;
        const nhal_gfx_tlas_build b = { sizeof b, &inst, 1, &id, false };
        nhal_gfx_commands* c = NULL;
        CHECK_OK(G->commands_begin(&c));
        R->commands_build_blas(c, blas);
        R->commands_build_tlas_ex(c, tlas, &b);
        trace(c, pipe, tlas, out);
        int hits = 0, outside = 0, wrong = 0;
        for (int y = 0; y < S; ++y) {
            for (int x = 0; x < S; ++x) {
                const float px = (x + 0.5f) / 16.0f - 1.0f - 0.5f, py = (y + 0.5f) / 16.0f - 1.0f;
                const float r2 = px * px + py * py;
                const uint32_t v = at(x, y);
                if (v) {
                    ++hits;
                    wrong += v != hit(0, 5);
                    outside += r2 > 0.3f * 0.3f + 0.01f;
                } else if (r2 < 0.3f * 0.3f - 0.01f) {
                    ++outside; /* in der Kugel, aber kein Treffer */
                }
            }
        }
        CHECK(at(23, 15) == hit(0, 5) && at(28, 11) == 0); /* Mitte; Ecke der Box außerhalb der Kugel */
        CHECK(hits > 50 && hits < 100 && outside == 0 && wrong == 0);
        printf("raytracing_test: AABB-BLAS – Kugel im Shader, %d Pixel getroffen, Ecken der Box frei\n", hits);
    }
    G->pipeline_destroy(pipe);
    R->accel_destroy(tlas);
    R->accel_destroy(blas);
    G->buffer_destroy(boxes);
}

/* Eigene IDs, Refit der TLAS und der BLAS. */
static void updates(nhal_gfx_pipeline* pipe, nhal_gfx_buffer* out, nhal_gfx_accel* fixed_blas, nhal_gfx_accel* fixed_tlas) {
    float tri[9] = { -0.4f, -0.4f, 0.0f, 0.4f, -0.4f, 0.0f, 0.0f, 0.4f, 0.0f };
    const nhal_gfx_buffer_desc vd = { sizeof tri, NHAL_GFX_BUFFER_VERTEX | NHAL_GFX_BUFFER_COPY_DST };
    nhal_gfx_buffer* vertices = NULL;
    CHECK_OK(G->buffer_create(&vd, tri, &vertices));
    nhal_gfx_blas_desc bd;
    memset(&bd, 0, sizeof bd);
    bd.vertices = vertices;
    bd.vertex_stride = 12;
    bd.vertex_count = 3;
    bd.triangle_count = 1;
    bd.opaque = true;
    bd.allow_update = true;
    nhal_gfx_accel *blas = NULL, *tlas = NULL;
    CHECK_OK(R->blas_create(&bd, &blas));
    const nhal_gfx_tlas_desc td = { 4, true };
    CHECK_OK(R->tlas_create(&td, &tlas));
    if (!blas || !tlas || !vertices) return;
    nhal_gfx_instance inst[2] = {
        { blas, { 1, 0, 0, -0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 },
        { blas, { 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 },
    };
    const uint32_t ids[2] = { 7, 9 };
    nhal_gfx_tlas_build b = { sizeof b, inst, 2, ids, false };

    /* Regeln */
    bad_case bc;
    memset(&bc, 0, sizeof bc);
    bc.accel = fixed_blas;
    expect_error(bad_refit_blas, &bc); /* ohne allow_update */
    bc.accel = blas;
    expect_error(bad_refit_blas, &bc); /* noch nicht gebaut */
    bc.accel = tlas;
    bc.build = b;
    bc.build.refit = true;
    expect_error(bad_build, &bc); /* Refit vor dem ersten Bau */
    const uint32_t too_big[2] = { 1, 0x1000000u };
    bc.build = b;
    bc.build.instance_ids = too_big;
    expect_error(bad_build, &bc);
    bc.build = b;
    bc.build.struct_size = 4;
    expect_error(bad_build, &bc);

    nhal_gfx_commands* c = NULL;
    CHECK_OK(G->commands_begin(&c));
    R->commands_build_blas(c, blas);
    R->commands_build_tlas_ex(c, tlas, &b);
    trace(c, pipe, tlas, out);
    CHECK(at(8, 19) == hit(0, 7) && at(23, 19) == hit(1, 9) && at(0, 0) == 0);

    bc.accel = fixed_tlas; /* ohne allow_update */
    bc.build = b;
    bc.build.refit = true;
    expect_error(bad_build, &bc);
    bc.accel = tlas;
    bc.build.count = 1; /* andere Zahl */
    expect_error(bad_build, &bc);

    /* TLAS-Refit: Instanzen tauschen die Plätze, IDs bleiben an der Instanz. */
    inst[0].transform[3] = 0.5f;
    inst[1].transform[3] = -0.5f;
    b.refit = true;
    CHECK_OK(G->commands_begin(&c));
    R->commands_build_tlas_ex(c, tlas, &b);
    trace(c, pipe, tlas, out);
    const bool swapped = at(8, 19) == hit(1, 9) && at(23, 19) == hit(0, 7);
    CHECK(swapped);

    /* BLAS-Refit: Dreieck um 0,6 nach oben, danach TLAS-Refit für die neuen Grenzen. */
    for (int k = 1; k < 9; k += 3) tri[k] += 0.6f;
    CHECK_OK(G->buffer_write(vertices, 0, tri, sizeof tri));
    CHECK_OK(G->commands_begin(&c));
    R->commands_refit_blas(c, blas);
    R->commands_build_tlas_ex(c, tlas, &b);
    trace(c, pipe, tlas, out);
    const bool moved = at(8, 19) == 0 && at(8, 7) == hit(1, 9) && at(23, 7) == hit(0, 7);
    CHECK(moved);
    printf("raytracing_test: eigene IDs (7, 9), TLAS-Refit %s, BLAS-Refit %s\n", swapped ? "tauscht" : "FALSCH",
           moved ? "verschiebt" : "FALSCH");
    R->accel_destroy(tlas);
    R->accel_destroy(blas);
    G->buffer_destroy(vertices);
}

int main(void) {
    const nhal_request req[] = {
        { NHAL_FEATURE_GFX_DEVICE, 2u, NHAL_REQUIRED },
        { NHAL_FEATURE_GFX_RAYTRACING, 1u, NHAL_OPTIONAL },
    };
    const nhal_manifest m = { req, 2 };
    const nhal_init_info info = { sizeof info, &m, NULL };
    nhal_context* ctx = NULL;
    const nhal_status s = nhal_init(&info, &ctx);
    if (s.code == NHAL_ERR_UNAVAILABLE) {
        printf("raytracing_test: keine GPU – %s\n", s.reason);
        return 0;
    }
    CHECK_OK(s);
    G = nhal_get_gfx_device_v2(ctx);
    R = nhal_get_gfx_raytracing_v1(ctx);
    if (!G) return check_report("raytracing_test");
    if (!R) {
        nhal_feature_info fi;
        memset(&fi, 0, sizeof fi);
        nhal_query(ctx, NHAL_FEATURE_GFX_RAYTRACING, &fi);
        printf("raytracing_test: kein Raytracing – %s\n", fi.status.reason ? fi.status.reason : "nicht verfügbar");
        nhal_shutdown(ctx);
        return check_report("raytracing_test");
    }

    nhal_gfx_info gi;
    G->info(&gi);
    if (gi.backend && !strcmp(gi.backend, "vulkan") && strstr(gi.device_name, "llvmpipe")) {
        /* lavapipe (Mesa 26.0, aarch64) stürzt schon beim kleinsten BLAS-Bau ab – auch ohne NHAL geprüft. */
        printf("raytracing_test: auf lavapipe übersprungen – bekannter Treiberfehler beim BLAS-Bau\n");
        nhal_shutdown(ctx);
        return check_report("raytracing_test");
    }
    const float tri[9] = { -0.4f, -0.4f, 0.0f, 0.4f, -0.4f, 0.0f, 0.0f, 0.4f, 0.0f };
    const nhal_gfx_buffer_desc vd = { sizeof tri, NHAL_GFX_BUFFER_VERTEX };
    nhal_gfx_buffer* vertices = NULL;
    CHECK_OK(G->buffer_create(&vd, tri, &vertices));
    const nhal_gfx_buffer_desc od = { sizeof g_out, NHAL_GFX_BUFFER_STORAGE | NHAL_GFX_BUFFER_COPY_SRC };
    nhal_gfx_buffer* out = NULL;
    CHECK_OK(G->buffer_create(&od, NULL, &out));

    /* Regeln vor der GPU. */
    nhal_gfx_accel* none = NULL;
    nhal_gfx_blas_desc bd = { out, 0, 12, 3, NULL, 0, NHAL_GFX_INDEX_UINT16, 1, true, false };
    CHECK(R->blas_create(&bd, &none).code == NHAL_ERR_INVALID_ARGUMENT && !none); /* Usage VERTEX fehlt */
    bd.vertices = vertices;
    bd.triangle_count = 2;
    CHECK(R->blas_create(&bd, &none).code == NHAL_ERR_INVALID_ARGUMENT && !none); /* zu wenige Vertices */
    const nhal_gfx_tlas_desc big = { 70000, false };
    CHECK(R->tlas_create(&big, &none).code == NHAL_ERR_INVALID_ARGUMENT && !none);

    bd.triangle_count = 1;
    nhal_gfx_accel *blas = NULL, *tlas = NULL;
    CHECK_OK(R->blas_create(&bd, &blas));
    const nhal_gfx_tlas_desc td = { 4, false };
    CHECK_OK(R->tlas_create(&td, &tlas));

    const nhal_gfx_shader_desc sd = { k_msl, NULL, k_hlsl, NULL, 0, k_glsl };
    nhal_gfx_shader* sh = NULL;
    CHECK_OK(G->shader_create(&sd, &sh));
    const nhal_gfx_binding_desc binds[2] = {
        { 0, NHAL_GFX_BIND_ACCELERATION_STRUCTURE, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE },
        { 1, NHAL_GFX_BIND_STORAGE_BUFFER, NHAL_GFX_STAGE_COMPUTE, NHAL_GFX_FORMAT_NONE },
    };
    nhal_gfx_compute_pipeline_desc cp;
    memset(&cp, 0, sizeof cp);
    cp.shader = sh;
    cp.entry = "trace";
    cp.binding_count = 2;
    cp.bindings = binds;
    cp.workgroup_size[0] = cp.workgroup_size[1] = 8;
    cp.workgroup_size[2] = 1;
    nhal_gfx_pipeline* pipe = NULL;
    CHECK_OK(G->compute_pipeline_create(&cp, &pipe));

    const nhal_gfx_instance inst[2] = {
        { blas, { 1, 0, 0, -0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 },
        { blas, { 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0 }, 0 },
    };

    if (blas && tlas && pipe && out) {
        /* TLAS vor der BLAS bauen: Fehler in der Liste. */
        nhal_gfx_commands* c = NULL;
        CHECK_OK(G->commands_begin(&c));
        R->commands_build_tlas(c, tlas, inst, 2);
        CHECK(G->commands_submit(c, NULL).code == NHAL_ERR_INVALID_ARGUMENT);

        CHECK_OK(G->commands_begin(&c));
        R->commands_build_blas(c, blas);
        R->commands_build_tlas(c, tlas, inst, 2);
        trace(c, pipe, tlas, out);

        CHECK(at(8, 19) == hit(0, 0));  /* links: (−0.47, −0.22); ohne IDs = Position */
        CHECK(at(23, 19) == hit(1, 1)); /* rechts: (0.47, −0.22) */
        CHECK(at(0, 0) == 0 && at(15, 19) == 0 && at(31, 31) == 0);
        int left = 0, right = 0;
        for (int i = 0; i < S * S; ++i) {
            left += g_out[i] == hit(0, 0);
            right += g_out[i] == hit(1, 1);
        }
        CHECK(left > 0 && left == right);
        printf("raytracing_test: Treffer links %d, rechts %d Pixel\n", left, right);
        if (R->struct_size >= sizeof *R) {
            updates(pipe, out, blas, tlas);
            aabbs(sh, out);
        }
    }

    char msg[256];
    while (G->take_error(msg, sizeof msg)) {
        fprintf(stderr, "raytracing_test: GPU meldet: %s\n", msg);
        ++g_failures;
    }
    R->accel_destroy(tlas);
    R->accel_destroy(blas);
    G->pipeline_destroy(pipe);
    G->shader_destroy(sh);
    G->buffer_destroy(out);
    G->buffer_destroy(vertices);
    nhal_shutdown(ctx);
    return check_report("raytracing_test");
}
