/*
 * Interne Strukturen des D3D12-Backends (gfx.device). Grundsätze:
 *   - Jede Befehlsliste beginnt und endet mit allen Ressourcen im Zustand
 *     COMMON. Innerhalb der Liste merkt sich jede Ressource ihren Zustand;
 *     vor jeder Nutzung setzt NHAL den nötigen Übergang, am Ende der Liste
 *     geht alles nach COMMON zurück. So passen Listen in jeder Reihenfolge.
 *   - Lesende Puffer-Nutzungen (Vertex, Index, Uniform, Lesen im Shader,
 *     Indirect, Kopierquelle) teilen sich GENERIC_READ.
 *   - Puffer-Bindungen sind Root-Deskriptoren (Adresse + Offset), Texturen und
 *     Sampler stehen in Deskriptortabellen, die NHAL pro Draw in einen
 *     sichtbaren Heap kopiert. Push-Konstanten sind ein Root-CBV (b0, space3).
 *   - Fortschritt über einen Fence; die Seriennummern der App sind davon
 *     getrennt. Freigaben warten in einer Müllliste auf den Fence.
 */
#ifndef NHAL_BACKEND_WINDOWS_GFX_D3D12_H
#define NHAL_BACKEND_WINDOWS_GFX_D3D12_H

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define COBJMACROS
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include "common/gfx/validate.h"

typedef enum d_pipeline_kind { D_RENDER = 1, D_COMPUTE, D_MESH } d_pipeline_kind;

/* Zustand einer Ressource innerhalb der Liste mit der Nummer list. */
typedef struct d_track {
    ID3D12Resource* res;
    uint64_t list;
    D3D12_RESOURCE_STATES state;
} d_track;

struct nhal_gfx_buffer {
    d_track t;
    void* mapped; /* HOST_VISIBLE und Staging: dauerhaft gemappt */
    uint64_t size;
    uint32_t usage;
    D3D12_GPU_VIRTUAL_ADDRESS va;
};

#define D_NO_DESC UINT32_MAX

struct nhal_gfx_texture {
    d_track t;   /* bei Views: res der Textur, sonst ungenutzt */
    d_track* tr; /* Zustand der Ressource: eigener (&t) oder der der Textur (View) */
    uint32_t width, height; /* erste Stufe der View */
    nhal_gfx_format format;
    DXGI_FORMAT dxgi; /* Format der Sichten (RTV/SRV/UAV), immer typisiert */
    uint32_t usage, samples;
    uint32_t srv, uav, rtv, dsv; /* Indizes in den CPU-Heaps, D_NO_DESC = keiner */
    bool swapchain;
    nhal_gfx_sub sub;
};

struct nhal_gfx_sampler {
    uint32_t cpu;
    bool compare;
};

struct nhal_gfx_shader {
    char* hlsl;
    size_t bytes;
};

struct nhal_gfx_group_layout {
    nhal_gfx_layout layout;
};

typedef struct d_res {
    nhal_gfx_buffer* buffer;
    uint64_t offset;
    nhal_gfx_texture* texture;
    nhal_gfx_sampler* sampler;
    D3D12_GPU_VIRTUAL_ADDRESS accel; /* TLAS aus gfx.raytracing */
} d_res;

struct nhal_gfx_group {
    nhal_gfx_group_pool* pool;
    nhal_gfx_layout layout;
    d_res res[NHAL_GFX_MAX_BINDINGS];
};

struct nhal_gfx_pipeline {
    d_pipeline_kind kind;
    ID3D12PipelineState* pso;
    ID3D12RootSignature* root;
    nhal_gfx_pass_shape shape;
    nhal_gfx_pipeline_layout pl;
    D3D_PRIMITIVE_TOPOLOGY topology;
    uint32_t strides[NHAL_GFX_MAX_VERTEX_BUFFERS];
    uint8_t buffer_param[NHAL_GFX_MAX_BINDINGS]; /* Root-Parameter je Puffer-Slot */
    int8_t tex_table[NHAL_GFX_MAX_GROUPS], smp_table[NHAL_GFX_MAX_GROUPS];
    int8_t const_param;
};

struct nhal_gfx_query_set {
    ID3D12QueryHeap* heap;
    nhal_gfx_query_set_desc desc;
};

/* Für gfx.mesh_shader: gemeinsame Teile aus device.c. */

/* Wie D3D12_RT_FORMAT_ARRAY, das nur der C++-Helfer d3dx12.h kennt. */
typedef struct nhal_d3d_rt_formats {
    DXGI_FORMAT RTFormats[8];
    UINT NumRenderTargets;
} nhal_d3d_rt_formats;

typedef struct nhal_d3d_gfx_state {
    D3D12_BLEND_DESC blend;
    D3D12_RASTERIZER_DESC raster;
    D3D12_DEPTH_STENCIL_DESC depth;
    nhal_d3d_rt_formats formats;
    DXGI_FORMAT dsv;
} nhal_d3d_gfx_state;

void nhal_d3d_fill_gfx_state(nhal_d3d_gfx_state* g, uint32_t color_count, const nhal_gfx_color_target* colors,
                             nhal_gfx_format depth, bool test, bool write, nhal_gfx_compare cmp, nhal_gfx_cull cull,
                             nhal_gfx_front_face front);
/* NHAL_OK, wenn Gerät, Shader-Modell 6.5, MeshShaderTier und DXC da sind; sonst der Grund. */
nhal_status nhal_d3d_mesh_caps(void);
/* stage: 0 = Amplification (Object), 1 = Mesh, 2 = Pixel. blob mit nhal_d3d_release_blob freigeben. */
nhal_status nhal_d3d_compile_dxc(const nhal_gfx_shader* sh, const char* entry, int stage, const uint32_t threads[3],
                                 void** blob, D3D12_SHADER_BYTECODE* code);
void nhal_d3d_release_blob(void* blob);
/* gfx.atomics64: NHAL_OK, wenn Shader-Modell 6.6 und DXC da sind; danach
 * übersetzt gfx.device Compute-Shader mit DXC (cs_6_6). */
nhal_status nhal_d3d_enable_sm66_compute(void);
void nhal_d3d_disable_sm66_compute(void);
ID3D12Device* nhal_d3d_device(void);
void* nhal_d3d_alloc(size_t size);
void nhal_d3d_free(void* p, size_t size);
void nhal_d3d_push_error(const char* msg);
void nhal_d3d_free_pipeline(nhal_gfx_pipeline* p);
nhal_status nhal_d3d_make_root(nhal_gfx_pipeline* p);
void nhal_d3d_layouts_of(const nhal_gfx_group_layout* const in[NHAL_GFX_MAX_GROUPS], const nhal_gfx_layout* out[NHAL_GFX_MAX_GROUPS]);
void nhal_d3d_record(nhal_gfx_pass* p, nhal_status s);
/* Prüft und bindet alles für einen Mesh-Draw; NULL bei Fehler (steht in der Liste). */
ID3D12GraphicsCommandList* nhal_d3d_ready_mesh(nhal_gfx_pass* p);

/* Für gfx.raytracing. */
nhal_status nhal_d3d_ray_caps(void);
/* Puffer im Gerätespeicher mit UAV-Zugriff in einem festen Zustand (nicht verfolgt), z. B. für BLAS/TLAS. */
nhal_status nhal_d3d_fixed_buffer(uint64_t size, D3D12_RESOURCE_STATES state, ID3D12Resource** out);
/* Hilfspuffer (verfolgt) für die Dauer einer Befehlsliste: host = CPU-sichtbar, sonst UAV. */
nhal_gfx_buffer* nhal_d3d_temp_buffer(uint64_t size, bool host);
void nhal_d3d_drop_buffer(nhal_gfx_buffer* b);
void nhal_d3d_drop_resource(ID3D12Resource* r);
/* Befehlsliste außerhalb eines Passes, sonst NULL mit Fehler in der Liste. */
ID3D12GraphicsCommandList* nhal_d3d_outside_pass(nhal_gfx_commands* c, const char* what);
void nhal_d3d_record_commands(nhal_gfx_commands* c, nhal_status s);
void nhal_d3d_use(nhal_gfx_commands* c, nhal_gfx_buffer* b, D3D12_RESOURCE_STATES state);
void nhal_d3d_uav_barrier(nhal_gfx_commands* c);
/* pass_set_tlas: Slot als Beschleunigungsstruktur setzen. */
void nhal_d3d_set_accel(nhal_gfx_pass* p, uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS va);

#endif /* NHAL_BACKEND_WINDOWS_GFX_D3D12_H */
