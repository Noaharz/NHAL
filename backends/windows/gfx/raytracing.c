/*
 * gfx.raytracing – Direct3D 12 (DXR 1.1, Inline-Raytracing mit Ray Queries).
 * Teilt Gerät und Strukturen mit gfx.device (windows/gfx/d3d12.h).
 *
 * BLAS und TLAS liegen dauerhaft im Zustand RAYTRACING_ACCELERATION_STRUCTURE.
 * Scratch- und Instanzpuffer entstehen je Bau und werden frei, sobald die GPU
 * fertig ist. Shader mit Ray Queries übersetzt NHAL mit DXC (cs_6_5); die TLAS
 * liegt als Root-SRV auf t<slot>:
 *   RaytracingAccelerationStructure as : register(t0);
 * Instanz-Index im Treffer (CommittedInstanceIndex) = Position im Array von build_tlas,
 * CommittedInstanceID = eigene ID (build_tlas_ex) bzw. ebenfalls die Position.
 * Refit: Bau mit PERFORM_UPDATE und der Struktur selbst als Quelle.
 */
#include "nhal/features/gfx/raytracing.h"
#include "windows/gfx/d3d12.h"
#include "common/gfx/raytracing_check.h"

#include <string.h>

#define MAX_INSTANCES 65536u

struct nhal_gfx_accel {
    bool top, built;
    uint32_t max_instances;
    ID3D12Resource* result;
    D3D12_GPU_VIRTUAL_ADDRESS va;
    uint64_t scratch;
    D3D12_RAYTRACING_GEOMETRY_DESC geometry; /* BLAS */
    nhal_gfx_buffer* vertices;
    nhal_gfx_buffer* indices;
    bool allow_update;
    uint64_t update_scratch;
    uint32_t last_count;    /* TLAS: Instanzen beim letzten Bau */
    const void** last_blas; /* TLAS mit allow_update: BLAS je Instanz */
};

static D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS build_flags(bool allow_update) {
    return D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
           (allow_update ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE
                         : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE);
}

static ID3D12Device5* device5(void) {
    ID3D12Device5* d5 = NULL;
    ID3D12Device* d = nhal_d3d_device();
    if (d && FAILED(ID3D12Device_QueryInterface(d, &IID_ID3D12Device5, (void**)&d5))) d5 = NULL;
    return d5;
}

static nhal_status make_as(nhal_gfx_accel* a, const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* in) {
    ID3D12Device5* d5 = device5();
    if (!d5) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "ID3D12Device5 fehlt");
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info;
    memset(&info, 0, sizeof info);
    ID3D12Device5_GetRaytracingAccelerationStructurePrebuildInfo(d5, in, &info);
    ID3D12Device5_Release(d5);
    if (!info.ResultDataMaxSizeInBytes) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "D3D12 nennt keine Größe für die Struktur");
    nhal_status s = nhal_d3d_fixed_buffer(info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &a->result);
    if (s.code) return s;
    a->va = ID3D12Resource_GetGPUVirtualAddress(a->result);
    a->scratch = info.ScratchDataSizeInBytes ? info.ScratchDataSizeInBytes : 256u;
    a->update_scratch = info.UpdateScratchDataSizeInBytes ? info.UpdateScratchDataSizeInBytes : 256u;
    return nhal_status_ok();
}

static D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blas_inputs(const nhal_gfx_accel* a) {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in;
    memset(&in, 0, sizeof in);
    in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    in.Flags = build_flags(a->allow_update);
    in.NumDescs = 1;
    in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    in.pGeometryDescs = &a->geometry;
    return in;
}

static D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlas_inputs(uint32_t count, D3D12_GPU_VIRTUAL_ADDRESS instances,
                                                                        bool allow_update) {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in;
    memset(&in, 0, sizeof in);
    in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    in.Flags = build_flags(allow_update);
    in.NumDescs = count;
    in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    in.InstanceDescs = instances;
    return in;
}

static nhal_status blas_create(const nhal_gfx_blas_desc* d, nhal_gfx_accel** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    if (!d->vertices || !(d->vertices->usage & NHAL_GFX_BUFFER_VERTEX))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "BLAS braucht einen Vertex-Puffer mit Usage VERTEX");
    if (d->vertex_stride < 12u || d->vertex_stride % 4u || d->vertex_offset % 4u || !d->vertex_count)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "vertex_stride ≥ 12 und Vielfaches von 4, Offset durch 4 teilbar");
    const uint64_t vbytes = (uint64_t)d->vertex_stride * (d->vertex_count - 1u) + 12u;
    if (d->vertex_offset > d->vertices->size || vbytes > d->vertices->size - d->vertex_offset)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vertices reichen über den Puffer hinaus");
    if (!d->triangle_count) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "triangle_count ist 0");
    if (d->indices) {
        const uint64_t isz = d->index_format == NHAL_GFX_INDEX_UINT32 ? 4u : 2u;
        if (!(d->indices->usage & NHAL_GFX_BUFFER_INDEX) || d->index_offset % isz || d->index_offset > d->indices->size ||
            (uint64_t)d->triangle_count * 3u * isz > d->indices->size - d->index_offset)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Index-Puffer: Usage INDEX, Offset oder Größe ungültig");
    } else if ((uint64_t)d->triangle_count * 3u > d->vertex_count) {
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ohne Indizes braucht jedes Dreieck drei eigene Vertices");
    }
    nhal_gfx_accel* a = (nhal_gfx_accel*)nhal_d3d_alloc(sizeof *a);
    if (!a) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die BLAS");
    a->allow_update = d->allow_update;
    D3D12_RAYTRACING_GEOMETRY_DESC* g = &a->geometry;
    g->Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    g->Flags = d->opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    g->Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    g->Triangles.VertexCount = d->vertex_count;
    g->Triangles.VertexBuffer.StartAddress = d->vertices->va + d->vertex_offset;
    g->Triangles.VertexBuffer.StrideInBytes = d->vertex_stride;
    if (d->indices) {
        g->Triangles.IndexFormat = d->index_format == NHAL_GFX_INDEX_UINT32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
        g->Triangles.IndexCount = d->triangle_count * 3u;
        g->Triangles.IndexBuffer = d->indices->va + d->index_offset;
    } else {
        g->Triangles.IndexFormat = DXGI_FORMAT_UNKNOWN;
        g->Triangles.VertexCount = d->triangle_count * 3u; /* ohne Indizes: genau die Dreiecke */
    }
    a->vertices = d->vertices;
    a->indices = d->indices;
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = blas_inputs(a);
    const nhal_status s = make_as(a, &in);
    if (s.code) {
        nhal_d3d_drop_resource(a->result);
        nhal_d3d_free(a, sizeof *a);
        return s;
    }
    *out = a;
    return nhal_status_ok();
}

static nhal_status tlas_create(const nhal_gfx_tlas_desc* d, nhal_gfx_accel** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    if (!d->max_instances || d->max_instances > MAX_INSTANCES) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "max_instances: 1..65536");
    nhal_gfx_accel* a = (nhal_gfx_accel*)nhal_d3d_alloc(sizeof *a);
    if (!a) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLAS");
    a->top = true;
    a->max_instances = d->max_instances;
    a->allow_update = d->allow_update;
    if (d->allow_update) {
        a->last_blas = (const void**)nhal_d3d_alloc(sizeof(void*) * d->max_instances);
        if (!a->last_blas) {
            nhal_d3d_free(a, sizeof *a);
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLAS");
        }
    }
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = tlas_inputs(d->max_instances, 0, d->allow_update);
    const nhal_status s = make_as(a, &in);
    if (s.code) {
        if (a->last_blas) nhal_d3d_free((void*)a->last_blas, sizeof(void*) * d->max_instances);
        nhal_d3d_free(a, sizeof *a);
        return s;
    }
    *out = a;
    return nhal_status_ok();
}

static void accel_destroy(nhal_gfx_accel* a) {
    if (!a) return;
    nhal_d3d_drop_resource(a->result); /* wartet auf die GPU */
    if (a->last_blas) nhal_d3d_free((void*)a->last_blas, sizeof(void*) * a->max_instances);
    nhal_d3d_free(a, sizeof *a);        /* die GPU kennt nur die Adresse, nicht diese Verwaltung */
}

/* Baut mit in (update: Refit an Ort und Stelle); Scratch lebt bis nach dem Abschicken. */
static void build(nhal_gfx_commands* c, ID3D12GraphicsCommandList* cl, nhal_gfx_accel* a,
                  const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* in, bool update) {
    nhal_gfx_buffer* scratch = nhal_d3d_temp_buffer(update ? a->update_scratch : a->scratch, false);
    if (!scratch) {
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Scratch-Puffer"));
        return;
    }
    ID3D12GraphicsCommandList4* cl4 = NULL;
    if (FAILED(ID3D12GraphicsCommandList_QueryInterface(cl, &IID_ID3D12GraphicsCommandList4, (void**)&cl4))) {
        nhal_d3d_drop_buffer(scratch);
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_UNAVAILABLE, "ID3D12GraphicsCommandList4 fehlt"));
        return;
    }
    nhal_d3d_use(c, scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC d;
    memset(&d, 0, sizeof d);
    d.DestAccelerationStructureData = a->va;
    d.Inputs = *in;
    if (update) {
        d.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        d.SourceAccelerationStructureData = a->va;
    }
    d.ScratchAccelerationStructureData = scratch->va;
    nhal_d3d_uav_barrier(c);
    ID3D12GraphicsCommandList4_BuildRaytracingAccelerationStructure(cl4, &d, 0, NULL);
    nhal_d3d_uav_barrier(c); /* Struktur ist für den nächsten Bau bzw. die Shader fertig */
    ID3D12GraphicsCommandList4_Release(cl4);
    nhal_d3d_drop_buffer(scratch);
    a->built = true;
}

static void commands_build_blas(nhal_gfx_commands* c, nhal_gfx_accel* a) {
    if (!c) return;
    if (!a || a->top || !a->result) {
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "build_blas braucht eine BLAS"));
        return;
    }
    ID3D12GraphicsCommandList* cl = nhal_d3d_outside_pass(c, "Bauen geht nicht in einem offenen Pass");
    if (!cl) return;
    nhal_d3d_use(c, a->vertices, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (a->indices) nhal_d3d_use(c, a->indices, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = blas_inputs(a);
    build(c, cl, a, &in, false);
}

static void commands_refit_blas(nhal_gfx_commands* c, nhal_gfx_accel* a) {
    if (!c) return;
    if (!a || a->top || !a->result || !a->allow_update || !a->built) {
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "refit_blas braucht eine gebaute BLAS mit allow_update"));
        return;
    }
    ID3D12GraphicsCommandList* cl = nhal_d3d_outside_pass(c, "Bauen geht nicht in einem offenen Pass");
    if (!cl) return;
    nhal_d3d_use(c, a->vertices, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (a->indices) nhal_d3d_use(c, a->indices, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = blas_inputs(a);
    build(c, cl, a, &in, true);
}

static void commands_build_tlas_ex(nhal_gfx_commands* c, nhal_gfx_accel* t, const nhal_gfx_tlas_build* b) {
    if (!c) return;
    if (!t || !t->top || !t->result) {
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "build_tlas braucht eine TLAS"));
        return;
    }
    const char* why = nhal_rt_check_build(b, t->max_instances);
    if (!why && b->refit) why = nhal_rt_check_refit(t->allow_update, t->built, t->last_count, t->last_blas, b);
    if (why) {
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why));
        return;
    }
    const nhal_gfx_instance* in = b->instances;
    const uint32_t n = b->count;
    for (uint32_t i = 0; i < n; ++i) {
        if (!in[i].blas || in[i].blas->top || !in[i].blas->built) {
            nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Instanz ohne gebaute BLAS (erst build_blas)"));
            return;
        }
    }
    ID3D12GraphicsCommandList* cl = nhal_d3d_outside_pass(c, "Bauen geht nicht in einem offenen Pass");
    if (!cl) return;
    nhal_gfx_buffer* inst = nhal_d3d_temp_buffer((uint64_t)n * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), true);
    if (!inst) {
        nhal_d3d_record_commands(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Instanzen"));
        return;
    }
    D3D12_RAYTRACING_INSTANCE_DESC* out = (D3D12_RAYTRACING_INSTANCE_DESC*)inst->mapped;
    for (uint32_t i = 0; i < n; ++i) {
        memset(&out[i], 0, sizeof out[i]);
        memcpy(out[i].Transform, in[i].transform, sizeof in[i].transform); /* beide 3×4 zeilenweise */
        out[i].InstanceID = b->instance_ids ? b->instance_ids[i] : i;
        out[i].InstanceMask = in[i].mask ? (in[i].mask & 0xFFu) : 0xFFu;
        out[i].Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
        out[i].AccelerationStructure = in[i].blas->va;
    }
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bi = tlas_inputs(n, inst->va, t->allow_update);
    build(c, cl, t, &bi, b->refit);
    nhal_d3d_drop_buffer(inst);
    if (!b->refit) {
        t->last_count = n;
        if (t->last_blas)
            for (uint32_t i = 0; i < n; ++i) t->last_blas[i] = in[i].blas;
    }
}

static void commands_build_tlas(nhal_gfx_commands* c, nhal_gfx_accel* t, const nhal_gfx_instance* in, uint32_t n) {
    nhal_gfx_tlas_build b;
    memset(&b, 0, sizeof b);
    b.struct_size = sizeof b;
    b.instances = in;
    b.count = n;
    commands_build_tlas_ex(c, t, &b);
}

static void pass_set_tlas(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_accel* t) {
    if (!p) return;
    if (!t || !t->top || !t->built || slot >= NHAL_GFX_MAX_BINDINGS) {
        nhal_d3d_record(p, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pass_set_tlas braucht eine gebaute TLAS und einen Slot unter 16"));
        return;
    }
    nhal_d3d_set_accel(p, slot, t->va);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_d3d_ray_caps();
}

static void feature_shutdown(void) {}

static const nhal_gfx_raytracing_v1 table = {
    sizeof(nhal_gfx_raytracing_v1), blas_create, tlas_create, accel_destroy,
    commands_build_blas, commands_build_tlas, pass_set_tlas,
    commands_refit_blas, commands_build_tlas_ex,
};

const nhal_feature_impl nhal_impl_gfx_raytracing = { 1u, feature_init, feature_shutdown, &table };
