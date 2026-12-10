/*
 * gfx.mesh_shader – Direct3D 12 (Amplification- und Mesh-Shader, Shader-Modell
 * 6.5). Teilt Gerät und Strukturen mit gfx.device (windows/gfx/d3d12.h).
 * Object heißt in D3D12 "Amplification".
 *
 * HLSL wie bei gfx.device, übersetzt aber mit DXC (dxcompiler.dll; dxil.dll
 * zum Signieren daneben) statt d3dcompiler – also auch die Pixel-Stufe.
 * NHAL setzt NHAL_STAGE_OBJECT/MESH/FRAGMENT, NHAL_ENTRY_<entry> und
 * NHAL_WORKGROUP_SIZE für [numthreads(...)]. Die Nutzlast ist ein
 * groupshared-Struct, das die Object-Stufe an DispatchMesh übergibt.
 */
#include "nhal/features/gfx/mesh_shader.h"
#include "windows/gfx/d3d12.h"

#include <stdio.h>
#include <string.h>

#if defined(_MSC_VER)
#pragma warning(disable : 4324) /* Auffüllen bis zur Ausrichtung ist hier gewollt (Pipeline-Stream) */
#endif

/* Teilobjekte eines Pipeline-Streams; jedes ist auf sizeof(void*) ausgerichtet. */
#define SUBOBJECT(name, T)                     \
    typedef struct __declspec(align(8)) name { \
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; \
        T value;                               \
    } name
SUBOBJECT(so_root, ID3D12RootSignature*);
SUBOBJECT(so_shader, D3D12_SHADER_BYTECODE);
SUBOBJECT(so_blend, D3D12_BLEND_DESC);
SUBOBJECT(so_uint, UINT);
SUBOBJECT(so_raster, D3D12_RASTERIZER_DESC);
SUBOBJECT(so_depth, D3D12_DEPTH_STENCIL_DESC);
SUBOBJECT(so_formats, nhal_d3d_rt_formats);
SUBOBJECT(so_dsv, DXGI_FORMAT);
SUBOBJECT(so_samples, DXGI_SAMPLE_DESC);

typedef struct mesh_stream {
    so_root root;
    so_shader ms;
    so_shader ps;
    so_blend blend;
    so_uint mask;
    so_raster raster;
    so_depth depth;
    so_formats formats;
    so_dsv dsv;
    so_samples samples;
    so_shader as; /* zuletzt: entfällt ohne Object-Stufe */
} mesh_stream;

static bool threads_ok(const uint32_t t[3]) {
    return t[0] && t[1] && t[2] && (uint64_t)t[0] * t[1] * t[2] <= 128u; /* D3D12: höchstens 128 je Gruppe */
}

static nhal_status mesh_pipeline_create(const nhal_gfx_mesh_pipeline_desc* d, nhal_gfx_pipeline** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    ID3D12Device* dev = nhal_d3d_device();
    if (!dev) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein D3D12-Gerät");
    const nhal_gfx_layout* groups[NHAL_GFX_MAX_GROUPS];
    nhal_d3d_layouts_of(d->groups, groups);
    nhal_gfx_pipeline_layout layout;
    nhal_status s = nhal_gfx_make_pipeline_layout(d->bindings, d->binding_count, groups, d->constants_size,
                                                  NHAL_GFX_STAGE_OBJECT | NHAL_GFX_STAGE_MESH | NHAL_GFX_STAGE_FRAGMENT,
                                                  "Mesh-Bindungen nur für OBJECT, MESH und FRAGMENT", &layout);
    if (s.code) return s;
    nhal_gfx_pass_shape shape;
    if ((s = nhal_gfx_check_targets(d->color_count, d->colors, d->depth_format, d->fragment_entry, d->depth_test,
                                    d->depth_compare, d->sample_count, &shape))
            .code)
        return s;
    if ((s = nhal_gfx_check_color_bytes(&shape, NHAL_GFX_MAX_COLOR_TARGETS * 16u)).code) return s;
    if (!d->shader || !d->mesh_entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder mesh_entry fehlt");
    if (!threads_ok(d->mesh_threads) || (d->object_entry && !threads_ok(d->object_threads)))
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Threads je Gruppe: jede Achse > 0, zusammen höchstens 128 (D3D12)");
    if (d->payload_bytes > 16384u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Nutzlast über 16384 Bytes");

    nhal_gfx_pipeline* p = (nhal_gfx_pipeline*)nhal_d3d_alloc(sizeof *p);
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Pipeline");
    p->kind = D_MESH;
    p->pl = layout;
    p->shape = shape;
    void* blobs[3] = { NULL, NULL, NULL };
    D3D12_SHADER_BYTECODE code[3];
    memset(code, 0, sizeof code);
    const char* names[3] = { d->object_entry, d->mesh_entry, d->fragment_entry };
    const uint32_t* threads[3] = { d->object_threads, d->mesh_threads, NULL };
    for (int i = 0; i < 3 && !s.code; ++i) {
        if (names[i]) s = nhal_d3d_compile_dxc(d->shader, names[i], i, threads[i], &blobs[i], &code[i]);
    }
    if (!s.code) s = nhal_d3d_make_root(p);
    if (!s.code) {
        nhal_d3d_gfx_state st;
        nhal_d3d_fill_gfx_state(&st, d->color_count, d->colors, d->depth_format, d->depth_test, d->depth_write,
                                d->depth_compare, d->cull, d->front_face);
        mesh_stream ms;
        memset(&ms, 0, sizeof ms);
        ms.root = (so_root){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, p->root };
        ms.ms = (so_shader){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, code[1] };
        ms.ps = (so_shader){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, code[2] };
        ms.blend = (so_blend){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, st.blend };
        ms.mask = (so_uint){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT_MAX };
        ms.raster = (so_raster){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, st.raster };
        ms.depth = (so_depth){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, st.depth };
        ms.formats = (so_formats){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, st.formats };
        ms.dsv = (so_dsv){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, st.dsv };
        ms.samples = (so_samples){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, { shape.samples, 0 } };
        ms.as = (so_shader){ D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, code[0] };
        const D3D12_PIPELINE_STATE_STREAM_DESC sd = { d->object_entry ? sizeof ms : offsetof(mesh_stream, as), &ms };
        ID3D12Device2* dev2 = NULL;
        HRESULT hr = ID3D12Device_QueryInterface(dev, &IID_ID3D12Device2, (void**)&dev2);
        if (SUCCEEDED(hr)) {
            hr = ID3D12Device2_CreatePipelineState(dev2, &sd, &IID_ID3D12PipelineState, (void**)&p->pso);
            ID3D12Device2_Release(dev2);
        }
        if (FAILED(hr)) {
            char msg[96];
            snprintf(msg, sizeof msg, "CreatePipelineState (Mesh) fehlgeschlagen (HRESULT 0x%08lx)", (unsigned long)hr);
            nhal_d3d_push_error(msg);
            s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "D3D12 lehnt die Mesh-Pipeline ab (Details: take_error)");
        }
    }
    for (int i = 0; i < 3; ++i) nhal_d3d_release_blob(blobs[i]);
    if (s.code) {
        nhal_d3d_free_pipeline(p);
        return s;
    }
    *out = p;
    return nhal_status_ok();
}

static void mesh_draw(nhal_gfx_pass* p, uint32_t x, uint32_t y, uint32_t z) {
    ID3D12GraphicsCommandList* cl = nhal_d3d_ready_mesh(p);
    if (!cl) return;
    if (x > 65535u || y > 65535u || z > 65535u) {
        nhal_d3d_record(p, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Höchstens 65535 Gruppen je Achse"));
        return;
    }
    if (!x || !y || !z) return;
    ID3D12GraphicsCommandList6* cl6 = NULL;
    if (FAILED(ID3D12GraphicsCommandList_QueryInterface(cl, &IID_ID3D12GraphicsCommandList6, (void**)&cl6))) {
        nhal_d3d_record(p, nhal_status_error(NHAL_ERR_UNAVAILABLE, "ID3D12GraphicsCommandList6 fehlt"));
        return;
    }
    ID3D12GraphicsCommandList6_DispatchMesh(cl6, x, y, z);
    ID3D12GraphicsCommandList6_Release(cl6);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator; /* Speicher kommt über gfx.device */
    return nhal_d3d_mesh_caps();
}

static void feature_shutdown(void) {}

static const nhal_gfx_mesh_shader_v1 table = {
    sizeof(nhal_gfx_mesh_shader_v1),
    mesh_pipeline_create,
    mesh_draw,
};

const nhal_feature_impl nhal_impl_gfx_mesh_shader = { 1u, feature_init, feature_shutdown, &table };
