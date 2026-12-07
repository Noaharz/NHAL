/*
 * gfx.raytracing, Version 1: Beschleunigungsstrukturen und Ray Queries.
 *
 * Baut auf gfx.device (Version 2) auf. Zwei Stufen wie in Metal, DXR und
 * Vulkan:
 *   BLAS (unten): Dreiecke aus einem Vertex- und optional einem Index-Puffer.
 *   TLAS (oben):  Instanzen von BLAS mit je einer 3×4-Transformation.
 * Beide werden in einer Befehlsliste gebaut (außerhalb eines Passes) und
 * danach in Shadern abgefragt (Ray Queries, z. B. in einem Compute-Shader).
 *
 * Bindung (eine TLAS pro Slot): In der Pipeline als Slot-Bindung mit
 * NHAL_GFX_BIND_ACCELERATION_STRUCTURE deklarieren, im Pass mit pass_set_tlas setzen.
 *   MSL:  instance_acceleration_structure as [[buffer(SLOT)]]
 *   GLSL: layout(set = 0, binding = SLOT) uniform accelerationStructureEXT as;
 *         (mit #extension GL_EXT_ray_query : require am Anfang des Moduls)
 *   HLSL: RaytracingAccelerationStructure as : register(tSLOT);
 *   Instanz-Index im Treffer = Position der Instanz im Array von build_tlas:
 *     MSL res.instance_id, HLSL CommittedInstanceIndex(),
 *     GLSL rayQueryGetIntersectionInstanceIdEXT.
 *   Eigene Instanz-ID (build_tlas_ex mit instance_ids, sonst = Position):
 *     MSL res.user_instance_id, HLSL CommittedInstanceID(),
 *     GLSL rayQueryGetIntersectionInstanceCustomIndexEXT.
 *
 * AABB-Geometrie (neu): Eine BLAS aus Boxen statt Dreiecken; was in der Box
 * getroffen wird, entscheidet der Shader (Kugeln, Kapseln, Voxel …). In der
 * Ray Query kommt jede getroffene Box als Kandidat; der Shader rechnet im
 * Objektraum und meldet den Treffer mit seinem t:
 *   MSL:  intersection_query<instancing> q(r, as); while (q.next())
 *         if (q.get_candidate_intersection_type() == intersection_type::bounding_box)
 *           { q.get_candidate_ray_origin() / _direction() (Objektraum) …
 *             q.commit_bounding_box_intersection(t); }
 *         danach q.get_committed_intersection_type() == intersection_type::bounding_box
 *   HLSL: while (q.Proceed()) if (q.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE)
 *           { q.CandidateObjectRayOrigin() / Direction() … q.CommitProceduralPrimitiveHit(t); }
 *         danach q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT
 *   GLSL: while (rayQueryProceedEXT(rq)) if (rayQueryGetIntersectionTypeEXT(rq, false) ==
 *           gl_RayQueryCandidateIntersectionAABBEXT) { rayQueryGetIntersectionObjectRayOriginEXT(rq, false) …
 *           rayQueryGenerateIntersectionEXT(rq, t); }
 *         danach rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionGeneratedEXT
 * t muss zwischen tmin und dem bisher nächsten Treffer liegen.
 *
 * Refit (neu, hinten an der Tabelle; vorher struct_size prüfen): Mit
 * allow_update angelegte Strukturen lassen sich schneller aktualisieren als
 * neu bauen. commands_refit_blas liest die Vertices neu (gleiche Puffer, gleiche
 * Zahl, nur die Positionen dürfen sich ändern); build_tlas_ex mit refit nimmt
 * neue Transformationen, Masken und IDs bei gleicher Zahl und gleicher BLAS je
 * Instanz. Die Qualität sinkt mit großen Bewegungen – dann neu bauen.
 *
 * Reihenfolge: build_blas vor build_tlas (in derselben oder einer früheren
 * Liste); eine TLAS gilt bis zum nächsten build_tlas.
 *
 * Verfügbarkeit: nhal_init meldet NHAL_ERR_UNAVAILABLE ohne fähige GPU
 * (Metal: supportsRaytracing, Apple Silicon; Vulkan: VK_KHR_acceleration_structure
 * und VK_KHR_ray_query). Puffer für Vertices und Indizes brauchen unter Vulkan
 * nichts Besonderes: NHAL gibt ihnen die nötigen Flags selbst. WebGPU kennt kein Raytracing;
 * im Web wird das Feature beim Bauen abgelehnt.
 */
#ifndef NHAL_FEATURES_GFX_RAYTRACING_H
#define NHAL_FEATURES_GFX_RAYTRACING_H

#include "nhal/features/gfx/device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_gfx_accel nhal_gfx_accel; /* BLAS oder TLAS */

typedef struct nhal_gfx_blas_desc {
    nhal_gfx_buffer* vertices; /* Usage VERTEX; je Vertex drei float (x, y, z) */
    uint64_t vertex_offset;    /* Vielfaches von 4 */
    uint32_t vertex_stride;    /* mindestens 12, Vielfaches von 4 */
    uint32_t vertex_count;
    nhal_gfx_buffer* indices; /* NULL = je drei Vertices ein Dreieck; sonst Usage INDEX */
    uint64_t index_offset;
    nhal_gfx_index_format index_format;
    uint32_t triangle_count;
    bool opaque; /* true: keine Any-Hit-Prüfung */
    bool allow_update; /* neu: commands_refit_blas erlaubt */
    /* Neu: AABB-Geometrie statt Dreiecken (dann bleiben vertices und indices NULL).
     * Je Box sechs float: min x, y, z, max x, y, z. Usage VERTEX. */
    nhal_gfx_buffer* aabbs;
    uint64_t aabb_offset; /* Vielfaches von 8 */
    uint32_t aabb_stride; /* mindestens 24, Vielfaches von 8 */
    uint32_t aabb_count;
} nhal_gfx_blas_desc;

typedef struct nhal_gfx_tlas_desc {
    uint32_t max_instances; /* 1..65536 */
    bool allow_update;      /* neu: build_tlas_ex mit refit erlaubt */
} nhal_gfx_tlas_desc;

typedef struct nhal_gfx_instance {
    const nhal_gfx_accel* blas;
    float transform[12]; /* 3×4, zeilenweise: x' = t[0]x + t[1]y + t[2]z + t[3] … */
    uint32_t mask;       /* 8 Bit; 0 = 0xFF (für alle Strahlen sichtbar) */
} nhal_gfx_instance;

/* Für commands_build_tlas_ex (neu). */
typedef struct nhal_gfx_tlas_build {
    uint32_t struct_size;
    const nhal_gfx_instance* instances;
    uint32_t count;
    const uint32_t* instance_ids; /* NULL = Position im Array; sonst je Instanz 0..0xFFFFFF */
    bool refit;                   /* nur aktualisieren (allow_update, gleiche Zahl und BLAS) */
} nhal_gfx_tlas_build;

typedef struct nhal_gfx_raytracing_v1 {
    uint32_t struct_size;
    /* Legt Speicher an; Inhalt kommt erst mit commands_build_blas. */
    nhal_status (*blas_create)(const nhal_gfx_blas_desc* desc, nhal_gfx_accel** out);
    nhal_status (*tlas_create)(const nhal_gfx_tlas_desc* desc, nhal_gfx_accel** out);
    void (*accel_destroy)(nhal_gfx_accel* accel);
    /* Außerhalb eines Passes; Fehler landen wie üblich in der Befehlsliste. */
    void (*commands_build_blas)(nhal_gfx_commands* commands, nhal_gfx_accel* blas);
    void (*commands_build_tlas)(nhal_gfx_commands* commands, nhal_gfx_accel* tlas,
                                const nhal_gfx_instance* instances, uint32_t count);
    /* Im Compute- oder Render-Pass; MSL [[buffer(slot)]]. */
    void (*pass_set_tlas)(nhal_gfx_pass* pass, uint32_t slot, nhal_gfx_accel* tlas);

    /* Neu: Refit und eigene Instanz-IDs (außerhalb eines Passes). */
    void (*commands_refit_blas)(nhal_gfx_commands* commands, nhal_gfx_accel* blas);
    void (*commands_build_tlas_ex)(nhal_gfx_commands* commands, nhal_gfx_accel* tlas, const nhal_gfx_tlas_build* build);
} nhal_gfx_raytracing_v1;

static inline const nhal_gfx_raytracing_v1* nhal_get_gfx_raytracing_v1(const nhal_context* ctx) {
    return (const nhal_gfx_raytracing_v1*)nhal_get(ctx, NHAL_FEATURE_GFX_RAYTRACING, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX_RAYTRACING_H */
