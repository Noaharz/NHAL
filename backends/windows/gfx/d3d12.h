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

typedef enum d_pipeline_kind { D_RENDER = 1, D_COMPUTE } d_pipeline_kind;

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
    d_track t;
    uint32_t width, height;
    nhal_gfx_format format;
    DXGI_FORMAT dxgi; /* Format der Sichten (RTV/SRV/UAV) */
    uint32_t usage, samples;
    uint32_t srv, uav, rtv, dsv; /* Indizes in den CPU-Heaps, D_NO_DESC = keiner */
    bool swapchain;
};

struct nhal_gfx_sampler {
    uint32_t cpu;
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
} d_res;

struct nhal_gfx_group {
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

#endif /* NHAL_BACKEND_WINDOWS_GFX_D3D12_H */
