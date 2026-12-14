/*
 * gfx.device – Direct3D 12 (Windows; Grundsätze in windows/gfx/d3d12.h).
 *
 * Gerät: erste Hardware-GPU mit Feature-Level 11.0, sonst WARP (Software).
 * NHAL_D3D12_WARP=1 erzwingt WARP, NHAL_D3D12_DEBUG=1 schaltet die
 * Debug-Schicht ein (falls installiert); ihre Fehler landen in take_error().
 *
 * HLSL (Shader-Modell 5.1, übersetzt mit d3dcompiler_47 zur Laufzeit):
 *   Ein Quelltext mit mehreren Einstiegspunkten. NHAL setzt je Stufe
 *   NHAL_STAGE_VERTEX/FRAGMENT/COMPUTE und NHAL_ENTRY_<entry>; Compute
 *   bekommt NHAL_WORKGROUP_SIZE ("x, y, z") für [numthreads(...)].
 *   Register = Slot, space = Gruppe:
 *     Uniform-Puffer      cbuffer          register(b<slot>, space<g>)
 *     Storage lesen       StructuredBuffer register(t<slot>, space<g>)
 *     Storage schreiben   RWStructuredBuffer / RWByteAddressBuffer register(u<slot>, …)
 *     Textur              Texture2D        register(t<slot>, …)
 *     Storage-Textur      RWTexture2D      register(u<slot>, …)
 *     Sampler             SamplerState     register(s<slot>, …)
 *     Push-Konstanten     cbuffer          register(b0, space3)
 *   Puffer sind Root-Deskriptoren: nur Structured- oder ByteAddress-Puffer,
 *   keine typisierten Buffer<…>.
 *   Vertex-Attribut location n hat die Semantik TEXCOORD<n>.
 *   Unterschied: SV_InstanceID zählt ab 0, auch mit first_instance
 *   (Metal, WebGPU und Vulkan zählen ab first_instance). Instanzdaten aus
 *   Vertex-Puffern mit per_instance beachten first_instance überall.
 */
#include "nhal/features/gfx/device.h"
#include "common/gfx/surface_window.h"
#include "windows/gfx/d3d12.h"

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4115) /* Warnung im SDK-Header selbst */
#endif
#include <d3dcompiler.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REC(cmds, status)          \
    do {                           \
        record((cmds), status);    \
        return;                    \
    } while (0)

#define VIEW_CHUNK 1024u
#define VIEW_CHUNKS 64u
#define SMP_CHUNK 128u
#define SMP_CHUNKS 16u
#define CPU_VIEWS 16384u
#define CPU_SAMPLERS 2048u
#define CPU_RTVS 2048u
#define CPU_DSVS 512u
#define PAGE_SIZE 65536u
#define MAX_LIST_CHUNKS 32u
#define MAX_LIST_PAGES 64u

/* ── Zustand ───────────────────────────────────────────────────────────── */

typedef struct garbage {
    uint64_t value; /* frei, sobald der Fence das erreicht hat; UINT64_MAX = nach dem nächsten Abschicken */
    IUnknown* object;
    IUnknown* object2;
    void* mem; /* NHAL-Struktur, die ein Listeneintrag noch sehen kann */
    size_t mem_size;
    uint32_t cpu_view[2], rtv, dsv, cpu_sampler;
} garbage;

typedef struct read_request {
    uint64_t value;
    nhal_gfx_buffer* staging;
    void* dst;
    uint64_t size;
    nhal_gfx_read_fn fn;
    void* user;
} read_request;

typedef struct user_serial {
    uint64_t serial, value;
} user_serial;

typedef struct d_page {
    ID3D12Resource* res;
    uint8_t* mapped;
    D3D12_GPU_VIRTUAL_ADDRESS va;
} d_page;

/* Eine Befehlsliste mit allem, was sie bis zum Ende ihrer GPU-Arbeit hält. */
typedef struct d_list {
    ID3D12CommandAllocator* allocator;
    ID3D12GraphicsCommandList* cl;
    uint64_t id;
    uint64_t value; /* Fence-Wert, ab dem sie wieder frei ist */
    d_track** touched;
    uint32_t ntouched, cap_touched;
    uint16_t view_chunks[MAX_LIST_CHUNKS];
    uint32_t nview_chunks, view_used;
    uint16_t smp_chunks[MAX_LIST_CHUNKS];
    uint32_t nsmp_chunks, smp_used;
    d_page pages[MAX_LIST_PAGES];
    uint32_t npages, page_used;
    bool heaps_set;
} d_list;

typedef struct cpu_heap {
    ID3D12DescriptorHeap* heap;
    D3D12_CPU_DESCRIPTOR_HANDLE start;
    uint32_t stride, count, next;
    uint32_t* free_list;
    uint32_t nfree;
} cpu_heap;

typedef HRESULT(WINAPI* compile_fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT,
                                     UINT, ID3DBlob**, ID3DBlob**);

static struct {
    const nhal_allocator* alloc;
    IDXGIFactory4* factory;
    IDXGIAdapter1* adapter;
    ID3D12Device* dev;
    ID3D12CommandQueue* queue;
    ID3D12Fence* fence;
    HANDLE fence_event;
    ID3D12InfoQueue* info_queue;
    uint64_t submitted;
    uint64_t user;
    user_serial* pending;
    uint32_t npending, cap_pending;
    uint64_t user_done;
    garbage* trash;
    uint32_t ntrash, cap_trash;
    read_request* reads;
    uint32_t nreads, cap_reads;
    d_list* upload;
    uint32_t open_lists;
    uint64_t next_list_id;
    d_list** free_lists;
    uint32_t nfree_lists, cap_free_lists;
    d_list** busy_lists;
    uint32_t nbusy_lists, cap_busy_lists;
    d_page* free_pages;
    uint32_t nfree_pages, cap_free_pages;
    ID3D12DescriptorHeap* gpu_views;
    ID3D12DescriptorHeap* gpu_samplers;
    D3D12_CPU_DESCRIPTOR_HANDLE gpu_views_cpu, gpu_samplers_cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_views_gpu, gpu_samplers_gpu;
    uint32_t view_stride, smp_stride;
    uint16_t free_view_chunks[VIEW_CHUNKS];
    uint32_t nfree_view_chunks;
    uint16_t free_smp_chunks[SMP_CHUNKS];
    uint32_t nfree_smp_chunks;
    cpu_heap views, samplers, rtvs, dsvs;
    ID3D12CommandSignature* sig_draw;
    ID3D12CommandSignature* sig_draw_indexed;
    ID3D12CommandSignature* sig_dispatch;
    HMODULE compiler_dll;
    compile_fn compile;
    CRITICAL_SECTION error_lock;
    bool error_lock_ready;
    nhal_gfx_error_ring errors;
    bool uma, tearing;
    uint32_t depth_resolve; /* Bits für depth_resolve_support() */
    double timestamp_period;
    char name[128];
} V;

struct nhal_gfx_pass;

typedef enum d_pass_kind { D_PASS_NONE = 0, D_PASS_RENDER, D_PASS_COMPUTE } d_pass_kind;

typedef struct d_vb {
    nhal_gfx_buffer* buffer;
    uint64_t offset;
} d_vb;

struct nhal_gfx_pass {
    nhal_gfx_commands* owner;
    d_pass_kind kind;
    nhal_gfx_pipeline* pipeline;
    nhal_gfx_slot slots[NHAL_GFX_MAX_BINDINGS];
    d_res res[NHAL_GFX_MAX_BINDINGS];
    nhal_gfx_group* groups[NHAL_GFX_MAX_GROUPS];
    uint8_t constants[NHAL_GFX_MAX_CONSTANTS];
    uint32_t constants_size;
    bool dirty;
    d_vb vbs[NHAL_GFX_MAX_VERTEX_BUFFERS];
    bool vbs_dirty;
    nhal_gfx_buffer* index;
    bool has_index;
    nhal_gfx_pass_shape shape;
    uint32_t width, height;
    nhal_gfx_texture* colors[NHAL_GFX_MAX_COLOR_TARGETS];
    nhal_gfx_texture* resolves[NHAL_GFX_MAX_COLOR_TARGETS];
    uint32_t color_count;
    nhal_gfx_texture* depth;
    nhal_gfx_texture* depth_resolve;
    nhal_gfx_resolve_mode depth_resolve_mode;
    nhal_gfx_query_set* occlusion;
    uint32_t occlusion_index;
    bool occlusion_open;
    nhal_gfx_query_set* ts_set;
    uint32_t ts_end;
    bool manual_barriers;
};

struct nhal_gfx_commands {
    d_list* L;
    nhal_status error;
    nhal_gfx_pass pass;
    nhal_gfx_fence_list fences;
};

/* ── Helfer ────────────────────────────────────────────────────────────── */

static void* zalloc(size_t size) {
    void* p = V.alloc->alloc(V.alloc->user, size, 16);
    if (p) memset(p, 0, size);
    return p;
}

static void zfree(void* p, size_t size) {
    if (p) V.alloc->free(V.alloc->user, p, size);
}

static void push_error(const char* msg) {
    if (!V.error_lock_ready) return;
    EnterCriticalSection(&V.error_lock);
    nhal_gfx_error_push(&V.errors, msg);
    LeaveCriticalSection(&V.error_lock);
}

static void push_hr(const char* what, HRESULT hr) {
    char msg[160];
    snprintf(msg, sizeof msg, "%s fehlgeschlagen (HRESULT 0x%08lx)", what, (unsigned long)hr);
    push_error(msg);
}

static void record(nhal_gfx_commands* c, nhal_status s) {
    if (c && c->error.code == NHAL_OK && s.code != NHAL_OK) c->error = s;
}

static bool grow(void** arr, uint32_t* cap, size_t elem, uint32_t need) {
    if (need <= *cap) return true;
    uint32_t n = *cap ? *cap * 2u : 16u;
    while (n < need) n *= 2u;
    void* p = zalloc((size_t)n * elem);
    if (!p) return false;
    if (*arr) {
        memcpy(p, *arr, (size_t)*cap * elem);
        zfree(*arr, (size_t)*cap * elem);
    }
    *arr = p;
    *cap = n;
    return true;
}

static void release(void* unk) {
    if (unk) IUnknown_Release((IUnknown*)unk);
}

static nhal_status not_ready(void) {
    return V.dev ? nhal_status_ok() : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein D3D12-Gerät");
}

static bool g_sm66_compute; /* gfx.atomics64: Compute-Shader mit DXC und cs_6_6 */

static DXGI_FORMAT dxgi_format(nhal_gfx_format f) {
    switch (f) {
    case NHAL_GFX_FORMAT_R8_UNORM: return DXGI_FORMAT_R8_UNORM;
    case NHAL_GFX_FORMAT_RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case NHAL_GFX_FORMAT_RGBA8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case NHAL_GFX_FORMAT_BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case NHAL_GFX_FORMAT_BGRA8_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case NHAL_GFX_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case NHAL_GFX_FORMAT_RG32_FLOAT: return DXGI_FORMAT_R32G32_FLOAT;
    case NHAL_GFX_FORMAT_RGBA16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case NHAL_GFX_FORMAT_RGBA32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case NHAL_GFX_FORMAT_DEPTH32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
    case NHAL_GFX_FORMAT_DEPTH16_UNORM: return DXGI_FORMAT_D16_UNORM;
    case NHAL_GFX_FORMAT_DEPTH24_STENCIL8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case NHAL_GFX_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
    case NHAL_GFX_FORMAT_RG16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
    case NHAL_GFX_FORMAT_RGBA16_UNORM: return DXGI_FORMAT_R16G16B16A16_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

/* Format der Ressource: typlos, wo Views ein anderes Format brauchen (Tiefe lesen, sRGB). */
static DXGI_FORMAT resource_format(nhal_gfx_format f) {
    switch (f) {
    case NHAL_GFX_FORMAT_RGBA8_UNORM:
    case NHAL_GFX_FORMAT_RGBA8_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case NHAL_GFX_FORMAT_BGRA8_UNORM:
    case NHAL_GFX_FORMAT_BGRA8_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case NHAL_GFX_FORMAT_DEPTH32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
    case NHAL_GFX_FORMAT_DEPTH16_UNORM: return DXGI_FORMAT_R16_TYPELESS;
    case NHAL_GFX_FORMAT_DEPTH24_STENCIL8: return DXGI_FORMAT_R24G8_TYPELESS;
    default: return dxgi_format(f);
    }
}

/* Format, unter dem der Shader eine Tiefentextur liest. */
static DXGI_FORMAT depth_read_format(nhal_gfx_format f) {
    switch (f) {
    case NHAL_GFX_FORMAT_DEPTH16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case NHAL_GFX_FORMAT_DEPTH24_STENCIL8: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    default: return DXGI_FORMAT_R32_FLOAT;
    }
}

/* Index der ersten Stufe der View in der Ressource. */
static UINT subresource(const nhal_gfx_texture* t) { return t->sub.base_mip + t->sub.base_layer * t->sub.mips; }

static uint64_t completed_value(void) { return V.fence ? ID3D12Fence_GetCompletedValue(V.fence) : 0; }

static void wait_value(uint64_t value) {
    if (completed_value() >= value) return;
    ID3D12Fence_SetEventOnCompletion(V.fence, value, V.fence_event);
    WaitForSingleObject(V.fence_event, INFINITE);
}

static void wait_idle(void) { wait_value(V.submitted); }

/* ── CPU-Deskriptoren ──────────────────────────────────────────────────── */

static bool cpu_heap_init(cpu_heap* h, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count) {
    D3D12_DESCRIPTOR_HEAP_DESC d = { type, count, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    if (FAILED(ID3D12Device_CreateDescriptorHeap(V.dev, &d, &IID_ID3D12DescriptorHeap, (void**)&h->heap))) return false;
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(h->heap, &h->start);
    h->stride = ID3D12Device_GetDescriptorHandleIncrementSize(V.dev, type);
    h->count = count;
    h->free_list = (uint32_t*)zalloc((size_t)count * sizeof(uint32_t));
    return h->free_list != NULL;
}

static void cpu_heap_free_all(cpu_heap* h) {
    release(h->heap);
    zfree(h->free_list, (size_t)h->count * sizeof(uint32_t));
    memset(h, 0, sizeof *h);
}

static uint32_t cpu_take(cpu_heap* h) {
    if (h->nfree) return h->free_list[--h->nfree];
    if (h->next < h->count) return h->next++;
    return D_NO_DESC;
}

static void cpu_give(cpu_heap* h, uint32_t i) {
    if (i != D_NO_DESC && h->nfree < h->count) h->free_list[h->nfree++] = i;
}

static D3D12_CPU_DESCRIPTOR_HANDLE cpu_at(const cpu_heap* h, uint32_t i) {
    D3D12_CPU_DESCRIPTOR_HANDLE c = h->start;
    c.ptr += (SIZE_T)i * h->stride;
    return c;
}

/* ── Müll ──────────────────────────────────────────────────────────────── */

static void destroy_garbage(const garbage* g) {
    release(g->object);
    release(g->object2);
    cpu_give(&V.views, g->cpu_view[0]);
    cpu_give(&V.views, g->cpu_view[1]);
    cpu_give(&V.rtvs, g->rtv);
    cpu_give(&V.dsvs, g->dsv);
    cpu_give(&V.samplers, g->cpu_sampler);
    zfree(g->mem, g->mem_size);
}

static garbage empty_garbage(void) {
    garbage g;
    memset(&g, 0, sizeof g);
    g.cpu_view[0] = g.cpu_view[1] = g.rtv = g.dsv = g.cpu_sampler = D_NO_DESC;
    return g;
}

/* Erst freigeben, wenn alles Abgeschickte (und noch Aufgezeichnete) fertig ist. */
static void trash(garbage g) {
    const bool recording = V.open_lists || V.upload;
    g.value = recording ? UINT64_MAX : V.submitted;
    if (!recording && g.value <= completed_value()) {
        destroy_garbage(&g);
        return;
    }
    if (!grow((void**)&V.trash, &V.cap_trash, sizeof(garbage), V.ntrash + 1u)) {
        if (!recording) {
            wait_idle(); /* kein Speicher für die Liste: lieber warten als zu früh freigeben */
            destroy_garbage(&g);
        } /* sonst bleibt es liegen – besser ein Leck als ein Absturz */
        return;
    }
    V.trash[V.ntrash++] = g;
}

static void collect_garbage(void) {
    const uint64_t done = completed_value();
    uint32_t keep = 0;
    for (uint32_t i = 0; i < V.ntrash; ++i) {
        if (V.trash[i].value <= done) {
            destroy_garbage(&V.trash[i]);
        } else {
            V.trash[keep++] = V.trash[i];
        }
    }
    V.ntrash = keep;
}

static void stamp_garbage(void) {
    if (V.open_lists || V.upload) return;
    for (uint32_t i = 0; i < V.ntrash; ++i) {
        if (V.trash[i].value == UINT64_MAX) V.trash[i].value = V.submitted;
    }
}

/* ── Listen, Seiten, Deskriptor-Blöcke ─────────────────────────────────── */

static void give_back(d_list* L) {
    for (uint32_t i = 0; i < L->nview_chunks; ++i) V.free_view_chunks[V.nfree_view_chunks++] = L->view_chunks[i];
    for (uint32_t i = 0; i < L->nsmp_chunks; ++i) V.free_smp_chunks[V.nfree_smp_chunks++] = L->smp_chunks[i];
    for (uint32_t i = 0; i < L->npages; ++i) {
        if (grow((void**)&V.free_pages, &V.cap_free_pages, sizeof(d_page), V.nfree_pages + 1u)) {
            V.free_pages[V.nfree_pages++] = L->pages[i];
        } else {
            release(L->pages[i].res);
        }
    }
    L->nview_chunks = L->nsmp_chunks = L->npages = 0;
    L->view_used = L->smp_used = L->page_used = 0;
    L->ntouched = 0;
}

/* Fertige Listen zurück in den Vorrat. */
static void collect_lists(void) {
    const uint64_t done = completed_value();
    uint32_t keep = 0;
    for (uint32_t i = 0; i < V.nbusy_lists; ++i) {
        d_list* L = V.busy_lists[i];
        if (L->value <= done && grow((void**)&V.free_lists, &V.cap_free_lists, sizeof(d_list*), V.nfree_lists + 1u)) {
            give_back(L);
            V.free_lists[V.nfree_lists++] = L;
        } else {
            V.busy_lists[keep++] = L;
        }
    }
    V.nbusy_lists = keep;
}

/* Wartet auf die älteste laufende Liste (wenn Deskriptoren knapp werden). */
static bool wait_oldest_list(void) {
    if (!V.nbusy_lists) return false;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < V.nbusy_lists; ++i) {
        if (V.busy_lists[i]->value < oldest) oldest = V.busy_lists[i]->value;
    }
    wait_value(oldest);
    collect_lists();
    return true;
}

static void destroy_list(d_list* L) {
    if (!L) return;
    give_back(L);
    release(L->cl);
    release(L->allocator);
    zfree(L->touched, (size_t)L->cap_touched * sizeof(d_track*));
    zfree(L, sizeof *L);
}

static void set_heaps(d_list* L) {
    ID3D12DescriptorHeap* heaps[2] = { V.gpu_views, V.gpu_samplers };
    ID3D12GraphicsCommandList_SetDescriptorHeaps(L->cl, 2, heaps);
    L->heaps_set = true;
}

static d_list* list_begin(void) {
    collect_lists();
    d_list* L = V.nfree_lists ? V.free_lists[--V.nfree_lists] : NULL;
    if (L) {
        if (FAILED(ID3D12CommandAllocator_Reset(L->allocator)) ||
            FAILED(ID3D12GraphicsCommandList_Reset(L->cl, L->allocator, NULL))) {
            destroy_list(L);
            L = NULL;
        }
    }
    if (!L) {
        L = (d_list*)zalloc(sizeof *L);
        if (!L) return NULL;
        if (FAILED(ID3D12Device_CreateCommandAllocator(V.dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                                       (void**)&L->allocator)) ||
            FAILED(ID3D12Device_CreateCommandList(V.dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, L->allocator, NULL,
                                                  &IID_ID3D12GraphicsCommandList, (void**)&L->cl))) {
            destroy_list(L);
            return NULL;
        }
    }
    L->id = ++V.next_list_id;
    L->heaps_set = false;
    set_heaps(L);
    return L;
}

/* Zustandsübergang für eine Ressource in dieser Liste. */
static void use(d_list* L, d_track* t, D3D12_RESOURCE_STATES want) {
    if (!t || !t->res) return;
    if (t->list != L->id) {
        if (!grow((void**)&L->touched, &L->cap_touched, sizeof(d_track*), L->ntouched + 1u)) return;
        L->touched[L->ntouched++] = t;
        t->list = L->id;
        t->state = D3D12_RESOURCE_STATE_COMMON;
    }
    if (t->state == want) return;
    D3D12_RESOURCE_BARRIER b;
    memset(&b, 0, sizeof b);
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t->res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = t->state;
    b.Transition.StateAfter = want;
    ID3D12GraphicsCommandList_ResourceBarrier(L->cl, 1, &b);
    t->state = want;
}

static void uav_barrier(d_list* L) {
    D3D12_RESOURCE_BARRIER b;
    memset(&b, 0, sizeof b);
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ID3D12GraphicsCommandList_ResourceBarrier(L->cl, 1, &b);
}

/* Alles zurück nach COMMON und Liste schließen. */
static bool list_close(d_list* L) {
    D3D12_RESOURCE_BARRIER bs[32];
    uint32_t n = 0;
    for (uint32_t i = 0; i < L->ntouched; ++i) {
        d_track* t = L->touched[i];
        if (t->list == L->id && t->state != D3D12_RESOURCE_STATE_COMMON) {
            memset(&bs[n], 0, sizeof bs[n]);
            bs[n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bs[n].Transition.pResource = t->res;
            bs[n].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            bs[n].Transition.StateBefore = t->state;
            bs[n].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
            if (++n == 32u) {
                ID3D12GraphicsCommandList_ResourceBarrier(L->cl, n, bs);
                n = 0;
            }
        }
        t->list = 0; /* gilt ab jetzt wieder als COMMON */
        t->state = D3D12_RESOURCE_STATE_COMMON;
    }
    if (n) ID3D12GraphicsCommandList_ResourceBarrier(L->cl, n, bs);
    uav_barrier(L);
    const HRESULT hr = ID3D12GraphicsCommandList_Close(L->cl);
    if (FAILED(hr)) push_hr("ID3D12GraphicsCommandList::Close", hr);
    return SUCCEEDED(hr);
}

/* Liste nach dem Abschicken (oder ohne Abschicken) in die Warteschlange der Wiederverwendung. */
static void list_retire(d_list* L, uint64_t value) {
    L->value = value;
    if (!grow((void**)&V.busy_lists, &V.cap_busy_lists, sizeof(d_list*), V.nbusy_lists + 1u)) {
        wait_value(value);
        destroy_list(L);
        return;
    }
    V.busy_lists[V.nbusy_lists++] = L;
}

static bool take_chunk(uint16_t* pool, uint32_t* npool, uint16_t* out) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (*npool) {
            *out = pool[--*npool];
            return true;
        }
        if (!wait_oldest_list()) break;
    }
    return false;
}

/* n Deskriptoren im sichtbaren Heap; liefert CPU- und GPU-Griff des ersten. */
static bool alloc_gpu_descriptors(d_list* L, bool sampler, uint32_t n, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                                  D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    const uint32_t chunk_size = sampler ? SMP_CHUNK : VIEW_CHUNK;
    if (n > chunk_size) return false;
    uint32_t* used = sampler ? &L->smp_used : &L->view_used;
    uint32_t* nchunks = sampler ? &L->nsmp_chunks : &L->nview_chunks;
    uint16_t* chunks = sampler ? L->smp_chunks : L->view_chunks;
    if (!*nchunks || *used + n > chunk_size) {
        if (*nchunks >= MAX_LIST_CHUNKS) return false;
        uint16_t c;
        if (!take_chunk(sampler ? V.free_smp_chunks : V.free_view_chunks, sampler ? &V.nfree_smp_chunks : &V.nfree_view_chunks, &c))
            return false;
        chunks[(*nchunks)++] = c;
        *used = 0;
    }
    const uint32_t index = (uint32_t)chunks[*nchunks - 1u] * chunk_size + *used;
    *used += n;
    const uint32_t stride = sampler ? V.smp_stride : V.view_stride;
    *cpu = sampler ? V.gpu_samplers_cpu : V.gpu_views_cpu;
    *gpu = sampler ? V.gpu_samplers_gpu : V.gpu_views_gpu;
    cpu->ptr += (SIZE_T)index * stride;
    gpu->ptr += (UINT64)index * stride;
    return true;
}

static nhal_status make_buffer_res(uint64_t size, bool host, bool uav, nhal_gfx_buffer* b);

/* 256 Bytes aus einer Upload-Seite der Liste (Push-Konstanten). */
static bool alloc_upload(d_list* L, uint32_t size, void** cpu, D3D12_GPU_VIRTUAL_ADDRESS* va) {
    const uint32_t need = (size + 255u) & ~255u;
    if (!L->npages || L->page_used + need > PAGE_SIZE) {
        if (L->npages >= MAX_LIST_PAGES) return false;
        d_page pg;
        if (V.nfree_pages) {
            pg = V.free_pages[--V.nfree_pages];
        } else {
            nhal_gfx_buffer tmp;
            memset(&tmp, 0, sizeof tmp);
            if (make_buffer_res(PAGE_SIZE, true, false, &tmp).code || !tmp.mapped) return false;
            pg.res = tmp.t.res;
            pg.mapped = (uint8_t*)tmp.mapped;
            pg.va = tmp.va;
        }
        L->pages[L->npages++] = pg;
        L->page_used = 0;
    }
    d_page* pg = &L->pages[L->npages - 1u];
    *cpu = pg->mapped + L->page_used;
    *va = pg->va + L->page_used;
    L->page_used += need;
    return true;
}

/* ── Abschicken ────────────────────────────────────────────────────────── */

/* Schickt bis zu zwei geschlossene Listen ab und erhöht den Fence. */
static bool submit(d_list* a, d_list* b) {
    ID3D12CommandList* lists[2];
    UINT n = 0;
    if (a) lists[n++] = (ID3D12CommandList*)a->cl;
    if (b) lists[n++] = (ID3D12CommandList*)b->cl;
    if (n) ID3D12CommandQueue_ExecuteCommandLists(V.queue, n, lists);
    const HRESULT hr = ID3D12CommandQueue_Signal(V.queue, V.fence, V.submitted + 1u);
    if (FAILED(hr)) {
        push_hr("ID3D12CommandQueue::Signal", hr);
        return false;
    }
    ++V.submitted;
    if (a) list_retire(a, V.submitted);
    if (b) list_retire(b, V.submitted);
    return true;
}

static d_list* upload_list(void) {
    if (!V.upload) V.upload = list_begin();
    return V.upload;
}

/* Geschlossene Upload-Liste zum Mitschicken oder NULL. */
static d_list* take_upload(void) {
    d_list* L = V.upload;
    if (!L) return NULL;
    V.upload = NULL;
    if (!list_close(L)) {
        list_retire(L, V.submitted);
        return NULL;
    }
    return L;
}

static void flush_uploads(void) {
    d_list* up = take_upload();
    if (up) submit(up, NULL);
}

/* ── Puffer-Grundlagen ─────────────────────────────────────────────────── */

static D3D12_RESOURCE_DESC buffer_desc(uint64_t size, bool uav) {
    D3D12_RESOURCE_DESC d;
    memset(&d, 0, sizeof d);
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size ? size : 4u;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    return d;
}

/* host: CPU-sichtbarer Speicher (Custom-Heap, Write-Back, L0) – darf jeden Zustand
 * annehmen, also auch UAV und Kopierziel. Frisch angelegte Ressourcen sind genullt. */
static nhal_status make_buffer_res(uint64_t size, bool host, bool uav, nhal_gfx_buffer* b) {
    D3D12_HEAP_PROPERTIES hp;
    memset(&hp, 0, sizeof hp);
    if (host) {
        hp.Type = D3D12_HEAP_TYPE_CUSTOM;
        hp.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
        hp.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    } else {
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    }
    const D3D12_RESOURCE_DESC d = buffer_desc(size, uav);
    const HRESULT hr = ID3D12Device_CreateCommittedResource(V.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON,
                                                            NULL, &IID_ID3D12Resource, (void**)&b->t.res);
    if (FAILED(hr)) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "CreateCommittedResource (Puffer) fehlgeschlagen");
    if (host) {
        const D3D12_RANGE none = { 0, 0 };
        if (FAILED(ID3D12Resource_Map(b->t.res, 0, &none, &b->mapped))) b->mapped = NULL;
    }
    b->va = ID3D12Resource_GetGPUVirtualAddress(b->t.res);
    b->size = size;
    return nhal_status_ok();
}

static void drop_buffer(nhal_gfx_buffer* b) {
    garbage g = empty_garbage();
    g.object = (IUnknown*)b->t.res;
    g.mem = b;
    g.mem_size = sizeof *b;
    trash(g);
}

static nhal_gfx_buffer* staging_with(const void* data, uint64_t size) {
    nhal_gfx_buffer* s = (nhal_gfx_buffer*)zalloc(sizeof *s);
    if (!s) return NULL;
    if (make_buffer_res(size, true, false, s).code || !s->mapped) {
        release(s->t.res);
        zfree(s, sizeof *s);
        return NULL;
    }
    if (data) memcpy(s->mapped, data, (size_t)size);
    return s;
}

/* ── Gerät: Bereitschaft, Info, Fehler, poll ───────────────────────────── */

static nhal_status gfx_ready(void) { return not_ready(); }

static void drain_info_queue(void) {
    if (!V.info_queue) return;
    const UINT64 n = ID3D12InfoQueue_GetNumStoredMessages(V.info_queue);
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T len = 0;
        ID3D12InfoQueue_GetMessage(V.info_queue, i, NULL, &len);
        if (!len || len > 8192) continue;
        D3D12_MESSAGE* m = (D3D12_MESSAGE*)zalloc(len);
        if (!m) continue;
        if (SUCCEEDED(ID3D12InfoQueue_GetMessage(V.info_queue, i, m, &len)) &&
            (m->Severity == D3D12_MESSAGE_SEVERITY_ERROR || m->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION))
            push_error(m->pDescription);
        zfree(m, len);
    }
    ID3D12InfoQueue_ClearStoredMessages(V.info_queue);
}

static void advance_user(void) {
    const uint64_t done = completed_value();
    uint32_t i = 0;
    while (i < V.npending && V.pending[i].value <= done) V.user_done = V.pending[i++].serial;
    if (i) {
        memmove(V.pending, V.pending + i, (size_t)(V.npending - i) * sizeof(user_serial));
        V.npending -= i;
    }
}

static void gfx_poll(void) {
    if (!V.dev) return;
    flush_uploads();
    stamp_garbage();
    const uint64_t done = completed_value();
    uint32_t i = 0;
    while (i < V.nreads) {
        if (V.reads[i].value > done) {
            ++i;
            continue;
        }
        const read_request r = V.reads[i];
        memmove(&V.reads[i], &V.reads[i + 1], (size_t)(V.nreads - i - 1u) * sizeof(read_request));
        --V.nreads;
        memcpy(r.dst, r.staging->mapped, (size_t)r.size);
        drop_buffer(r.staging);
        r.fn(r.user, nhal_status_ok());
    }
    advance_user();
    collect_lists();
    collect_garbage();
    drain_info_queue();
}

static void gfx_info(nhal_gfx_info* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->backend = "d3d12";
    out->shader_language = NHAL_GFX_SHADER_HLSL;
    if (!V.dev) return;
    memcpy(out->device_name, V.name, sizeof out->device_name);
    out->device_name[sizeof out->device_name - 1u] = '\0';
    out->unified_memory = V.uma;
    out->persistent_mapping = true;
    out->blocking_wait = true;
    out->timestamp_queries = V.timestamp_period > 0.0;
    out->indirect_first_instance = true;
    out->timestamp_period = V.timestamp_period;
    out->max_texture_size = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    out->max_buffer_size = 1ull << 31;
    out->max_color_targets = NHAL_GFX_MAX_COLOR_TARGETS; /* D3D12: 8 */
    out->max_color_bytes_per_sample = NHAL_GFX_MAX_COLOR_TARGETS * 16u;
    out->max_sampled_textures_per_stage = NHAL_GFX_MAX_BINDINGS; /* Tabellen, Stufe 1 erlaubt 128 */
    out->max_samplers_per_stage = NHAL_GFX_MAX_SAMPLER_SLOTS;
    out->max_storage_buffers_per_stage = NHAL_GFX_MAX_BUFFER_SLOTS; /* Root-Deskriptoren, zusammen höchstens 64 DWORDs */
    out->max_uniform_buffers_per_stage = NHAL_GFX_MAX_BUFFER_SLOTS;
}

static uint32_t format_support(nhal_gfx_format f) {
    if (!V.dev || !nhal_gfx_format_bytes(f)) return 0;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT fs;
    memset(&fs, 0, sizeof fs);
    fs.Format = dxgi_format(f);
    if (FAILED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs))) return 0;
    const UINT x = (UINT)fs.Support1;
    uint32_t r = 0;
    if (x & (D3D12_FORMAT_SUPPORT1_SHADER_LOAD | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) || nhal_gfx_is_depth(f))
        r |= NHAL_GFX_FORMAT_SUPPORT_SAMPLED; /* Tiefe liest NHAL über ein Farbformat */
    if ((x & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) && !nhal_gfx_is_depth(f)) r |= NHAL_GFX_FORMAT_SUPPORT_FILTER;
    if (x & (D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL))
        r |= NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET;
    if (x & D3D12_FORMAT_SUPPORT1_BLENDABLE) r |= NHAL_GFX_FORMAT_SUPPORT_BLEND;
    if ((x & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) && nhal_gfx_is_storage_format(f))
        r |= NHAL_GFX_FORMAT_SUPPORT_STORAGE;
    return r;
}

static bool gfx_take_error(char* buf, size_t cap) {
    drain_info_queue();
    EnterCriticalSection(&V.error_lock);
    const bool any = nhal_gfx_error_take(&V.errors, buf, cap);
    LeaveCriticalSection(&V.error_lock);
    return any;
}

/* ── Puffer ────────────────────────────────────────────────────────────── */

static nhal_status buffer_create(const nhal_gfx_buffer_desc* d, const void* initial, nhal_gfx_buffer** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_check_buffer_desc(d)).code) return s;
    if (d->size > (1ull << 31)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer größer als info().max_buffer_size");
    const bool host = (d->usage & NHAL_GFX_BUFFER_HOST_VISIBLE) != 0;
    nhal_gfx_buffer* b = (nhal_gfx_buffer*)zalloc(sizeof *b);
    if (!b) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Puffer");
    if ((s = make_buffer_res(d->size, host, (d->usage & NHAL_GFX_BUFFER_STORAGE) != 0, b)).code) {
        zfree(b, sizeof *b);
        return s;
    }
    b->usage = d->usage;
    if (initial) {
        if (host && b->mapped) {
            memcpy(b->mapped, initial, (size_t)d->size);
        } else {
            nhal_gfx_buffer* st = staging_with(initial, d->size);
            d_list* L = st ? upload_list() : NULL;
            if (!L) {
                if (st) drop_buffer(st);
                drop_buffer(b);
                return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Startdaten");
            }
            use(L, &st->t, D3D12_RESOURCE_STATE_GENERIC_READ);
            use(L, &b->t, D3D12_RESOURCE_STATE_COPY_DEST);
            ID3D12GraphicsCommandList_CopyBufferRegion(L->cl, b->t.res, 0, st->t.res, 0, d->size);
            drop_buffer(st);
        }
    }
    *out = b;
    return nhal_status_ok();
}

static void buffer_destroy(nhal_gfx_buffer* b) {
    if (b) drop_buffer(b);
}

static nhal_status buffer_write(nhal_gfx_buffer* b, uint64_t offset, const void* data, uint64_t size) {
    if (!b || !data) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer oder Daten fehlen");
    if (!(b->usage & NHAL_GFX_BUFFER_COPY_DST)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "buffer_write braucht Usage COPY_DST");
    nhal_status s = nhal_gfx_check_range(b->size, offset, size);
    if (s.code) return s;
    nhal_gfx_buffer* st = staging_with(data, size);
    d_list* L = st ? upload_list() : NULL;
    if (!L) {
        if (st) drop_buffer(st);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Upload");
    }
    use(L, &st->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    use(L, &b->t, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(L->cl, b->t.res, offset, st->t.res, 0, size);
    drop_buffer(st);
    return nhal_status_ok();
}

static nhal_status buffer_read(nhal_gfx_buffer* b, uint64_t offset, uint64_t size, void* dst, nhal_gfx_read_fn fn,
                               void* user) {
    if (!b || !dst || !fn) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer, Ziel oder Rückruf fehlt");
    if (!(b->usage & NHAL_GFX_BUFFER_COPY_SRC)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "buffer_read braucht Usage COPY_SRC");
    nhal_status s = nhal_gfx_check_range(b->size, offset, size);
    if (s.code) return s;
    if (!grow((void**)&V.reads, &V.cap_reads, sizeof(read_request), V.nreads + 1u))
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Lesevorgang");
    nhal_gfx_buffer* st = staging_with(NULL, size);
    if (!st) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Lesepuffer");
    d_list* up = take_upload();
    d_list* L = list_begin();
    if (!L) {
        if (up) submit(up, NULL);
        drop_buffer(st);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Befehlsliste für das Lesen fehlt");
    }
    use(L, &b->t, D3D12_RESOURCE_STATE_COPY_SOURCE);
    use(L, &st->t, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(L->cl, st->t.res, 0, b->t.res, offset, size);
    list_close(L);
    if (!submit(up, L)) {
        drop_buffer(st);
        return nhal_status_error(NHAL_ERR_IO, "Lesen ließ sich nicht abschicken (Details: take_error)");
    }
    stamp_garbage();
    V.reads[V.nreads++] = (read_request){ V.submitted, st, dst, size, fn, user };
    return nhal_status_ok();
}

static void* buffer_mapped(nhal_gfx_buffer* b) {
    return (b && (b->usage & NHAL_GFX_BUFFER_HOST_VISIBLE)) ? b->mapped : NULL;
}

/* ── Texturen, Sampler ─────────────────────────────────────────────────── */

/* Sichten für den Ausschnitt t->sub. Eine 2D-View auf einen Layer einer
 * Array-Textur wird als Texture2DArray mit einem Layer angelegt (D3D12 kennt
 * für TEXTURE2D keinen Layer). */
static void make_views(nhal_gfx_texture* t) {
    t->srv = t->uav = t->rtv = t->dsv = D_NO_DESC;
    const nhal_gfx_sub* s = &t->sub;
    const bool depth = nhal_gfx_is_depth(t->format);
    const bool arrayed = s->layers > 1u;
    const bool single = s->mip_count == 1u && s->layer_count == 1u;
    if (t->usage & NHAL_GFX_TEXTURE_SAMPLED) {
        t->srv = cpu_take(&V.views);
        if (t->srv != D_NO_DESC) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d;
            memset(&d, 0, sizeof d);
            d.Format = depth ? depth_read_format(t->format) : t->dxgi;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (s->view_dim == NHAL_GFX_DIM_CUBE) {
                d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
                d.TextureCube.MostDetailedMip = s->base_mip;
                d.TextureCube.MipLevels = s->mip_count;
            } else if (!arrayed) {
                d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                d.Texture2D.MostDetailedMip = s->base_mip;
                d.Texture2D.MipLevels = s->mip_count;
            } else {
                d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                d.Texture2DArray.MostDetailedMip = s->base_mip;
                d.Texture2DArray.MipLevels = s->mip_count;
                d.Texture2DArray.FirstArraySlice = s->base_layer;
                d.Texture2DArray.ArraySize = s->layer_count;
            }
            ID3D12Device_CreateShaderResourceView(V.dev, t->t.res, &d, cpu_at(&V.views, t->srv));
        }
    }
    if ((t->usage & NHAL_GFX_TEXTURE_STORAGE) && s->mip_count == 1u) {
        t->uav = cpu_take(&V.views);
        if (t->uav != D_NO_DESC) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d;
            memset(&d, 0, sizeof d);
            d.Format = t->dxgi;
            if (!arrayed) {
                d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                d.Texture2D.MipSlice = s->base_mip;
            } else {
                d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                d.Texture2DArray.MipSlice = s->base_mip;
                d.Texture2DArray.FirstArraySlice = s->base_layer;
                d.Texture2DArray.ArraySize = s->layer_count;
            }
            ID3D12Device_CreateUnorderedAccessView(V.dev, t->t.res, NULL, &d, cpu_at(&V.views, t->uav));
        }
    }
    if ((t->usage & NHAL_GFX_TEXTURE_RENDER_TARGET) && single) {
        if (depth) {
            t->dsv = cpu_take(&V.dsvs);
            if (t->dsv != D_NO_DESC) {
                D3D12_DEPTH_STENCIL_VIEW_DESC d;
                memset(&d, 0, sizeof d);
                d.Format = dxgi_format(t->format);
                if (t->samples > 1u) {
                    d.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
                } else if (!arrayed) {
                    d.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
                    d.Texture2D.MipSlice = s->base_mip;
                } else {
                    d.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                    d.Texture2DArray.MipSlice = s->base_mip;
                    d.Texture2DArray.FirstArraySlice = s->base_layer;
                    d.Texture2DArray.ArraySize = 1;
                }
                ID3D12Device_CreateDepthStencilView(V.dev, t->t.res, &d, cpu_at(&V.dsvs, t->dsv));
            }
        } else {
            t->rtv = cpu_take(&V.rtvs);
            if (t->rtv != D_NO_DESC) {
                D3D12_RENDER_TARGET_VIEW_DESC d;
                memset(&d, 0, sizeof d);
                d.Format = t->dxgi;
                if (t->samples > 1u) {
                    d.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
                } else if (!arrayed) {
                    d.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
                    d.Texture2D.MipSlice = s->base_mip;
                } else {
                    d.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
                    d.Texture2DArray.MipSlice = s->base_mip;
                    d.Texture2DArray.FirstArraySlice = s->base_layer;
                    d.Texture2DArray.ArraySize = 1;
                }
                ID3D12Device_CreateRenderTargetView(V.dev, t->t.res, &d, cpu_at(&V.rtvs, t->rtv));
            }
        }
    }
}

static nhal_status texture_create(const nhal_gfx_texture_desc* d, nhal_gfx_texture** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_check_texture_desc(d, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)).code) return s;
    const bool depth = nhal_gfx_is_depth(d->format);
    const uint32_t samples = nhal_gfx_samples(d->sample_count);
    const nhal_gfx_sub sub = nhal_gfx_sub_of(d);
    D3D12_RESOURCE_DESC rd;
    memset(&rd, 0, sizeof rd);
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = d->width;
    rd.Height = d->height;
    rd.DepthOrArraySize = (UINT16)sub.layers;
    rd.MipLevels = (UINT16)sub.mips;
    rd.Format = resource_format(d->format);
    rd.SampleDesc.Count = samples;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (d->usage & NHAL_GFX_TEXTURE_STORAGE) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (d->usage & NHAL_GFX_TEXTURE_RENDER_TARGET)
        rd.Flags |= depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    nhal_gfx_texture* t = (nhal_gfx_texture*)zalloc(sizeof *t);
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Textur");
    D3D12_HEAP_PROPERTIES hp;
    memset(&hp, 0, sizeof hp);
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    const HRESULT hr = ID3D12Device_CreateCommittedResource(V.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
                                                            NULL, &IID_ID3D12Resource, (void**)&t->t.res);
    if (FAILED(hr)) {
        zfree(t, sizeof *t);
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "D3D12 lehnt Format oder Usage dieser Textur ab");
    }
    t->tr = &t->t;
    t->sub = sub;
    t->width = d->width;
    t->height = d->height;
    t->format = d->format;
    t->dxgi = dxgi_format(d->format);
    t->usage = d->usage;
    t->samples = samples;
    make_views(t);
    *out = t;
    return nhal_status_ok();
}

static nhal_status texture_view_create(nhal_gfx_texture* t, const nhal_gfx_view_desc* d, nhal_gfx_texture** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    if (!t) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur fehlt");
    if (t->swapchain) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Keine Views von Oberflächen-Texturen");
    nhal_gfx_sub sub;
    nhal_gfx_format format;
    const nhal_status s = nhal_gfx_check_view(&t->sub, t->format, t->samples, d, &format, &sub);
    if (s.code) return s;
    nhal_gfx_texture* v = (nhal_gfx_texture*)zalloc(sizeof *v);
    if (!v) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die View");
    v->t.res = t->t.res;
    v->tr = t->tr;
    v->sub = sub;
    v->width = nhal_gfx_mip_size(sub.width0, sub.base_mip);
    v->height = nhal_gfx_mip_size(sub.height0, sub.base_mip);
    v->format = format;
    v->dxgi = dxgi_format(format);
    v->usage = t->usage;
    v->samples = 1;
    make_views(v);
    *out = v;
    return nhal_status_ok();
}

static void texture_destroy(nhal_gfx_texture* t) {
    if (!t || t->swapchain) return;
    garbage g = empty_garbage();
    g.object = t->sub.view ? NULL : (IUnknown*)t->t.res;
    g.cpu_view[0] = t->srv;
    g.cpu_view[1] = t->uav;
    g.rtv = t->rtv;
    g.dsv = t->dsv;
    g.mem = t;
    g.mem_size = sizeof *t;
    trash(g);
}

static nhal_status texture_write_level(nhal_gfx_texture* t, uint32_t mip, uint32_t layer, const void* data, uint32_t bpr) {
    if (!t) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur fehlt");
    uint32_t w = 0, h = 0;
    const nhal_status cs = nhal_gfx_check_write_level(&t->sub, t->format, t->usage, mip, layer, data, bpr, &w, &h);
    if (cs.code) return cs;
    const uint32_t bpp = nhal_gfx_format_bytes(t->format);
    if (nhal_gfx_is_depth(t->format)) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Tiefentexturen lassen sich nicht beschreiben");
    const uint32_t pitch = (w * bpp + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
    nhal_gfx_buffer* st = staging_with(NULL, (uint64_t)pitch * h);
    d_list* L = st ? upload_list() : NULL;
    if (!L) {
        if (st) drop_buffer(st);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Upload");
    }
    for (uint32_t y = 0; y < h; ++y)
        memcpy((uint8_t*)st->mapped + (size_t)y * pitch, (const uint8_t*)data + (size_t)y * bpr, (size_t)w * bpp);
    use(L, &st->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    use(L, t->tr, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst, src;
    memset(&dst, 0, sizeof dst);
    memset(&src, 0, sizeof src);
    dst.pResource = t->t.res;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = mip + layer * t->sub.mips;
    src.pResource = st->t.res;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint.Format = t->dxgi;
    src.PlacedFootprint.Footprint.Width = w;
    src.PlacedFootprint.Footprint.Height = h;
    src.PlacedFootprint.Footprint.Depth = 1;
    src.PlacedFootprint.Footprint.RowPitch = pitch;
    ID3D12GraphicsCommandList_CopyTextureRegion(L->cl, &dst, 0, 0, 0, &src, NULL);
    drop_buffer(st);
    return nhal_status_ok();
}

static nhal_status texture_write(nhal_gfx_texture* t, const void* data, uint32_t bpr) {
    return texture_write_level(t, 0, 0, data, bpr);
}

static D3D12_COMPARISON_FUNC compare_func(nhal_gfx_compare c);

static nhal_status sampler_create(const nhal_gfx_sampler_desc* d, nhal_gfx_sampler** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    nhal_gfx_sampler* sm = (nhal_gfx_sampler*)zalloc(sizeof *sm);
    if (!sm) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Sampler");
    sm->cpu = cpu_take(&V.samplers);
    if (sm->cpu == D_NO_DESC) {
        zfree(sm, sizeof *sm);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Zu viele Sampler");
    }
    if (d->compare_enable && d->compare > NHAL_GFX_COMPARE_NEVER) {
        cpu_give(&V.samplers, sm->cpu);
        zfree(sm, sizeof *sm);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Vergleich");
    }
    const uint32_t aniso = nhal_gfx_sampler_anisotropy(d);
    if (!aniso) {
        cpu_give(&V.samplers, sm->cpu);
        zfree(sm, sizeof *sm);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Anisotropie verlangt filter LINEAR und mip_filter LINEAR");
    }
    D3D12_SAMPLER_DESC sd;
    memset(&sd, 0, sizeof sd);
    /* Filter wie D3D12_ENCODE_BASIC_FILTER: min << 4 | mag << 2 | mip | Vergleich << 7 */
    const UINT lin = d->filter == NHAL_GFX_FILTER_LINEAR ? 1u : 0u;
    const UINT mip = d->mip_filter == NHAL_GFX_MIP_LINEAR ? 1u : 0u;
    sd.Filter = (D3D12_FILTER)((lin << 4) | (lin << 2) | mip | (d->compare_enable ? 0x80u : 0u));
    if (aniso > 1u) /* D3D12_FILTER_ANISOTROPIC bzw. COMPARISON_ANISOTROPIC */
        sd.Filter = d->compare_enable ? D3D12_FILTER_COMPARISON_ANISOTROPIC : D3D12_FILTER_ANISOTROPIC;
    sd.AddressU = sd.AddressV = sd.AddressW =
        d->address == NHAL_GFX_ADDRESS_REPEAT ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sd.MaxAnisotropy = aniso;
    sd.ComparisonFunc = d->compare_enable ? compare_func(d->compare) : D3D12_COMPARISON_FUNC_NEVER;
    sd.MaxLOD = d->mip_filter == NHAL_GFX_MIP_NONE ? 0.25f : D3D12_FLOAT32_MAX;
    sm->compare = d->compare_enable;
    ID3D12Device_CreateSampler(V.dev, &sd, cpu_at(&V.samplers, sm->cpu));
    *out = sm;
    return nhal_status_ok();
}

static void sampler_destroy(nhal_gfx_sampler* s) {
    if (!s) return;
    garbage g = empty_garbage();
    g.cpu_sampler = s->cpu;
    g.mem = s;
    g.mem_size = sizeof *s;
    trash(g);
}

/* ── Shader ────────────────────────────────────────────────────────────── */

static nhal_status shader_create(const nhal_gfx_shader_desc* d, nhal_gfx_shader** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if (!d->hlsl) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Shader hat kein HLSL (D3D12 braucht es)");
    if (!V.compile) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "d3dcompiler_47.dll fehlt – HLSL lässt sich nicht übersetzen");
    nhal_gfx_shader* sh = (nhal_gfx_shader*)zalloc(sizeof *sh);
    if (!sh) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Shader");
    sh->bytes = strlen(d->hlsl) + 1u;
    sh->hlsl = (char*)zalloc(sh->bytes);
    if (!sh->hlsl) {
        zfree(sh, sizeof *sh);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Quelltext");
    }
    memcpy(sh->hlsl, d->hlsl, sh->bytes);
    *out = sh;
    return nhal_status_ok();
}

static void shader_destroy(nhal_gfx_shader* s) {
    if (!s) return;
    zfree(s->hlsl, s->bytes);
    zfree(s, sizeof *s);
}

static bool valid_identifier(const char* s) {
    if (!s || !*s || strlen(s) > 64) return false;
    for (const char* p = s; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (p != s && c >= '0' && c <= '9'))) return false;
    }
    return true;
}

typedef enum d_stage { D_VS, D_PS, D_CS } d_stage;

/* Übersetzt einen Einstiegspunkt; Fehlertext über take_error. */
static nhal_status compile_stage(const nhal_gfx_shader* sh, const char* entry, d_stage stage, const uint32_t wg[3],
                                 ID3DBlob** out) {
    *out = NULL;
    if (!sh || !entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder Einstiegspunkt fehlt");
    if (!valid_identifier(entry)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Einstiegspunkt ist kein gültiger Name");
    char entry_macro[80], size[48];
    snprintf(entry_macro, sizeof entry_macro, "NHAL_ENTRY_%s", entry);
    D3D_SHADER_MACRO macros[4];
    uint32_t n = 0;
    macros[n++] = (D3D_SHADER_MACRO){ stage == D_VS ? "NHAL_STAGE_VERTEX" : stage == D_PS ? "NHAL_STAGE_FRAGMENT" : "NHAL_STAGE_COMPUTE", "1" };
    macros[n++] = (D3D_SHADER_MACRO){ entry_macro, "1" };
    if (wg) {
        snprintf(size, sizeof size, "%u, %u, %u", wg[0], wg[1], wg[2]);
        macros[n++] = (D3D_SHADER_MACRO){ "NHAL_WORKGROUP_SIZE", size };
    }
    macros[n] = (D3D_SHADER_MACRO){ NULL, NULL };
    const char* target = stage == D_VS ? "vs_5_1" : stage == D_PS ? "ps_5_1" : "cs_5_1";
    ID3DBlob* errors = NULL;
    const HRESULT hr = V.compile(sh->hlsl, sh->bytes - 1u, "nhal.hlsl", macros, NULL, entry, target,
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS, 0, out, &errors);
    if (FAILED(hr)) {
        char msg[256];
        snprintf(msg, sizeof msg, "HLSL (%s, %s): %s", entry, target,
                 errors ? (const char*)ID3D10Blob_GetBufferPointer(errors) : "unbekannter Fehler");
        push_error(msg);
        release(errors);
        release(*out);
        *out = NULL;
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "HLSL ließ sich nicht übersetzen (Details: take_error)");
    }
    release(errors);
    return nhal_status_ok();
}

/* ── Gruppen ───────────────────────────────────────────────────────────── */

static nhal_status group_layout_create(const nhal_gfx_group_layout_desc* d, nhal_gfx_group_layout** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    nhal_gfx_layout layout;
    if ((s = nhal_gfx_copy_layout(d->bindings, d->binding_count, &layout)).code) return s;
    nhal_gfx_group_layout* l = (nhal_gfx_group_layout*)zalloc(sizeof *l);
    if (!l) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für das Layout");
    l->layout = layout;
    *out = l;
    return nhal_status_ok();
}

static void group_layout_destroy(nhal_gfx_group_layout* l) { zfree(l, sizeof *l); }

static nhal_status group_create(const nhal_gfx_group_desc* d, nhal_gfx_group** out) {
    if (!out || !d || !d->layout) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc, layout oder out fehlt");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_pool_room(d->pool)).code) return s;
    const nhal_gfx_layout* l = &d->layout->layout;
    nhal_gfx_slot slots[NHAL_GFX_MAX_BINDINGS];
    d_res res[NHAL_GFX_MAX_BINDINGS];
    memset(slots, 0, sizeof slots);
    memset(res, 0, sizeof res);
    for (uint32_t i = 0; i < d->entry_count && i < NHAL_GFX_MAX_BINDINGS && d->entries; ++i) {
        const nhal_gfx_group_entry* e = &d->entries[i];
        if (e->slot >= NHAL_GFX_MAX_BINDINGS) break;
        nhal_gfx_binding_kind kind = (nhal_gfx_binding_kind)0;
        for (uint32_t k = 0; k < l->count; ++k) {
            if (l->bindings[k].slot == e->slot) kind = l->bindings[k].kind;
        }
        if (kind >= NHAL_GFX_BIND_UNIFORM_BUFFER && kind <= NHAL_GFX_BIND_READ_STORAGE_BUFFER && e->buffer) {
            if (e->offset >= e->buffer->size || (e->size && e->size > e->buffer->size - e->offset))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bindungsbereich außerhalb des Puffers");
            slots[e->slot] = nhal_gfx_slot_buffer(e->buffer->usage, e->offset);
            res[e->slot].buffer = e->buffer;
            res[e->slot].offset = e->offset;
        } else if ((kind == NHAL_GFX_BIND_SAMPLED_TEXTURE || kind == NHAL_GFX_BIND_STORAGE_TEXTURE ||
                    kind == NHAL_GFX_BIND_DEPTH_TEXTURE) && e->texture) {
            slots[e->slot] = nhal_gfx_slot_texture(e->texture->usage, e->texture->format, &e->texture->sub);
            res[e->slot].texture = e->texture;
        } else if ((kind == NHAL_GFX_BIND_SAMPLER || kind == NHAL_GFX_BIND_COMPARISON_SAMPLER) && e->sampler) {
            slots[e->slot] = nhal_gfx_slot_sampler(e->sampler->compare);
            res[e->slot].sampler = e->sampler;
        }
    }
    if ((s = nhal_gfx_check_group(l, d->entries, d->entry_count, slots)).code) return s;
    nhal_gfx_group* g = (nhal_gfx_group*)zalloc(sizeof *g);
    if (!g) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Gruppe");
    g->layout = *l;
    memcpy(g->res, res, sizeof res);
    if (d->pool) {
        g->pool = d->pool;
        nhal_gfx_pool_add(d->pool, g);
    }
    *out = g;
    return nhal_status_ok();
}

/* Gruppen halten nur Zeiger; was die GPU braucht, liegt in der Befehlsliste. */
static void free_group(nhal_gfx_group* g) { zfree(g, sizeof *g); }

static void group_destroy(nhal_gfx_group* g) {
    if (g && !g->pool) free_group(g);
}

static nhal_status group_pool_create(const nhal_gfx_group_pool_desc* d, nhal_gfx_group_pool** out) {
    return nhal_gfx_pool_create(V.alloc, d, out);
}
static void group_pool_reset(nhal_gfx_group_pool* p) { nhal_gfx_pool_reset(p, free_group); }
static void group_pool_destroy(nhal_gfx_group_pool* p) { nhal_gfx_pool_destroy(V.alloc, p, free_group); }

/* ── Pipelines ─────────────────────────────────────────────────────────── */

static bool is_buffer_kind(nhal_gfx_binding_kind k) {
    return k == NHAL_GFX_BIND_UNIFORM_BUFFER || k == NHAL_GFX_BIND_STORAGE_BUFFER || k == NHAL_GFX_BIND_READ_STORAGE_BUFFER;
}

static bool is_texture_kind(nhal_gfx_binding_kind k) {
    return k == NHAL_GFX_BIND_SAMPLED_TEXTURE || k == NHAL_GFX_BIND_STORAGE_TEXTURE || k == NHAL_GFX_BIND_DEPTH_TEXTURE;
}

static bool is_sampler_kind(nhal_gfx_binding_kind k) {
    return k == NHAL_GFX_BIND_SAMPLER || k == NHAL_GFX_BIND_COMPARISON_SAMPLER;
}

/* Layout eines Registerraums: Slot-Bindungen (Raum 0) oder Gruppe g. */
static const nhal_gfx_layout* space_layout(const nhal_gfx_pipeline_layout* pl, uint32_t g) {
    if (g == 0 && pl->slots.count) return &pl->slots;
    return (pl->group_mask & (1u << g)) ? &pl->groups[g] : NULL;
}

static void free_pipeline(nhal_gfx_pipeline* p) {
    garbage g = empty_garbage();
    g.object = (IUnknown*)p->pso;
    g.object2 = (IUnknown*)p->root;
    g.mem = p;
    g.mem_size = sizeof *p;
    trash(g);
}

/* Root-Signatur: Puffer als Root-Deskriptoren, je Raum eine Tabelle für
 * Texturen und eine für Sampler, Push-Konstanten als Root-CBV (b0, space3). */
static nhal_status make_root(nhal_gfx_pipeline* p, bool graphics) {
    D3D12_ROOT_PARAMETER params[NHAL_GFX_MAX_BINDINGS * NHAL_GFX_MAX_GROUPS + 2u * NHAL_GFX_MAX_GROUPS + 1u];
    D3D12_DESCRIPTOR_RANGE ranges[NHAL_GFX_MAX_GROUPS * 2u][NHAL_GFX_MAX_BINDINGS];
    uint32_t np = 0, dwords = 0;
    memset(params, 0, sizeof params);
    memset(p->tex_table, -1, sizeof p->tex_table);
    memset(p->smp_table, -1, sizeof p->smp_table);
    p->const_param = -1;
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) {
        const nhal_gfx_layout* l = space_layout(&p->pl, g);
        if (!l) continue;
        uint32_t nt = 0, ns = 0;
        for (uint32_t i = 0; i < l->count; ++i) {
            const nhal_gfx_binding_desc* b = &l->bindings[i];
            if (b->kind == NHAL_GFX_BIND_ACCELERATION_STRUCTURE) { /* TLAS als Root-SRV (t<slot>) */
                D3D12_ROOT_PARAMETER* r = &params[np];
                r->ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
                r->Descriptor.ShaderRegister = b->slot;
                r->Descriptor.RegisterSpace = g;
                r->ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p->buffer_param[b->slot] = (uint8_t)np++;
                dwords += 2;
            } else if (is_buffer_kind(b->kind)) {
                D3D12_ROOT_PARAMETER* r = &params[np];
                r->ParameterType = b->kind == NHAL_GFX_BIND_UNIFORM_BUFFER  ? D3D12_ROOT_PARAMETER_TYPE_CBV
                                 : b->kind == NHAL_GFX_BIND_STORAGE_BUFFER ? D3D12_ROOT_PARAMETER_TYPE_UAV
                                                                           : D3D12_ROOT_PARAMETER_TYPE_SRV;
                r->Descriptor.ShaderRegister = b->slot;
                r->Descriptor.RegisterSpace = g;
                r->ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p->buffer_param[b->slot] = (uint8_t)np++;
                dwords += 2;
            } else if (is_texture_kind(b->kind)) {
                D3D12_DESCRIPTOR_RANGE* r = &ranges[g * 2u][nt];
                r->RangeType = b->kind == NHAL_GFX_BIND_STORAGE_TEXTURE ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                r->NumDescriptors = 1;
                r->BaseShaderRegister = b->slot;
                r->RegisterSpace = g;
                r->OffsetInDescriptorsFromTableStart = nt++;
            } else {
                D3D12_DESCRIPTOR_RANGE* r = &ranges[g * 2u + 1u][ns];
                r->RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
                r->NumDescriptors = 1;
                r->BaseShaderRegister = b->slot;
                r->RegisterSpace = g;
                r->OffsetInDescriptorsFromTableStart = ns++;
            }
        }
        if (nt) {
            params[np].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[np].DescriptorTable.NumDescriptorRanges = nt;
            params[np].DescriptorTable.pDescriptorRanges = ranges[g * 2u];
            params[np].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            p->tex_table[g] = (int8_t)np++;
            dwords += 1;
        }
        if (ns) {
            params[np].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[np].DescriptorTable.NumDescriptorRanges = ns;
            params[np].DescriptorTable.pDescriptorRanges = ranges[g * 2u + 1u];
            params[np].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            p->smp_table[g] = (int8_t)np++;
            dwords += 1;
        }
    }
    if (p->pl.constants_size) {
        params[np].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[np].Descriptor.ShaderRegister = 0;
        params[np].Descriptor.RegisterSpace = NHAL_GFX_CONSTANTS_GROUP;
        params[np].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        p->const_param = (int8_t)np++;
        dwords += 2;
    }
    if (dwords > 64u)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Zu viele Bindungen für eine D3D12-Root-Signatur (höchstens 64 DWORDs; Puffer zählen 2)");
    D3D12_ROOT_SIGNATURE_DESC rd;
    memset(&rd, 0, sizeof rd);
    rd.NumParameters = np;
    rd.pParameters = params;
    rd.Flags = graphics ? D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT : D3D12_ROOT_SIGNATURE_FLAG_NONE;
    ID3DBlob* blob = NULL;
    ID3DBlob* err = NULL;
    HRESULT hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
    if (FAILED(hr)) {
        if (err) push_error((const char*)ID3D10Blob_GetBufferPointer(err));
        release(err);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Root-Signatur ließ sich nicht bauen (Details: take_error)");
    }
    release(err);
    hr = ID3D12Device_CreateRootSignature(V.dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                                          &IID_ID3D12RootSignature, (void**)&p->root);
    release(blob);
    if (FAILED(hr)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "CreateRootSignature fehlgeschlagen");
    return nhal_status_ok();
}

static void layouts_of(const nhal_gfx_group_layout* const in[NHAL_GFX_MAX_GROUPS], const nhal_gfx_layout* out[NHAL_GFX_MAX_GROUPS]) {
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) out[g] = in[g] ? &in[g]->layout : NULL;
}

static DXGI_FORMAT vertex_format(nhal_gfx_vertex_format f) {
    switch (f) {
    case NHAL_GFX_VERTEX_FLOAT32: return DXGI_FORMAT_R32_FLOAT;
    case NHAL_GFX_VERTEX_FLOAT32X2: return DXGI_FORMAT_R32G32_FLOAT;
    case NHAL_GFX_VERTEX_FLOAT32X3: return DXGI_FORMAT_R32G32B32_FLOAT;
    case NHAL_GFX_VERTEX_FLOAT32X4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case NHAL_GFX_VERTEX_UNORM8X4: return DXGI_FORMAT_R8G8B8A8_UNORM;
    default: return DXGI_FORMAT_R32_UINT;
    }
}

static D3D12_COMPARISON_FUNC compare_func(nhal_gfx_compare c) {
    switch (c) {
    case NHAL_GFX_COMPARE_LESS_EQUAL: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
    case NHAL_GFX_COMPARE_GREATER: return D3D12_COMPARISON_FUNC_GREATER;
    case NHAL_GFX_COMPARE_GREATER_EQUAL: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    case NHAL_GFX_COMPARE_EQUAL: return D3D12_COMPARISON_FUNC_EQUAL;
    case NHAL_GFX_COMPARE_NOT_EQUAL: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
    case NHAL_GFX_COMPARE_ALWAYS: return D3D12_COMPARISON_FUNC_ALWAYS;
    case NHAL_GFX_COMPARE_NEVER: return D3D12_COMPARISON_FUNC_NEVER;
    default: return D3D12_COMPARISON_FUNC_LESS;
    }
}

static D3D12_STENCIL_OP stencil_op(nhal_gfx_stencil_op o) {
    switch (o) {
    case NHAL_GFX_STENCIL_ZERO: return D3D12_STENCIL_OP_ZERO;
    case NHAL_GFX_STENCIL_REPLACE: return D3D12_STENCIL_OP_REPLACE;
    case NHAL_GFX_STENCIL_INVERT: return D3D12_STENCIL_OP_INVERT;
    case NHAL_GFX_STENCIL_INCREMENT_CLAMP: return D3D12_STENCIL_OP_INCR_SAT;
    case NHAL_GFX_STENCIL_DECREMENT_CLAMP: return D3D12_STENCIL_OP_DECR_SAT;
    case NHAL_GFX_STENCIL_INCREMENT_WRAP: return D3D12_STENCIL_OP_INCR;
    case NHAL_GFX_STENCIL_DECREMENT_WRAP: return D3D12_STENCIL_OP_DECR;
    default: return D3D12_STENCIL_OP_KEEP;
    }
}

static void blend_state(const nhal_gfx_color_target* t, D3D12_RENDER_TARGET_BLEND_DESC* b) {
    memset(b, 0, sizeof *b);
    const uint32_t m = t->write_mask ? t->write_mask : NHAL_GFX_WRITE_ALL; /* Bits wie D3D12_COLOR_WRITE_ENABLE */
    b->RenderTargetWriteMask = (UINT8)m;
    b->LogicOp = D3D12_LOGIC_OP_NOOP;
    b->SrcBlend = b->SrcBlendAlpha = D3D12_BLEND_ONE;
    b->DestBlend = b->DestBlendAlpha = D3D12_BLEND_ZERO;
    b->BlendOp = b->BlendOpAlpha = D3D12_BLEND_OP_ADD;
    if (t->blend == NHAL_GFX_BLEND_NONE) return;
    b->BlendEnable = TRUE;
    switch (t->blend) {
    case NHAL_GFX_BLEND_PREMULTIPLIED:
        b->SrcBlend = D3D12_BLEND_ONE;
        b->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        b->SrcBlendAlpha = D3D12_BLEND_ONE;
        b->DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        break;
    case NHAL_GFX_BLEND_ADDITIVE:
        b->SrcBlend = D3D12_BLEND_SRC_ALPHA;
        b->DestBlend = D3D12_BLEND_ONE;
        b->SrcBlendAlpha = D3D12_BLEND_ONE;
        b->DestBlendAlpha = D3D12_BLEND_ONE;
        break;
    case NHAL_GFX_BLEND_ADD:
        b->SrcBlend = D3D12_BLEND_ONE;
        b->DestBlend = D3D12_BLEND_ONE;
        b->SrcBlendAlpha = D3D12_BLEND_ONE;
        b->DestBlendAlpha = D3D12_BLEND_ONE;
        break;
    case NHAL_GFX_BLEND_MULTIPLY:
        b->SrcBlend = D3D12_BLEND_DEST_COLOR;
        b->DestBlend = D3D12_BLEND_ZERO;
        b->SrcBlendAlpha = D3D12_BLEND_DEST_ALPHA;
        b->DestBlendAlpha = D3D12_BLEND_ZERO;
        break;
    default:
        b->SrcBlend = D3D12_BLEND_SRC_ALPHA;
        b->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        b->SrcBlendAlpha = D3D12_BLEND_ONE;
        b->DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        break;
    }
}

void nhal_d3d_fill_gfx_state(nhal_d3d_gfx_state* g, uint32_t color_count, const nhal_gfx_color_target* colors,
                             nhal_gfx_format depth, bool test, bool write, nhal_gfx_compare cmp, nhal_gfx_cull cull,
                             nhal_gfx_front_face front) {
    memset(g, 0, sizeof *g);
    g->blend.IndependentBlendEnable = TRUE;
    for (uint32_t i = 0; i < color_count; ++i) {
        blend_state(&colors[i], &g->blend.RenderTarget[i]);
        g->formats.RTFormats[i] = dxgi_format(colors[i].format);
    }
    g->formats.NumRenderTargets = color_count;
    g->raster.FillMode = D3D12_FILL_MODE_SOLID;
    g->raster.CullMode = cull == NHAL_GFX_CULL_BACK ? D3D12_CULL_MODE_BACK : cull == NHAL_GFX_CULL_FRONT ? D3D12_CULL_MODE_FRONT
                                                                                                     : D3D12_CULL_MODE_NONE;
    g->raster.FrontCounterClockwise = front != NHAL_GFX_FRONT_CW; /* y zeigt wie bei Metal nach oben */
    g->raster.DepthClipEnable = TRUE;
    g->depth.DepthEnable = depth != NHAL_GFX_FORMAT_NONE;
    g->depth.DepthWriteMask = write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    g->depth.DepthFunc = test ? compare_func(cmp) : D3D12_COMPARISON_FUNC_ALWAYS;
    g->dsv = depth != NHAL_GFX_FORMAT_NONE ? dxgi_format(depth) : DXGI_FORMAT_UNKNOWN;
}

static D3D12_SHADER_BYTECODE bytecode(ID3DBlob* b) {
    D3D12_SHADER_BYTECODE c = { NULL, 0 };
    if (b) {
        c.pShaderBytecode = ID3D10Blob_GetBufferPointer(b);
        c.BytecodeLength = ID3D10Blob_GetBufferSize(b);
    }
    return c;
}

static D3D12_STENCIL_OP stencil_op(nhal_gfx_stencil_op o);

static nhal_status render_pipeline_create(const nhal_gfx_render_pipeline_desc* d, nhal_gfx_pipeline** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    const nhal_gfx_layout* groups[NHAL_GFX_MAX_GROUPS];
    layouts_of(d->groups, groups);
    nhal_gfx_pipeline_layout layout;
    if ((s = nhal_gfx_make_pipeline_layout(d->bindings, d->binding_count, groups, d->constants_size,
                                           NHAL_GFX_STAGE_VERTEX | NHAL_GFX_STAGE_FRAGMENT,
                                           "Render-Bindungen nur für VERTEX und FRAGMENT", &layout))
            .code)
        return s;
    if ((s = nhal_gfx_check_vertex_layouts(d->vertex_buffers, d->vertex_buffer_count)).code) return s;
    nhal_gfx_pass_shape shape;
    if ((s = nhal_gfx_check_targets(d->color_count, d->colors, d->depth_format, d->fragment_entry, d->depth_test,
                                    d->depth_compare, d->sample_count, &shape))
            .code)
        return s;
    if ((s = nhal_gfx_check_color_bytes(&shape, NHAL_GFX_MAX_COLOR_TARGETS * 16u)).code) return s;
    if ((s = nhal_gfx_check_stencil_bias(d)).code) return s;
    if (!d->shader || !d->vertex_entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder vertex_entry fehlt");
    nhal_gfx_pipeline* p = (nhal_gfx_pipeline*)zalloc(sizeof *p);
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Pipeline");
    p->kind = D_RENDER;
    p->pl = layout;
    p->shape = shape;
    ID3DBlob* vs = NULL;
    ID3DBlob* ps = NULL;
    s = compile_stage(d->shader, d->vertex_entry, D_VS, NULL, &vs);
    if (!s.code && d->fragment_entry) s = compile_stage(d->shader, d->fragment_entry, D_PS, NULL, &ps);
    if (!s.code) s = make_root(p, true);
    if (!s.code) {
        D3D12_INPUT_ELEMENT_DESC elems[NHAL_GFX_MAX_VERTEX_BUFFERS * NHAL_GFX_MAX_VERTEX_ATTRIBUTES];
        UINT ne = 0;
        for (uint32_t i = 0; i < d->vertex_buffer_count; ++i) {
            const nhal_gfx_vertex_buffer_layout* l = &d->vertex_buffers[i];
            p->strides[i] = l->stride;
            for (uint32_t a = 0; a < l->attribute_count; ++a) {
                D3D12_INPUT_ELEMENT_DESC* e = &elems[ne++];
                e->SemanticName = "TEXCOORD";
                e->SemanticIndex = l->attributes[a].location;
                e->Format = vertex_format(l->attributes[a].format);
                e->InputSlot = i;
                e->AlignedByteOffset = l->attributes[a].offset;
                e->InputSlotClass = l->per_instance ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                                                    : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
                e->InstanceDataStepRate = l->per_instance ? 1u : 0u;
            }
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC g;
        memset(&g, 0, sizeof g);
        g.pRootSignature = p->root;
        g.VS = bytecode(vs);
        g.PS = bytecode(ps);
        nhal_d3d_gfx_state st;
        nhal_d3d_fill_gfx_state(&st, d->color_count, d->colors, d->depth_format, d->depth_test, d->depth_write,
                                d->depth_compare, d->cull, d->front_face);
        if (d->stencil_test) {
            st.depth.StencilEnable = TRUE;
            st.depth.StencilReadMask = (UINT8)nhal_gfx_stencil_mask(d->stencil_read_mask);
            st.depth.StencilWriteMask = (UINT8)nhal_gfx_stencil_mask(d->stencil_write_mask);
            const nhal_gfx_stencil_face* f[2] = { &d->stencil_front, &d->stencil_back };
            D3D12_DEPTH_STENCILOP_DESC* o[2] = { &st.depth.FrontFace, &st.depth.BackFace };
            for (int i = 0; i < 2; ++i) {
                o[i]->StencilFailOp = stencil_op(f[i]->fail_op);
                o[i]->StencilDepthFailOp = stencil_op(f[i]->depth_fail_op);
                o[i]->StencilPassOp = stencil_op(f[i]->pass_op);
                o[i]->StencilFunc = compare_func(f[i]->compare);
            }
        }
        st.raster.DepthBias = d->depth_bias;
        st.raster.SlopeScaledDepthBias = d->depth_bias_slope;
        st.raster.DepthBiasClamp = d->depth_bias_clamp;
        g.BlendState = st.blend;
        memcpy(g.RTVFormats, st.formats.RTFormats, sizeof g.RTVFormats);
        g.SampleMask = UINT_MAX;
        g.RasterizerState = st.raster;
        g.DepthStencilState = st.depth;
        g.InputLayout.pInputElementDescs = elems;
        g.InputLayout.NumElements = ne;
        g.PrimitiveTopologyType = d->topology == NHAL_GFX_LINES    ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE
                                : d->topology == NHAL_GFX_POINTS   ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
                                                                   : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        p->topology = d->topology == NHAL_GFX_TRIANGLE_STRIP ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
                    : d->topology == NHAL_GFX_LINES          ? D3D_PRIMITIVE_TOPOLOGY_LINELIST
                    : d->topology == NHAL_GFX_POINTS         ? D3D_PRIMITIVE_TOPOLOGY_POINTLIST
                                                             : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        g.NumRenderTargets = d->color_count;
        g.DSVFormat = st.dsv;
        g.SampleDesc.Count = shape.samples;
        const HRESULT hr = ID3D12Device_CreateGraphicsPipelineState(V.dev, &g, &IID_ID3D12PipelineState, (void**)&p->pso);
        if (FAILED(hr)) {
            push_hr("CreateGraphicsPipelineState", hr);
            s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "D3D12 lehnt die Pipeline ab (Details: take_error)");
        }
    }
    release(vs);
    release(ps);
    if (s.code) {
        free_pipeline(p);
        return s;
    }
    *out = p;
    return nhal_status_ok();
}

static nhal_status compute_pipeline_create(const nhal_gfx_compute_pipeline_desc* d, nhal_gfx_pipeline** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    const nhal_gfx_layout* groups[NHAL_GFX_MAX_GROUPS];
    layouts_of(d->groups, groups);
    nhal_gfx_pipeline_layout layout;
    if ((s = nhal_gfx_make_pipeline_layout(d->bindings, d->binding_count, groups, d->constants_size, NHAL_GFX_STAGE_COMPUTE,
                                           "Compute-Bindungen brauchen stages = COMPUTE", &layout))
            .code)
        return s;
    const uint32_t* wg = d->workgroup_size;
    if (!wg[0] || !wg[1] || !wg[2] || (uint64_t)wg[0] * wg[1] * wg[2] > 256u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "workgroup_size: jede Achse > 0, zusammen höchstens 256");
    if (!d->shader || !d->entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder entry fehlt");
    nhal_gfx_pipeline* p = (nhal_gfx_pipeline*)zalloc(sizeof *p);
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Pipeline");
    p->kind = D_COMPUTE;
    p->pl = layout;
    ID3DBlob* cs = NULL;
    void* dxc_blob = NULL;
    D3D12_SHADER_BYTECODE dxc_code;
    memset(&dxc_code, 0, sizeof dxc_code);
    bool ray = false; /* Ray Queries brauchen Shader-Modell 6.5, also DXC */
    for (uint32_t i = 0; i < layout.slots.count; ++i) ray |= layout.slots.bindings[i].kind == NHAL_GFX_BIND_ACCELERATION_STRUCTURE;
    const bool dxc = ray || g_sm66_compute;
    s = dxc ? nhal_d3d_compile_dxc(d->shader, d->entry, 3, wg, &dxc_blob, &dxc_code) : compile_stage(d->shader, d->entry, D_CS, wg, &cs);
    if (!s.code) s = make_root(p, false);
    if (!s.code) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC c;
        memset(&c, 0, sizeof c);
        c.pRootSignature = p->root;
        c.CS = dxc ? dxc_code : bytecode(cs);
        const HRESULT hr = ID3D12Device_CreateComputePipelineState(V.dev, &c, &IID_ID3D12PipelineState, (void**)&p->pso);
        if (FAILED(hr)) {
            push_hr("CreateComputePipelineState", hr);
            s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "D3D12 lehnt die Compute-Pipeline ab (Details: take_error)");
        }
    }
    release(cs);
    nhal_d3d_release_blob(dxc_blob);
    if (s.code) {
        free_pipeline(p);
        return s;
    }
    *out = p;
    return nhal_status_ok();
}

static void pipeline_destroy(nhal_gfx_pipeline* p) {
    if (p) free_pipeline(p);
}

/* ── Abfragen ──────────────────────────────────────────────────────────── */

static nhal_status query_set_create(const nhal_gfx_query_set_desc* d, nhal_gfx_query_set** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_check_query_set_desc(d, V.timestamp_period > 0.0)).code) return s;
    nhal_gfx_query_set* q = (nhal_gfx_query_set*)zalloc(sizeof *q);
    if (!q) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Abfragen");
    D3D12_QUERY_HEAP_DESC hd;
    memset(&hd, 0, sizeof hd);
    hd.Type = d->type == NHAL_GFX_QUERY_OCCLUSION ? D3D12_QUERY_HEAP_TYPE_OCCLUSION : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    hd.Count = d->count;
    if (FAILED(ID3D12Device_CreateQueryHeap(V.dev, &hd, &IID_ID3D12QueryHeap, (void**)&q->heap))) {
        zfree(q, sizeof *q);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "CreateQueryHeap fehlgeschlagen");
    }
    q->desc = *d;
    *out = q;
    return nhal_status_ok();
}

static void query_set_destroy(nhal_gfx_query_set* q) {
    if (!q) return;
    garbage g = empty_garbage();
    g.object = (IUnknown*)q->heap;
    g.mem = q;
    g.mem_size = sizeof *q;
    trash(g);
}

/* ── Befehlslisten ─────────────────────────────────────────────────────── */

static nhal_status commands_begin(nhal_gfx_commands** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    nhal_gfx_commands* c = (nhal_gfx_commands*)zalloc(sizeof *c);
    if (!c) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Befehlsliste");
    c->L = list_begin();
    if (!c->L) {
        zfree(c, sizeof *c);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Befehlsliste ließ sich nicht anlegen");
    }
    c->error = nhal_status_ok();
    c->pass.owner = c;
    ++V.open_lists;
    *out = c;
    return nhal_status_ok();
}

static void pass_end(nhal_gfx_pass* p);

static nhal_status commands_submit(nhal_gfx_commands* c, uint64_t* serial) {
    if (serial) *serial = 0;
    if (!c) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Befehlsliste ist NULL");
    if (c->pass.kind != D_PASS_NONE) {
        pass_end(&c->pass);
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "submit mit offenem Pass"));
    }
    const bool closed = list_close(c->L);
    nhal_status s = c->error;
    if (!closed && !s.code) s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Befehlsliste ließ sich nicht schließen (Details: take_error)");
    --V.open_lists;
    if (s.code == NHAL_OK) {
        d_list* up = take_upload();
        if (submit(up, c->L)) {
            ++V.user;
            if (grow((void**)&V.pending, &V.cap_pending, sizeof(user_serial), V.npending + 1u)) {
                V.pending[V.npending++] = (user_serial){ V.user, V.submitted };
            } else {
                wait_idle();
                V.user_done = V.user;
            }
            if (serial) *serial = V.user;
            nhal_gfx_fence_signal(&c->fences, V.user);
        } else {
            s = nhal_status_error(NHAL_ERR_IO, "Abschicken fehlgeschlagen (Details: take_error)");
        }
    } else {
        list_retire(c->L, V.submitted); /* nie abgeschickt: sofort wieder frei */
    }
    nhal_gfx_fence_signal(&c->fences, 0); /* nur noch nicht gesetzte (Fehlerfall) */
    stamp_garbage();
    collect_garbage();
    zfree(c, sizeof *c);
    return s;
}

static uint64_t gfx_completed(void) {
    if (!V.dev) return 0;
    advance_user();
    return V.user_done;
}

static nhal_status gfx_wait(uint64_t serial, uint64_t timeout_ns) {
    if (serial > V.user) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Seriennummer wurde nie vergeben");
    if (gfx_completed() >= serial) return nhal_status_ok();
    uint64_t value = 0;
    for (uint32_t i = 0; i < V.npending && !value; ++i) {
        if (V.pending[i].serial >= serial) value = V.pending[i].value;
    }
    if (!value || timeout_ns == 0) return nhal_status_error(NHAL_ERR_BUSY, "GPU noch nicht so weit");
    ID3D12Fence_SetEventOnCompletion(V.fence, value, V.fence_event);
    const DWORD ms = timeout_ns == NHAL_GFX_WAIT_FOREVER ? INFINITE
                   : timeout_ns / 1000000u >= INFINITE   ? INFINITE - 1u
                                                         : (DWORD)((timeout_ns + 999999u) / 1000000u);
    WaitForSingleObject(V.fence_event, ms);
    advance_user();
    return V.user_done >= serial ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen, GPU noch nicht so weit");
}

static nhal_status fence_create(nhal_gfx_fence** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = (nhal_gfx_fence*)zalloc(sizeof **out);
    return *out ? nhal_status_ok() : nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Fence");
}
static void fence_destroy(nhal_gfx_fence* f) { zfree(f, sizeof *f); }
static void commands_signal_fence(nhal_gfx_commands* c, nhal_gfx_fence* f) {
    if (!c) return;
    if (!f || !nhal_gfx_fence_add(&c->fences, f))
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Fence fehlt oder mehr als NHAL_GFX_MAX_FENCES"));
}
static nhal_status fence_status(const nhal_gfx_fence* f) { return nhal_gfx_fence_status(f, gfx_completed()); }
static nhal_status fence_wait(const nhal_gfx_fence* f, uint64_t timeout_ns) {
    const nhal_status s = fence_status(f);
    return s.code == NHAL_ERR_BUSY ? gfx_wait(f->serial, timeout_ns) : s;
}
static void fence_reset(nhal_gfx_fence* f) {
    if (f) f->serial = 0;
}

static bool can_copy(nhal_gfx_commands* c) {
    if (c->pass.kind != D_PASS_NONE) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kopieren geht nicht in einem offenen Pass"));
        return false;
    }
    return true;
}

static void commands_copy_buffer(nhal_gfx_commands* c, nhal_gfx_buffer* src, uint64_t so, nhal_gfx_buffer* dst,
                                 uint64_t dof, uint64_t size) {
    if (!c) return;
    if (!src || !dst) REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Quelle oder Ziel fehlt"));
    if (!(src->usage & NHAL_GFX_BUFFER_COPY_SRC) || !(dst->usage & NHAL_GFX_BUFFER_COPY_DST))
        REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "copy_buffer braucht COPY_SRC/COPY_DST"));
    nhal_status s = nhal_gfx_check_range(src->size, so, size);
    if (!s.code) s = nhal_gfx_check_range(dst->size, dof, size);
    if (s.code) REC(c, s);
    if (src == dst) REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "copy_buffer im selben Puffer"));
    if (!can_copy(c)) return;
    use(c->L, &src->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    use(c->L, &dst->t, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(c->L->cl, dst->t.res, dof, src->t.res, so, size);
}

static void commands_copy_texture_to_buffer(nhal_gfx_commands* c, nhal_gfx_texture* src, nhal_gfx_buffer* dst,
                                            uint64_t offset, uint32_t bpr) {
    if (!c) return;
    if (!src || !dst) REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Quelle oder Ziel fehlt"));
    if (!(src->usage & NHAL_GFX_TEXTURE_COPY_SRC) || !(dst->usage & NHAL_GFX_BUFFER_COPY_DST))
        REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "copy_texture_to_buffer braucht COPY_SRC/COPY_DST"));
    if (nhal_gfx_is_depth(src->format)) REC(c, nhal_status_error(NHAL_ERR_UNSUPPORTED, "Tiefentexturen lassen sich nicht kopieren"));
    if (src->sub.mip_count > 1u || src->sub.layer_count > 1u)
        REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Quelle braucht genau eine Stufe und einen Layer (View)"));
    const uint32_t bpp = nhal_gfx_format_bytes(src->format);
    if (bpr % NHAL_GFX_ROW_ALIGN || bpr < src->width * bpp)
        REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "bytes_per_row: Vielfaches von 256 und mindestens eine Zeile"));
    const uint64_t need = (uint64_t)bpr * (src->height - 1u) + (uint64_t)src->width * bpp;
    if (offset % 4u || offset > dst->size || need > dst->size - offset)
        REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Zielpuffer zu klein"));
    if (!can_copy(c)) return;
    d_list* L = c->L;
    /* D3D12 braucht für Footprints einen Offset, der durch 512 teilbar ist; sonst über einen Zwischenpuffer. */
    const bool direct = offset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0;
    nhal_gfx_buffer* tmp = NULL;
    if (!direct) {
        tmp = (nhal_gfx_buffer*)zalloc(sizeof *tmp);
        if (!tmp || make_buffer_res((uint64_t)bpr * src->height, false, false, tmp).code) {
            zfree(tmp, sizeof *tmp);
            REC(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Kopie"));
        }
    }
    nhal_gfx_buffer* target = direct ? dst : tmp;
    use(L, src->tr, D3D12_RESOURCE_STATE_COPY_SOURCE);
    use(L, &target->t, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to, from;
    memset(&to, 0, sizeof to);
    memset(&from, 0, sizeof from);
    from.pResource = src->t.res;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = subresource(src);
    to.pResource = target->t.res;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Offset = direct ? offset : 0;
    to.PlacedFootprint.Footprint.Format = src->dxgi;
    to.PlacedFootprint.Footprint.Width = src->width;
    to.PlacedFootprint.Footprint.Height = src->height;
    to.PlacedFootprint.Footprint.Depth = 1;
    to.PlacedFootprint.Footprint.RowPitch = bpr;
    ID3D12GraphicsCommandList_CopyTextureRegion(L->cl, &to, 0, 0, 0, &from, NULL);
    if (!direct) {
        use(L, &tmp->t, D3D12_RESOURCE_STATE_GENERIC_READ);
        use(L, &dst->t, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyBufferRegion(L->cl, dst->t.res, offset, tmp->t.res, 0, need);
        drop_buffer(tmp);
    }
}

static void commands_resolve_queries(nhal_gfx_commands* c, nhal_gfx_query_set* q, uint32_t first, uint32_t count,
                                     nhal_gfx_buffer* dst, uint64_t offset) {
    if (!c) return;
    if (!q || !dst) REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Abfragen oder Ziel fehlen"));
    const nhal_status s = nhal_gfx_check_resolve(&q->desc, first, count, dst->size, dst->usage, offset);
    if (s.code) REC(c, s);
    if (!can_copy(c)) return;
    use(c->L, &dst->t, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_ResolveQueryData(c->L->cl, q->heap,
                                               q->desc.type == NHAL_GFX_QUERY_OCCLUSION ? D3D12_QUERY_TYPE_OCCLUSION
                                                                                        : D3D12_QUERY_TYPE_TIMESTAMP,
                                               first, count, dst->t.res, offset);
}

/* ── Passes ────────────────────────────────────────────────────────────── */

static nhal_gfx_pass* open_pass(nhal_gfx_commands* c) {
    if (!c) return NULL;
    if (c->pass.kind != D_PASS_NONE) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Es ist schon ein Pass offen"));
        return NULL;
    }
    nhal_gfx_pass* p = &c->pass;
    memset(p, 0, sizeof *p);
    p->owner = c;
    return p;
}

static nhal_gfx_tex_info tex_info(const nhal_gfx_texture* t) {
    nhal_gfx_tex_info i;
    memset(&i, 0, sizeof i);
    if (t) i = nhal_gfx_tex_info_of(&t->sub, t->samples ? t->samples : 1u, t->usage, t->format);
    return i;
}

static nhal_gfx_pass* fail(nhal_gfx_commands* c, nhal_status s) {
    record(c, s);
    return NULL;
}

static void timestamps_begin(nhal_gfx_pass* p, const nhal_gfx_pass_timestamps* t) {
    if (!t || !t->set) return;
    ID3D12GraphicsCommandList_EndQuery(p->owner->L->cl, t->set->heap, D3D12_QUERY_TYPE_TIMESTAMP, t->begin_index);
    p->ts_set = t->set;
    p->ts_end = t->end_index;
}

static void set_viewport(ID3D12GraphicsCommandList* cl, float x, float y, float w, float h) {
    const D3D12_VIEWPORT vp = { x, y, w, h, 0.0f, 1.0f };
    ID3D12GraphicsCommandList_RSSetViewports(cl, 1, &vp);
}

static void set_scissor(ID3D12GraphicsCommandList* cl, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const D3D12_RECT r = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + h) };
    ID3D12GraphicsCommandList_RSSetScissorRects(cl, 1, &r);
}

static uint32_t depth_resolve_support(void) { return V.depth_resolve; }

static nhal_gfx_pass* render_pass_begin(nhal_gfx_commands* c, const nhal_gfx_render_pass_desc* d) {
    nhal_gfx_pass* p = open_pass(c);
    if (!p) return NULL;
    if (!d) return fail(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Render-Pass ohne Beschreibung"));
    nhal_gfx_tex_info color[NHAL_GFX_MAX_COLOR_TARGETS], resolve[NHAL_GFX_MAX_COLOR_TARGETS];
    const uint32_t n = d->color_count < NHAL_GFX_MAX_COLOR_TARGETS ? d->color_count : NHAL_GFX_MAX_COLOR_TARGETS;
    for (uint32_t i = 0; i < NHAL_GFX_MAX_COLOR_TARGETS; ++i) {
        color[i] = tex_info(i < n ? d->colors[i].texture : NULL);
        resolve[i] = tex_info(i < n ? d->colors[i].resolve : NULL);
    }
    const nhal_gfx_tex_info depth = tex_info(d->depth);
    nhal_status s = nhal_gfx_check_render_pass(d, color, resolve, &depth, &p->shape, &p->width, &p->height);
    if (s.code) return fail(c, s);
    const nhal_gfx_tex_info dres = tex_info(d->depth_resolve);
    if ((s = nhal_gfx_check_depth_resolve(d, &depth, &dres, V.depth_resolve)).code) return fail(c, s);
    if (d->occlusion && d->occlusion->desc.type != NHAL_GFX_QUERY_OCCLUSION)
        return fail(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "occlusion braucht ein OCCLUSION-Set"));
    if ((s = nhal_gfx_check_timestamps(&d->timestamps, d->timestamps.set ? &d->timestamps.set->desc : NULL)).code)
        return fail(c, s);
    d_list* L = c->L;
    ID3D12GraphicsCommandList* cl = L->cl;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[NHAL_GFX_MAX_COLOR_TARGETS], dsv;
    for (uint32_t i = 0; i < n; ++i) {
        nhal_gfx_texture* t = d->colors[i].texture;
        if (t->rtv == D_NO_DESC) return fail(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Farbziel ohne RTV"));
        use(L, t->tr, D3D12_RESOURCE_STATE_RENDER_TARGET);
        rtv[i] = cpu_at(&V.rtvs, t->rtv);
        p->colors[i] = t;
        p->resolves[i] = d->colors[i].resolve;
    }
    p->color_count = n;
    if (d->depth) {
        if (d->depth->dsv == D_NO_DESC) return fail(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Tiefenziel ohne DSV"));
        use(L, d->depth->tr, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        dsv = cpu_at(&V.dsvs, d->depth->dsv);
        p->depth = d->depth;
        p->depth_resolve = d->depth_resolve_mode ? d->depth_resolve : NULL;
        p->depth_resolve_mode = d->depth_resolve_mode;
    }
    ID3D12GraphicsCommandList_OMSetRenderTargets(cl, n, n ? rtv : NULL, FALSE, d->depth ? &dsv : NULL);
    for (uint32_t i = 0; i < n; ++i) {
        if (d->colors[i].load != NHAL_GFX_LOAD_KEEP) ID3D12GraphicsCommandList_ClearRenderTargetView(cl, rtv[i], d->colors[i].clear_color, 0, NULL);
    }
    if (d->depth) {
        const bool stencil = nhal_gfx_has_stencil(d->depth->format);
        UINT flags = d->depth_load != NHAL_GFX_LOAD_KEEP ? D3D12_CLEAR_FLAG_DEPTH : 0u;
        if (stencil && d->stencil_load != NHAL_GFX_LOAD_KEEP) flags |= D3D12_CLEAR_FLAG_STENCIL;
        if (flags)
            ID3D12GraphicsCommandList_ClearDepthStencilView(cl, dsv, (D3D12_CLEAR_FLAGS)flags, d->clear_depth,
                                                            (UINT8)(d->clear_stencil & 0xFFu), 0, NULL);
    }
    ID3D12GraphicsCommandList_OMSetStencilRef(cl, 0);
    p->occlusion = d->occlusion;
    timestamps_begin(p, &d->timestamps);
    set_viewport(cl, 0, 0, (float)p->width, (float)p->height);
    set_scissor(cl, 0, 0, p->width, p->height);
    p->kind = D_PASS_RENDER;
    return p;
}

static nhal_gfx_pass* compute_pass_begin(nhal_gfx_commands* c, const nhal_gfx_compute_pass_desc* d) {
    nhal_gfx_pass* p = open_pass(c);
    if (!p) return NULL;
    const nhal_gfx_pass_timestamps* t = d ? &d->timestamps : NULL;
    if (t && t->set) {
        const nhal_status s = nhal_gfx_check_timestamps(t, &t->set->desc);
        if (s.code) return fail(c, s);
    }
    timestamps_begin(p, t);
    p->kind = D_PASS_COMPUTE;
    p->manual_barriers = d && d->manual_barriers;
    return p;
}

static void pass_end(nhal_gfx_pass* p) {
    if (!p || p->kind == D_PASS_NONE) return;
    d_list* L = p->owner->L;
    ID3D12GraphicsCommandList* cl = L->cl;
    if (p->occlusion_open) {
        ID3D12GraphicsCommandList_EndQuery(cl, p->occlusion->heap, D3D12_QUERY_TYPE_OCCLUSION, p->occlusion_index);
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pass_end mit offener Occlusion-Abfrage"));
    }
    if (p->kind == D_PASS_RENDER) {
        for (uint32_t i = 0; i < p->color_count; ++i) {
            if (!p->resolves[i]) continue;
            use(L, p->colors[i]->tr, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            use(L, p->resolves[i]->tr, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            ID3D12GraphicsCommandList_ResolveSubresource(cl, p->resolves[i]->t.res, subresource(p->resolves[i]),
                                                         p->colors[i]->t.res, 0, p->colors[i]->dxgi);
        }
        if (p->depth_resolve) {
            ID3D12GraphicsCommandList1* cl1 = NULL;
            if (SUCCEEDED(ID3D12GraphicsCommandList_QueryInterface(cl, &IID_ID3D12GraphicsCommandList1, (void**)&cl1))) {
                use(L, p->depth->tr, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
                use(L, p->depth_resolve->tr, D3D12_RESOURCE_STATE_RESOLVE_DEST);
                ID3D12GraphicsCommandList1_ResolveSubresourceRegion(
                    cl1, p->depth_resolve->t.res, subresource(p->depth_resolve), 0, 0, p->depth->t.res, 0, NULL,
                    dxgi_format(p->depth->format),
                    p->depth_resolve_mode == NHAL_GFX_RESOLVE_MIN ? D3D12_RESOLVE_MODE_MIN : D3D12_RESOLVE_MODE_MAX);
                ID3D12GraphicsCommandList1_Release(cl1);
            } else {
                record(p->owner, nhal_status_error(NHAL_ERR_UNSUPPORTED, "Tiefen-Resolve braucht ID3D12GraphicsCommandList1"));
            }
            p->depth_resolve = NULL;
        }
    }
    if (p->ts_set) ID3D12GraphicsCommandList_EndQuery(cl, p->ts_set->heap, D3D12_QUERY_TYPE_TIMESTAMP, p->ts_end);
    uav_barrier(L);
    p->kind = D_PASS_NONE;
}

static bool pass_open(nhal_gfx_pass* p) {
    if (!p) return false;
    if (p->kind == D_PASS_NONE) {
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pass ist schon beendet"));
        return false;
    }
    return true;
}

static void pass_set_pipeline(nhal_gfx_pass* p, nhal_gfx_pipeline* pl) {
    if (!pass_open(p)) return;
    if (!pl) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pipeline ist NULL"));
    const bool compute = pl->kind == D_COMPUTE;
    if (compute != (p->kind == D_PASS_COMPUTE))
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pipeline-Art passt nicht zum Pass"));
    if (!compute && !nhal_gfx_shape_equal(&pl->shape, &p->shape))
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Formate oder sample_count der Pipeline passen nicht zu den Zielen"));
    ID3D12GraphicsCommandList* cl = p->owner->L->cl;
    ID3D12GraphicsCommandList_SetPipelineState(cl, pl->pso);
    if (compute) {
        ID3D12GraphicsCommandList_SetComputeRootSignature(cl, pl->root);
    } else {
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(cl, pl->root);
        if (pl->kind == D_RENDER) ID3D12GraphicsCommandList_IASetPrimitiveTopology(cl, pl->topology);
    }
    p->pipeline = pl;
    p->dirty = p->vbs_dirty = true;
}

static bool check_slot(nhal_gfx_pass* p, uint32_t slot) {
    if (!pass_open(p)) return false;
    if (slot >= NHAL_GFX_MAX_BINDINGS) {
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Slot über NHAL_GFX_MAX_BINDINGS"));
        return false;
    }
    return true;
}

static void pass_set_buffer(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_buffer* b, uint64_t offset, uint64_t size) {
    if (!check_slot(p, slot)) return;
    nhal_status ks = nhal_gfx_check_buffer_slot(slot);
    if (ks.code) REC(p->owner, ks);
    if (!b) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer ist NULL"));
    if (offset >= b->size || (size && size > b->size - offset))
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bindungsbereich außerhalb des Puffers"));
    p->slots[slot] = nhal_gfx_slot_buffer(b->usage, offset);
    memset(&p->res[slot], 0, sizeof p->res[slot]);
    p->res[slot].buffer = b;
    p->res[slot].offset = offset;
    p->dirty = true;
}

static void pass_set_texture(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_texture* t) {
    if (!check_slot(p, slot)) return;
    if (!t) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur ist NULL"));
    p->slots[slot] = nhal_gfx_slot_texture(t->usage, t->format, &t->sub);
    memset(&p->res[slot], 0, sizeof p->res[slot]);
    p->res[slot].texture = t;
    p->dirty = true;
}

static void pass_set_sampler(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_sampler* s) {
    if (!check_slot(p, slot)) return;
    nhal_status ks = nhal_gfx_check_sampler_slot(slot);
    if (ks.code) REC(p->owner, ks);
    if (!s) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Sampler ist NULL"));
    p->slots[slot] = nhal_gfx_slot_sampler(s->compare);
    memset(&p->res[slot], 0, sizeof p->res[slot]);
    p->res[slot].sampler = s;
    p->dirty = true;
}

static void pass_set_group(nhal_gfx_pass* p, uint32_t index, nhal_gfx_group* g) {
    if (!pass_open(p)) return;
    if (index >= NHAL_GFX_MAX_GROUPS || !g)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gruppe fehlt oder Index über NHAL_GFX_MAX_GROUPS"));
    p->groups[index] = g;
    p->dirty = true;
}

static void pass_set_constants(nhal_gfx_pass* p, const void* data, uint32_t size) {
    if (!pass_open(p)) return;
    const nhal_status s = nhal_gfx_check_constants(data, size);
    if (s.code) REC(p->owner, s);
    memcpy(p->constants, data, size);
    p->constants_size = size;
    p->dirty = true;
}

static bool render_only(nhal_gfx_pass* p, const char* what) {
    if (!pass_open(p)) return false;
    if (p->kind != D_PASS_RENDER) {
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, what));
        return false;
    }
    return true;
}

static void pass_set_vertex_buffer(nhal_gfx_pass* p, uint32_t index, nhal_gfx_buffer* b, uint64_t offset) {
    if (!render_only(p, "Vertex-Puffer gibt es nur im Render-Pass")) return;
    if (index >= NHAL_GFX_MAX_VERTEX_BUFFERS || !b || !(b->usage & NHAL_GFX_BUFFER_VERTEX) || offset % 4u || offset >= b->size)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vertex-Puffer: Index, Usage VERTEX oder Offset ungültig"));
    p->vbs[index] = (d_vb){ b, offset };
    p->vbs_dirty = true;
}

static void pass_set_index_buffer(nhal_gfx_pass* p, nhal_gfx_buffer* b, nhal_gfx_index_format f, uint64_t offset) {
    if (!render_only(p, "Index-Puffer gibt es nur im Render-Pass")) return;
    const uint64_t isz = f == NHAL_GFX_INDEX_UINT32 ? 4u : 2u;
    if (!b || !(b->usage & NHAL_GFX_BUFFER_INDEX) || offset % isz || offset >= b->size)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Index-Puffer: Usage INDEX oder Offset ungültig"));
    use(p->owner->L, &b->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    D3D12_INDEX_BUFFER_VIEW v;
    v.BufferLocation = b->va + offset;
    v.SizeInBytes = (UINT)(b->size - offset);
    v.Format = f == NHAL_GFX_INDEX_UINT32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    ID3D12GraphicsCommandList_IASetIndexBuffer(p->owner->L->cl, &v);
    p->index = b;
    p->has_index = true;
}

static void pass_set_viewport(nhal_gfx_pass* p, float x, float y, float w, float h) {
    if (!render_only(p, "Viewport gibt es nur im Render-Pass")) return;
    if (!(w > 0.0f) || !(h > 0.0f)) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Viewport ohne Fläche"));
    set_viewport(p->owner->L->cl, x, y, w, h);
}

static void pass_set_scissor(nhal_gfx_pass* p, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!render_only(p, "Scissor gibt es nur im Render-Pass")) return;
    const nhal_status s = nhal_gfx_check_scissor(x, y, w, h, p->width, p->height);
    if (s.code) REC(p->owner, s);
    set_scissor(p->owner->L->cl, x, y, w, h);
}

static D3D12_RESOURCE_STATES state_for(nhal_gfx_binding_kind k) {
    switch (k) {
    case NHAL_GFX_BIND_STORAGE_BUFFER:
    case NHAL_GFX_BIND_STORAGE_TEXTURE: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case NHAL_GFX_BIND_SAMPLED_TEXTURE:
    case NHAL_GFX_BIND_DEPTH_TEXTURE:
        return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    default: return D3D12_RESOURCE_STATE_GENERIC_READ;
    }
}

/* Bindet einen Registerraum: Root-Deskriptoren für Puffer, Tabellen für Texturen und Sampler. */
static bool bind_space(nhal_gfx_pass* p, uint32_t g, const nhal_gfx_layout* l, const d_res* res, bool compute) {
    nhal_gfx_pipeline* pl = p->pipeline;
    d_list* L = p->owner->L;
    ID3D12GraphicsCommandList* cl = L->cl;
    uint32_t nt = 0, ns = 0;
    for (uint32_t i = 0; i < l->count; ++i) {
        const nhal_gfx_binding_kind k = l->bindings[i].kind;
        nt += is_texture_kind(k);
        ns += is_sampler_kind(k);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE tex_cpu = { 0 }, smp_cpu = { 0 };
    D3D12_GPU_DESCRIPTOR_HANDLE tex_gpu = { 0 }, smp_gpu = { 0 };
    if ((nt && !alloc_gpu_descriptors(L, false, nt, &tex_cpu, &tex_gpu)) || (ns && !alloc_gpu_descriptors(L, true, ns, &smp_cpu, &smp_gpu))) {
        record(p->owner, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Keine freien Deskriptoren mehr in dieser Befehlsliste"));
        return false;
    }
    uint32_t it = 0, is = 0;
    for (uint32_t i = 0; i < l->count; ++i) {
        const nhal_gfx_binding_desc* b = &l->bindings[i];
        const d_res* r = &res[b->slot];
        if (is_buffer_kind(b->kind)) {
            use(L, &r->buffer->t, state_for(b->kind));
            const D3D12_GPU_VIRTUAL_ADDRESS va = r->buffer->va + r->offset;
            const UINT param = pl->buffer_param[b->slot];
            if (b->kind == NHAL_GFX_BIND_UNIFORM_BUFFER) {
                if (compute) ID3D12GraphicsCommandList_SetComputeRootConstantBufferView(cl, param, va);
                else ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(cl, param, va);
            } else if (b->kind == NHAL_GFX_BIND_STORAGE_BUFFER) {
                if (compute) ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(cl, param, va);
                else ID3D12GraphicsCommandList_SetGraphicsRootUnorderedAccessView(cl, param, va);
            } else {
                if (compute) ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(cl, param, va);
                else ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(cl, param, va);
            }
        } else if (is_texture_kind(b->kind)) {
            nhal_gfx_texture* t = r->texture;
            const uint32_t src = b->kind == NHAL_GFX_BIND_STORAGE_TEXTURE ? t->uav : t->srv;
            if (src == D_NO_DESC) {
                record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur hat keine passende Sicht (Usage)"));
                return false;
            }
            use(L, t->tr, state_for(b->kind));
            D3D12_CPU_DESCRIPTOR_HANDLE dst = tex_cpu;
            dst.ptr += (SIZE_T)it++ * V.view_stride;
            ID3D12Device_CopyDescriptorsSimple(V.dev, 1, dst, cpu_at(&V.views, src), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        } else if (b->kind == NHAL_GFX_BIND_ACCELERATION_STRUCTURE) {
            const UINT param = pl->buffer_param[b->slot];
            if (compute) ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(cl, param, r->accel);
            else ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(cl, param, r->accel);
        } else if (is_sampler_kind(b->kind)) {
            D3D12_CPU_DESCRIPTOR_HANDLE dst = smp_cpu;
            dst.ptr += (SIZE_T)is++ * V.smp_stride;
            ID3D12Device_CopyDescriptorsSimple(V.dev, 1, dst, cpu_at(&V.samplers, r->sampler->cpu), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        }
    }
    if (nt) {
        if (compute) ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cl, (UINT)pl->tex_table[g], tex_gpu);
        else ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cl, (UINT)pl->tex_table[g], tex_gpu);
    }
    if (ns) {
        if (compute) ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cl, (UINT)pl->smp_table[g], smp_gpu);
        else ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cl, (UINT)pl->smp_table[g], smp_gpu);
    }
    return true;
}

static bool ready_to_draw(nhal_gfx_pass* p, d_pipeline_kind want) {
    if (!pass_open(p)) return false;
    if (!p->pipeline || p->pipeline->kind != want) {
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine oder eine unpassende Pipeline gesetzt"));
        return false;
    }
    nhal_gfx_pipeline* pl = p->pipeline;
    const nhal_gfx_layout* bound[NHAL_GFX_MAX_GROUPS];
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) bound[g] = p->groups[g] ? &p->groups[g]->layout : NULL;
    nhal_status s = nhal_gfx_check_bound(&pl->pl.slots, p->slots);
    if (!s.code) s = nhal_gfx_check_groups_bound(&pl->pl, bound, p->constants_size);
    if (s.code) {
        record(p->owner, s);
        return false;
    }
    d_list* L = p->owner->L;
    const bool compute = want == D_COMPUTE;
    if (p->vbs_dirty && want == D_RENDER) {
        D3D12_VERTEX_BUFFER_VIEW v[NHAL_GFX_MAX_VERTEX_BUFFERS];
        memset(v, 0, sizeof v);
        for (uint32_t i = 0; i < NHAL_GFX_MAX_VERTEX_BUFFERS; ++i) {
            const d_vb* b = &p->vbs[i];
            if (!b->buffer) continue;
            use(L, &b->buffer->t, D3D12_RESOURCE_STATE_GENERIC_READ);
            v[i].BufferLocation = b->buffer->va + b->offset;
            v[i].SizeInBytes = (UINT)(b->buffer->size - b->offset);
            v[i].StrideInBytes = pl->strides[i];
        }
        ID3D12GraphicsCommandList_IASetVertexBuffers(L->cl, 0, NHAL_GFX_MAX_VERTEX_BUFFERS, v);
        p->vbs_dirty = false;
    }
    if (p->dirty) {
        for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) {
            const nhal_gfx_layout* l = space_layout(&pl->pl, g);
            if (!l) continue;
            const d_res* res = (g == 0 && pl->pl.slots.count) ? p->res : p->groups[g]->res;
            if (!bind_space(p, g, l, res, compute)) return false;
        }
        if (pl->const_param >= 0) {
            void* cpu = NULL;
            D3D12_GPU_VIRTUAL_ADDRESS va = 0;
            if (!alloc_upload(L, NHAL_GFX_MAX_CONSTANTS, &cpu, &va)) {
                record(p->owner, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Platz für Push-Konstanten"));
                return false;
            }
            memcpy(cpu, p->constants, p->constants_size);
            if (compute) ID3D12GraphicsCommandList_SetComputeRootConstantBufferView(L->cl, (UINT)pl->const_param, va);
            else ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(L->cl, (UINT)pl->const_param, va);
        }
        p->dirty = false;
    }
    return true;
}

static void pass_draw(nhal_gfx_pass* p, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    if (!ready_to_draw(p, D_RENDER) || !vc || !ic) return;
    ID3D12GraphicsCommandList_DrawInstanced(p->owner->L->cl, vc, ic, fv, fi);
}

static void pass_draw_indexed(nhal_gfx_pass* p, uint32_t count, uint32_t ic, uint32_t first, int32_t base, uint32_t fi) {
    if (!ready_to_draw(p, D_RENDER)) return;
    if (!p->has_index) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kein Index-Puffer gesetzt"));
    if (!count || !ic) return;
    ID3D12GraphicsCommandList_DrawIndexedInstanced(p->owner->L->cl, count, ic, first, base, fi);
}

static bool indirect_ok(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset, uint64_t bytes) {
    if (!pass_open(p)) return false;
    const nhal_status s = b ? nhal_gfx_check_indirect(b->size, b->usage, offset, bytes)
                            : nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Argumentpuffer ist NULL");
    if (s.code) record(p->owner, s);
    return s.code == NHAL_OK;
}

static void pass_draw_indirect(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset) {
    if (!indirect_ok(p, b, offset, 16u) || !ready_to_draw(p, D_RENDER)) return;
    use(p->owner->L, &b->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12GraphicsCommandList_ExecuteIndirect(p->owner->L->cl, V.sig_draw, 1, b->t.res, offset, NULL, 0);
}

static void pass_draw_indexed_indirect(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset) {
    if (!indirect_ok(p, b, offset, 20u) || !ready_to_draw(p, D_RENDER)) return;
    if (!p->has_index) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kein Index-Puffer gesetzt"));
    use(p->owner->L, &b->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12GraphicsCommandList_ExecuteIndirect(p->owner->L->cl, V.sig_draw_indexed, 1, b->t.res, offset, NULL, 0);
}

static void pass_dispatch(nhal_gfx_pass* p, uint32_t x, uint32_t y, uint32_t z) {
    if (!pass_open(p)) return;
    if (p->kind != D_PASS_COMPUTE) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "dispatch nur im Compute-Pass"));
    if (!ready_to_draw(p, D_COMPUTE)) return;
    if (x > 65535u || y > 65535u || z > 65535u)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Höchstens 65535 Gruppen je Achse"));
    if (!x || !y || !z) return;
    ID3D12GraphicsCommandList_Dispatch(p->owner->L->cl, x, y, z);
    if (!p->manual_barriers) uav_barrier(p->owner->L); /* wie WebGPU: Ergebnisse sind im nächsten Dispatch sichtbar */
}

static void pass_barrier(nhal_gfx_pass* p) {
    if (!pass_open(p)) return;
    if (p->kind != D_PASS_COMPUTE || !p->manual_barriers)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pass_barrier nur im Compute-Pass mit manual_barriers"));
    uav_barrier(p->owner->L);
}

static void pass_set_stencil_reference(nhal_gfx_pass* p, uint32_t ref) {
    if (!render_only(p, "Stencil gibt es nur im Render-Pass")) return;
    ID3D12GraphicsCommandList_OMSetStencilRef(p->owner->L->cl, ref & 0xFFu);
}

static void pass_dispatch_indirect(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset) {
    if (!indirect_ok(p, b, offset, 12u)) return;
    if (p->kind != D_PASS_COMPUTE) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "dispatch nur im Compute-Pass"));
    if (!ready_to_draw(p, D_COMPUTE)) return;
    use(p->owner->L, &b->t, D3D12_RESOURCE_STATE_GENERIC_READ);
    ID3D12GraphicsCommandList_ExecuteIndirect(p->owner->L->cl, V.sig_dispatch, 1, b->t.res, offset, NULL, 0);
    if (!p->manual_barriers) uav_barrier(p->owner->L);
}

static void pass_begin_occlusion(nhal_gfx_pass* p, uint32_t index) {
    if (!render_only(p, "Occlusion-Abfragen gibt es nur im Render-Pass")) return;
    if (!p->occlusion) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Render-Pass ohne occlusion-Set"));
    if (p->occlusion_open) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Occlusion-Abfragen nicht verschachteln"));
    if (index >= p->occlusion->desc.count) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Abfrage-Index außerhalb des Sets"));
    ID3D12GraphicsCommandList_BeginQuery(p->owner->L->cl, p->occlusion->heap, D3D12_QUERY_TYPE_OCCLUSION, index);
    p->occlusion_index = index;
    p->occlusion_open = true;
}

static void pass_end_occlusion(nhal_gfx_pass* p) {
    if (!render_only(p, "Occlusion-Abfragen gibt es nur im Render-Pass")) return;
    if (!p->occlusion_open) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Occlusion-Abfrage offen"));
    ID3D12GraphicsCommandList_EndQuery(p->owner->L->cl, p->occlusion->heap, D3D12_QUERY_TYPE_OCCLUSION, p->occlusion_index);
    p->occlusion_open = false;
}

/* ── Oberflächen ───────────────────────────────────────────────────────── */

#define SWAP_BUFFERS 3u

struct nhal_gfx_surface {
    HWND hwnd;
    IDXGISwapChain3* swapchain;
    nhal_gfx_texture images[SWAP_BUFFERS];
    uint32_t current; /* UINT32_MAX = keins vergeben */
    uint32_t width, height;
    bool vsync;
    nhal_gfx_format format; /* BGRA8_UNORM, BGRA8_SRGB (Sicht auf dieselben Puffer) oder RGBA16_FLOAT (HDR) */
    nhal_gfx_texture* depth;
};

static void release_images(nhal_gfx_surface* sf) {
    if (!sf->swapchain) return;
    flush_uploads();
    wait_idle();
    collect_lists();
    for (uint32_t i = 0; i < SWAP_BUFFERS; ++i) {
        nhal_gfx_texture* t = &sf->images[i];
        if (t->t.res) {
            release(t->t.res);
            cpu_give(&V.rtvs, t->rtv);
        }
        memset(t, 0, sizeof *t);
    }
    sf->current = UINT32_MAX;
}

static nhal_status surface_create_native(const nhal_gfx_surface_desc* d, nhal_gfx_surface** out) {
    if (!out || !d || !d->handle) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc, handle oder out fehlt");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if (d->kind != NHAL_GFX_SURFACE_HWND) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Unter Windows gibt es nur NHAL_GFX_SURFACE_HWND");
    if (!IsWindow((HWND)d->handle)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "handle ist kein Fenster");
    nhal_gfx_surface* sf = (nhal_gfx_surface*)zalloc(sizeof *sf);
    if (!sf) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Oberfläche");
    sf->hwnd = (HWND)d->handle;
    sf->current = UINT32_MAX;
    sf->format = NHAL_GFX_FORMAT_BGRA8_UNORM;
    *out = sf;
    return nhal_status_ok();
}

/* NHAL_GFX_SURFACE_WINDOW zuerst in die native Art übersetzen. */
static nhal_status surface_create(const nhal_gfx_surface_desc* d, nhal_gfx_surface** out) {
    if (out) *out = NULL;
    nhal_gfx_surface_desc native;
    const nhal_status s = nhal_gfx_resolve_window(d, &native);
    if (s.code) return s;
    return surface_create_native(&native, out);
}

static void surface_destroy(nhal_gfx_surface* sf) {
    if (!sf) return;
    release_images(sf);
    texture_destroy(sf->depth);
    release(sf->swapchain);
    zfree(sf, sizeof *sf);
}

static nhal_status surface_configure_ex(nhal_gfx_surface* sf, const nhal_gfx_surface_config* c) {
    if (!sf || !c) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Oberfläche oder config fehlt");
    const uint32_t w = c->width, h = c->height;
    const bool vsync = c->vsync;
    nhal_gfx_color_space cs;
    const nhal_status cv = nhal_gfx_check_surface_config(c, &cs);
    if (cv.code) return cv;
    if (!w || !h || w > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || h > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Größe");
    release_images(sf);
    const bool hdr = cs == NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR;
    /* HDR: scRGB – RGBA16_FLOAT, linear, sRGB-Primärfarben; DWM setzt es für den Bildschirm um */
    const DXGI_FORMAT buffer_format = hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    sf->format = hdr ? NHAL_GFX_FORMAT_RGBA16_FLOAT : c->srgb ? NHAL_GFX_FORMAT_BGRA8_SRGB : NHAL_GFX_FORMAT_BGRA8_UNORM;
    const UINT flags = V.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
    HRESULT hr;
    if (!sf->swapchain) {
        DXGI_SWAP_CHAIN_DESC1 d;
        memset(&d, 0, sizeof d);
        d.Width = w;
        d.Height = h;
        d.Format = buffer_format;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = SWAP_BUFFERS;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        d.Flags = flags;
        IDXGISwapChain1* sc1 = NULL;
        hr = IDXGIFactory4_CreateSwapChainForHwnd(V.factory, (IUnknown*)V.queue, sf->hwnd, &d, NULL, NULL, &sc1);
        if (FAILED(hr)) {
            push_hr("CreateSwapChainForHwnd", hr);
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Swapchain ließ sich nicht anlegen (Details: take_error)");
        }
        IDXGIFactory4_MakeWindowAssociation(V.factory, sf->hwnd, DXGI_MWA_NO_ALT_ENTER);
        hr = IDXGISwapChain1_QueryInterface(sc1, &IID_IDXGISwapChain3, (void**)&sf->swapchain);
        release(sc1);
        if (FAILED(hr)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "IDXGISwapChain3 fehlt (Windows 10 nötig)");
    } else {
        hr = IDXGISwapChain3_ResizeBuffers(sf->swapchain, SWAP_BUFFERS, w, h, buffer_format, flags);
        if (FAILED(hr)) {
            push_hr("IDXGISwapChain::ResizeBuffers", hr);
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Swapchain ließ sich nicht anpassen (Details: take_error)");
        }
    }
    const DXGI_COLOR_SPACE_TYPE space = hdr ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    hr = IDXGISwapChain3_SetColorSpace1(sf->swapchain, space);
    if (FAILED(hr) && hdr) {
        push_hr("IDXGISwapChain3::SetColorSpace1", hr);
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "scRGB-Farbraum wird nicht angenommen (Details: take_error)");
    }
    for (uint32_t i = 0; i < SWAP_BUFFERS; ++i) {
        nhal_gfx_texture* t = &sf->images[i];
        memset(t, 0, sizeof *t);
        if (FAILED(IDXGISwapChain3_GetBuffer(sf->swapchain, i, &IID_ID3D12Resource, (void**)&t->t.res)))
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Puffer der Swapchain fehlt");
        t->tr = &t->t;
        t->width = w;
        t->height = h;
        t->format = sf->format;
        t->dxgi = dxgi_format(sf->format); /* sRGB: Sicht mit _SRGB auf den UNORM-Puffer (Flip-Modell) */
        t->usage = NHAL_GFX_TEXTURE_RENDER_TARGET | NHAL_GFX_TEXTURE_COPY_SRC;
        t->samples = 1;
        t->swapchain = true;
        t->sub.width0 = w;
        t->sub.height0 = h;
        t->sub.mips = t->sub.mip_count = t->sub.layers = t->sub.layer_count = 1;
        t->sub.dim = t->sub.view_dim = NHAL_GFX_DIM_2D;
        make_views(t);
    }
    sf->width = w;
    sf->height = h;
    sf->vsync = vsync;
    texture_destroy(sf->depth);
    sf->depth = NULL;
    if (c->depth_format != NHAL_GFX_FORMAT_NONE) {
        const nhal_gfx_texture_desc td = { w, h, c->depth_format, NHAL_GFX_TEXTURE_RENDER_TARGET, 1, 1, 1, NHAL_GFX_DIM_2D };
        const nhal_status s = texture_create(&td, &sf->depth);
        if (s.code) return s;
    }
    return nhal_status_ok();
}

static nhal_status surface_configure(nhal_gfx_surface* sf, uint32_t w, uint32_t h, bool vsync) {
    const nhal_gfx_surface_config c = { sizeof c, w, h, vsync, false, NHAL_GFX_FORMAT_NONE, NHAL_GFX_COLOR_SPACE_SRGB };
    return surface_configure_ex(sf, &c);
}

/* Flip-Modell mit FP16 und scRGB gibt es ab Windows 10 immer; DWM setzt es für SDR-Bildschirme um. */
static uint32_t surface_color_spaces(nhal_gfx_surface* sf) {
    if (!sf) return 0;
    return (1u << NHAL_GFX_COLOR_SPACE_SRGB) | (1u << NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR);
}

static float surface_headroom(nhal_gfx_surface* sf) {
    (void)sf;
    return 0.0f; /* DXGI nennt Leuchtdichten, aber keinen verlässlichen SDR-Weißpunkt */
}

static float surface_potential_headroom(nhal_gfx_surface* sf) {
    (void)sf;
    return 0.0f; /* unbekannt, wie surface_headroom */
}

static nhal_gfx_texture* surface_depth(nhal_gfx_surface* sf) { return sf ? sf->depth : NULL; }

static nhal_gfx_format surface_format(const nhal_gfx_surface* sf) { return sf ? sf->format : NHAL_GFX_FORMAT_NONE; }

static nhal_status surface_acquire(nhal_gfx_surface* sf, nhal_gfx_texture** out) {
    if (!sf || !out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Oberfläche oder out fehlt");
    *out = NULL;
    if (!sf->swapchain || !sf->images[0].t.res) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Oberfläche ist nicht konfiguriert");
    if (sf->current != UINT32_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vorherige Textur noch nicht präsentiert");
    const uint32_t index = IDXGISwapChain3_GetCurrentBackBufferIndex(sf->swapchain);
    if (index >= SWAP_BUFFERS) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Unerwarteter Puffer-Index der Swapchain");
    sf->current = index;
    *out = &sf->images[index];
    return nhal_status_ok();
}

static nhal_status surface_present(nhal_gfx_surface* sf) {
    if (!sf || sf->current == UINT32_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Textur zum Präsentieren");
    flush_uploads();
    const UINT flags = (!sf->vsync && V.tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    const HRESULT hr = IDXGISwapChain3_Present(sf->swapchain, sf->vsync ? 1u : 0u, flags);
    sf->current = UINT32_MAX;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "GPU-Gerät verloren (DEVICE_REMOVED)");
    return SUCCEEDED(hr) ? nhal_status_ok() : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Present fehlgeschlagen");
}

/* ── Gerät anlegen ─────────────────────────────────────────────────────── */

static bool env_on(const char* name) {
    char v[8];
    const DWORD n = GetEnvironmentVariableA(name, v, sizeof v);
    return n > 0 && n < sizeof v && v[0] == '1';
}

static void adapter_name(IDXGIAdapter1* a) {
    DXGI_ADAPTER_DESC1 d;
    memset(&d, 0, sizeof d);
    if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)))
        WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, V.name, (int)sizeof V.name - 1, NULL, NULL);
}

static nhal_status make_device(void) {
    const bool debug = env_on("NHAL_D3D12_DEBUG");
    if (debug) {
        ID3D12Debug* dbg = NULL;
        if (SUCCEEDED(D3D12GetDebugInterface(&IID_ID3D12Debug, (void**)&dbg))) {
            ID3D12Debug_EnableDebugLayer(dbg);
            release(dbg);
        }
    }
    if (FAILED(CreateDXGIFactory2(debug ? DXGI_CREATE_FACTORY_DEBUG : 0u, &IID_IDXGIFactory4, (void**)&V.factory)) &&
        FAILED(CreateDXGIFactory2(0u, &IID_IDXGIFactory4, (void**)&V.factory)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreateDXGIFactory2 fehlgeschlagen");
    if (!env_on("NHAL_D3D12_WARP")) {
        for (UINT i = 0;; ++i) {
            IDXGIAdapter1* a = NULL;
            if (IDXGIFactory4_EnumAdapters1(V.factory, i, &a) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 d;
            memset(&d, 0, sizeof d);
            IDXGIAdapter1_GetDesc1(a, &d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                SUCCEEDED(D3D12CreateDevice((IUnknown*)a, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void**)&V.dev))) {
                V.adapter = a;
                break;
            }
            release(a);
        }
    }
    if (!V.dev) { /* WARP: läuft überall, auch ohne GPU */
        IDXGIAdapter1* a = NULL;
        if (SUCCEEDED(IDXGIFactory4_EnumWarpAdapter(V.factory, &IID_IDXGIAdapter1, (void**)&a)) &&
            SUCCEEDED(D3D12CreateDevice((IUnknown*)a, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void**)&V.dev))) {
            V.adapter = a;
        } else {
            release(a);
            return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein D3D12-Gerät (weder GPU noch WARP)");
        }
    }
    adapter_name(V.adapter);
    if (debug && SUCCEEDED(ID3D12Device_QueryInterface(V.dev, &IID_ID3D12InfoQueue, (void**)&V.info_queue)))
        ID3D12InfoQueue_ClearStoredMessages(V.info_queue);
    D3D12_FEATURE_DATA_ARCHITECTURE arch;
    memset(&arch, 0, sizeof arch);
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_ARCHITECTURE, &arch, sizeof arch))) V.uma = arch.UMA != 0;
    /* Tiefen-Resolve über ResolveSubresourceRegion (MIN/MAX): nur mit Tier 2 der Sample-Positionen. */
    D3D12_FEATURE_DATA_D3D12_OPTIONS2 o2;
    memset(&o2, 0, sizeof o2);
    V.depth_resolve = 0;
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_D3D12_OPTIONS2, &o2, sizeof o2)) &&
        o2.ProgrammableSamplePositionsTier >= D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_2)
        V.depth_resolve = NHAL_GFX_DEPTH_RESOLVE(NHAL_GFX_RESOLVE_MIN) | NHAL_GFX_DEPTH_RESOLVE(NHAL_GFX_RESOLVE_MAX) |
                          NHAL_GFX_RESOLVE_INDEPENDENT;
    IDXGIFactory5* f5 = NULL;
    if (SUCCEEDED(IDXGIFactory4_QueryInterface(V.factory, &IID_IDXGIFactory5, (void**)&f5))) {
        BOOL allow = FALSE;
        if (SUCCEEDED(IDXGIFactory5_CheckFeatureSupport(f5, DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof allow)))
            V.tearing = allow != FALSE;
        release(f5);
    }
    D3D12_COMMAND_QUEUE_DESC qd;
    memset(&qd, 0, sizeof qd);
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(ID3D12Device_CreateCommandQueue(V.dev, &qd, &IID_ID3D12CommandQueue, (void**)&V.queue)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreateCommandQueue fehlgeschlagen");
    UINT64 freq = 0;
    if (SUCCEEDED(ID3D12CommandQueue_GetTimestampFrequency(V.queue, &freq)) && freq) V.timestamp_period = 1e9 / (double)freq;
    if (FAILED(ID3D12Device_CreateFence(V.dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void**)&V.fence)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreateFence fehlgeschlagen");
    V.fence_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!V.fence_event) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CreateEvent fehlgeschlagen");
    return nhal_status_ok();
}

static nhal_status make_heaps(void) {
    D3D12_DESCRIPTOR_HEAP_DESC d = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, VIEW_CHUNK * VIEW_CHUNKS,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    if (FAILED(ID3D12Device_CreateDescriptorHeap(V.dev, &d, &IID_ID3D12DescriptorHeap, (void**)&V.gpu_views)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Sichtbarer Deskriptor-Heap fehlt");
    d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    d.NumDescriptors = SMP_CHUNK * SMP_CHUNKS;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(V.dev, &d, &IID_ID3D12DescriptorHeap, (void**)&V.gpu_samplers)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Sichtbarer Sampler-Heap fehlt");
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(V.gpu_views, &V.gpu_views_cpu);
    ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(V.gpu_views, &V.gpu_views_gpu);
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(V.gpu_samplers, &V.gpu_samplers_cpu);
    ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(V.gpu_samplers, &V.gpu_samplers_gpu);
    V.view_stride = ID3D12Device_GetDescriptorHandleIncrementSize(V.dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    V.smp_stride = ID3D12Device_GetDescriptorHandleIncrementSize(V.dev, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    for (uint32_t i = 0; i < VIEW_CHUNKS; ++i) V.free_view_chunks[V.nfree_view_chunks++] = (uint16_t)(VIEW_CHUNKS - 1u - i);
    for (uint32_t i = 0; i < SMP_CHUNKS; ++i) V.free_smp_chunks[V.nfree_smp_chunks++] = (uint16_t)(SMP_CHUNKS - 1u - i);
    if (!cpu_heap_init(&V.views, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, CPU_VIEWS) ||
        !cpu_heap_init(&V.samplers, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, CPU_SAMPLERS) ||
        !cpu_heap_init(&V.rtvs, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, CPU_RTVS) ||
        !cpu_heap_init(&V.dsvs, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, CPU_DSVS))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "CPU-Deskriptor-Heaps fehlen");
    D3D12_INDIRECT_ARGUMENT_DESC arg;
    memset(&arg, 0, sizeof arg);
    D3D12_COMMAND_SIGNATURE_DESC sd = { 16, 1, &arg, 0 };
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    HRESULT hr = ID3D12Device_CreateCommandSignature(V.dev, &sd, NULL, &IID_ID3D12CommandSignature, (void**)&V.sig_draw);
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    sd.ByteStride = 20;
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandSignature(V.dev, &sd, NULL, &IID_ID3D12CommandSignature, (void**)&V.sig_draw_indexed);
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    sd.ByteStride = 12;
    if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandSignature(V.dev, &sd, NULL, &IID_ID3D12CommandSignature, (void**)&V.sig_dispatch);
    if (FAILED(hr)) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Befehlssignaturen für Indirect fehlen");
    return nhal_status_ok();
}

/* ── Für gfx.mesh_shader: DXC und gemeinsame Teile ─────────────────────── */

/* DXC (dxcompiler.dll, Shader-Modell 6.x) über COM ohne C++-Header: nur die
 * Methoden, die NHAL braucht, in der Reihenfolge der Vtabellen. */
typedef struct d_dxc_blob d_dxc_blob;
typedef struct d_dxc_blob_vtbl {
    HRESULT(STDMETHODCALLTYPE* QueryInterface)(d_dxc_blob*, REFIID, void**);
    ULONG(STDMETHODCALLTYPE* AddRef)(d_dxc_blob*);
    ULONG(STDMETHODCALLTYPE* Release)(d_dxc_blob*);
    LPVOID(STDMETHODCALLTYPE* GetBufferPointer)(d_dxc_blob*);
    SIZE_T(STDMETHODCALLTYPE* GetBufferSize)(d_dxc_blob*);
} d_dxc_blob_vtbl;
struct d_dxc_blob { const d_dxc_blob_vtbl* v; };

typedef struct d_dxc_result d_dxc_result;
typedef struct d_dxc_result_vtbl { /* IDxcOperationResult (IDxcResult erbt davon) */
    HRESULT(STDMETHODCALLTYPE* QueryInterface)(d_dxc_result*, REFIID, void**);
    ULONG(STDMETHODCALLTYPE* AddRef)(d_dxc_result*);
    ULONG(STDMETHODCALLTYPE* Release)(d_dxc_result*);
    HRESULT(STDMETHODCALLTYPE* GetStatus)(d_dxc_result*, HRESULT*);
    HRESULT(STDMETHODCALLTYPE* GetResult)(d_dxc_result*, d_dxc_blob**);
    HRESULT(STDMETHODCALLTYPE* GetErrorBuffer)(d_dxc_result*, d_dxc_blob**);
} d_dxc_result_vtbl;
struct d_dxc_result { const d_dxc_result_vtbl* v; };

typedef struct d_dxc_buffer { LPCVOID ptr; SIZE_T size; UINT encoding; } d_dxc_buffer;
typedef struct d_dxc_compiler d_dxc_compiler;
typedef struct d_dxc_compiler_vtbl { /* IDxcCompiler3 */
    HRESULT(STDMETHODCALLTYPE* QueryInterface)(d_dxc_compiler*, REFIID, void**);
    ULONG(STDMETHODCALLTYPE* AddRef)(d_dxc_compiler*);
    ULONG(STDMETHODCALLTYPE* Release)(d_dxc_compiler*);
    HRESULT(STDMETHODCALLTYPE* Compile)(d_dxc_compiler*, const d_dxc_buffer*, LPCWSTR*, UINT32, void*, REFIID, void**);
} d_dxc_compiler_vtbl;
struct d_dxc_compiler { const d_dxc_compiler_vtbl* v; };

typedef HRESULT(WINAPI* dxc_create_fn)(REFCLSID, REFIID, LPVOID*);
static const GUID k_clsid_dxc_compiler = { 0x73e22d93, 0xe6ce, 0x47f3, { 0xb5, 0xbf, 0xf0, 0x66, 0x4f, 0x39, 0xc1, 0xb0 } };
static const GUID k_iid_dxc_compiler3 = { 0x228b4687, 0x5a6a, 0x4730, { 0x90, 0x0c, 0x97, 0x02, 0xb2, 0x20, 0x3f, 0x54 } };
static const GUID k_iid_dxc_result = { 0x58346cda, 0xdde7, 0x4497, { 0x94, 0x61, 0x6f, 0x87, 0xaf, 0x5e, 0x06, 0x59 } };

static struct {
    bool tried;
    HMODULE dxil, dxc;
    d_dxc_compiler* compiler;
} D;

static void dxc_unload(void) {
    if (D.compiler) D.compiler->v->Release(D.compiler);
    if (D.dxc) FreeLibrary(D.dxc);
    if (D.dxil) FreeLibrary(D.dxil);
    memset(&D, 0, sizeof D);
}

/* dxcompiler.dll (und dxil.dll zum Signieren) über den normalen DLL-Suchpfad. */
static bool dxc_load(void) {
    if (D.tried) return D.compiler != NULL;
    D.tried = true;
    D.dxil = LoadLibraryW(L"dxil.dll"); /* ohne sie lehnt D3D12 ungesignierte DXIL-Shader ab */
    D.dxc = LoadLibraryW(L"dxcompiler.dll");
    const dxc_create_fn create = D.dxc ? (dxc_create_fn)(void*)GetProcAddress(D.dxc, "DxcCreateInstance") : NULL;
    if (!create || FAILED(create(&k_clsid_dxc_compiler, &k_iid_dxc_compiler3, (void**)&D.compiler))) D.compiler = NULL;
    return D.compiler != NULL;
}

nhal_status nhal_d3d_mesh_caps(void) {
    nhal_status s = not_ready();
    if (s.code) return s;
    D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_5 };
    if (FAILED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm)) ||
        sm.HighestShaderModel < D3D_SHADER_MODEL_6_5)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das D3D12-Gerät kann kein Shader-Modell 6.5");
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7;
    memset(&o7, 0, sizeof o7);
    if (FAILED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_D3D12_OPTIONS7, &o7, sizeof o7)) ||
        o7.MeshShaderTier == D3D12_MESH_SHADER_TIER_NOT_SUPPORTED)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das D3D12-Gerät kann keine Mesh-Shader (MeshShaderTier)");
    if (!dxc_load())
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "dxcompiler.dll fehlt – Mesh-Shader brauchen DXC (mit dxil.dll neben der App)");
    return nhal_status_ok();
}

nhal_status nhal_d3d_enable_sm66_compute(void) {
    nhal_status s = not_ready();
    if (s.code) return s;
    D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_6 };
    if (FAILED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm)) ||
        sm.HighestShaderModel < D3D_SHADER_MODEL_6_6)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das D3D12-Gerät kann kein Shader-Modell 6.6 (64-Bit-Atomics)");
    if (!dxc_load())
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "dxcompiler.dll fehlt – 64-Bit-Atomics brauchen DXC (mit dxil.dll neben der App)");
    g_sm66_compute = true;
    return nhal_status_ok();
}

void nhal_d3d_disable_sm66_compute(void) { g_sm66_compute = false; }

nhal_status nhal_d3d_compile_dxc(const nhal_gfx_shader* sh, const char* entry, int stage, const uint32_t threads[3],
                                 void** blob, D3D12_SHADER_BYTECODE* code) {
    *blob = NULL;
    memset(code, 0, sizeof *code);
    if (!sh || !entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder Einstiegspunkt fehlt");
    if (!valid_identifier(entry)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Einstiegspunkt ist kein gültiger Name");
    if (!dxc_load()) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "dxcompiler.dll fehlt");
    static const wchar_t* const k_targets[4] = { L"as_6_5", L"ms_6_5", L"ps_6_5", L"cs_6_5" };
    const wchar_t* const target = stage == 3 && g_sm66_compute ? L"cs_6_6" : k_targets[stage];
    static const wchar_t* const k_stages[4] = { L"NHAL_STAGE_OBJECT=1", L"NHAL_STAGE_MESH=1", L"NHAL_STAGE_FRAGMENT=1",
                                                 L"NHAL_STAGE_COMPUTE=1" };
    wchar_t wentry[80], entry_macro[96], size_macro[80];
    MultiByteToWideChar(CP_UTF8, 0, entry, -1, wentry, 80);
    _snwprintf(entry_macro, 96, L"NHAL_ENTRY_%ls=1", wentry);
    entry_macro[95] = 0;
    LPCWSTR args[16];
    UINT32 n = 0;
    args[n++] = L"-T";
    args[n++] = target;
    args[n++] = L"-E";
    args[n++] = wentry;
    args[n++] = L"-D";
    args[n++] = k_stages[stage];
    args[n++] = L"-D";
    args[n++] = entry_macro;
    if (threads) {
        _snwprintf(size_macro, 80, L"NHAL_WORKGROUP_SIZE=%u,%u,%u", threads[0], threads[1], threads[2]);
        size_macro[79] = 0;
        args[n++] = L"-D";
        args[n++] = size_macro;
    }
    args[n++] = L"-O3";
    const d_dxc_buffer src = { sh->hlsl, sh->bytes - 1u, 65001u /* UTF-8 */ };
    d_dxc_result* res = NULL;
    HRESULT hr = D.compiler->v->Compile(D.compiler, &src, args, n, NULL, &k_iid_dxc_result, (void**)&res);
    HRESULT status = hr;
    if (SUCCEEDED(hr) && res) res->v->GetStatus(res, &status);
    if (FAILED(hr) || FAILED(status)) {
        d_dxc_blob* err = NULL;
        if (res) res->v->GetErrorBuffer(res, &err);
        char msg[256];
        const char* text = err && err->v->GetBufferSize(err) ? (const char*)err->v->GetBufferPointer(err) : "unbekannter Fehler";
        snprintf(msg, sizeof msg, "HLSL/DXC (%s): %s", entry, text);
        push_error(msg);
        if (err) err->v->Release(err);
        if (res) res->v->Release(res);
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "HLSL ließ sich mit DXC nicht übersetzen (Details: take_error)");
    }
    d_dxc_blob* out = NULL;
    res->v->GetResult(res, &out);
    res->v->Release(res);
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "DXC lieferte keinen Code");
    *blob = out;
    code->pShaderBytecode = out->v->GetBufferPointer(out);
    code->BytecodeLength = out->v->GetBufferSize(out);
    return nhal_status_ok();
}

void nhal_d3d_release_blob(void* blob) {
    if (blob) ((d_dxc_blob*)blob)->v->Release((d_dxc_blob*)blob);
}

ID3D12Device* nhal_d3d_device(void) { return V.dev; }
void* nhal_d3d_alloc(size_t size) { return zalloc(size); }
void nhal_d3d_free(void* p, size_t size) { zfree(p, size); }
void nhal_d3d_push_error(const char* msg) { push_error(msg); }
void nhal_d3d_free_pipeline(nhal_gfx_pipeline* p) { free_pipeline(p); }
nhal_status nhal_d3d_make_root(nhal_gfx_pipeline* p) { return make_root(p, false); }
void nhal_d3d_layouts_of(const nhal_gfx_group_layout* const in[NHAL_GFX_MAX_GROUPS], const nhal_gfx_layout* out[NHAL_GFX_MAX_GROUPS]) {
    layouts_of(in, out);
}
void nhal_d3d_record(nhal_gfx_pass* p, nhal_status s) { record(p->owner, s); }
ID3D12GraphicsCommandList* nhal_d3d_ready_mesh(nhal_gfx_pass* p) {
    return ready_to_draw(p, D_MESH) ? p->owner->L->cl : NULL;
}

nhal_status nhal_d3d_ray_caps(void) {
    nhal_status s = not_ready();
    if (s.code) return s;
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5;
    memset(&o5, 0, sizeof o5);
    if (FAILED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5)) ||
        o5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das D3D12-Gerät kann kein Inline-Raytracing (RaytracingTier 1.1)");
    D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_5 };
    if (FAILED(ID3D12Device_CheckFeatureSupport(V.dev, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm)) ||
        sm.HighestShaderModel < D3D_SHADER_MODEL_6_5)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das D3D12-Gerät kann kein Shader-Modell 6.5");
    if (!dxc_load())
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "dxcompiler.dll fehlt – Ray Queries brauchen DXC (mit dxil.dll neben der App)");
    return nhal_status_ok();
}

nhal_status nhal_d3d_fixed_buffer(uint64_t size, D3D12_RESOURCE_STATES state, ID3D12Resource** out) {
    D3D12_HEAP_PROPERTIES hp;
    memset(&hp, 0, sizeof hp);
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    const D3D12_RESOURCE_DESC d = buffer_desc(size, true);
    if (FAILED(ID3D12Device_CreateCommittedResource(V.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, state, NULL, &IID_ID3D12Resource,
                                                    (void**)out)))
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein GPU-Speicher für die Beschleunigungsstruktur");
    return nhal_status_ok();
}

nhal_gfx_buffer* nhal_d3d_temp_buffer(uint64_t size, bool host) {
    nhal_gfx_buffer* b = (nhal_gfx_buffer*)zalloc(sizeof *b);
    if (!b) return NULL;
    if (make_buffer_res(size, host, !host, b).code || (host && !b->mapped)) {
        release(b->t.res);
        zfree(b, sizeof *b);
        return NULL;
    }
    return b;
}

void nhal_d3d_drop_buffer(nhal_gfx_buffer* b) {
    if (b) drop_buffer(b);
}

void nhal_d3d_drop_resource(ID3D12Resource* r) {
    if (!r) return;
    garbage g = empty_garbage();
    g.object = (IUnknown*)r;
    trash(g);
}

ID3D12GraphicsCommandList* nhal_d3d_outside_pass(nhal_gfx_commands* c, const char* what) {
    if (!c) return NULL;
    if (c->pass.kind != D_PASS_NONE) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, what));
        return NULL;
    }
    return c->L->cl;
}

void nhal_d3d_record_commands(nhal_gfx_commands* c, nhal_status s) { record(c, s); }
void nhal_d3d_use(nhal_gfx_commands* c, nhal_gfx_buffer* b, D3D12_RESOURCE_STATES state) { use(c->L, &b->t, state); }
void nhal_d3d_uav_barrier(nhal_gfx_commands* c) { uav_barrier(c->L); }

void nhal_d3d_set_accel(nhal_gfx_pass* p, uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS va) {
    if (!check_slot(p, slot)) return;
    p->slots[slot] = nhal_gfx_slot_accel();
    memset(&p->res[slot], 0, sizeof p->res[slot]);
    p->res[slot].accel = va;
    p->dirty = true;
}

/* ── Mip-Stufen erzeugen (gemeinsam, siehe common/gfx/mipgen.h) ───────── */

#include "common/gfx/mipgen.h"

static nhal_gfx_mipgen g_mipgen;
static const nhal_gfx_mipgen_ops k_mipgen_ops = {
    shader_create, shader_destroy, sampler_create, sampler_destroy, render_pipeline_create, pipeline_destroy,
    texture_view_create, texture_destroy, render_pass_begin, pass_set_pipeline, pass_set_texture, pass_set_sampler,
    pass_draw, pass_end,
};

static void commands_generate_mipmaps(nhal_gfx_commands* c, nhal_gfx_texture* t) {
    if (!c) return;
    if (!t) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur fehlt"));
        return;
    }
    const nhal_status s = nhal_gfx_mipgen_run(&g_mipgen, &k_mipgen_ops, c, t, &t->sub, t->format, t->usage, t->samples);
    if (s.code) record(c, s);
}

static void feature_shutdown(void);

static nhal_status feature_init(const nhal_allocator* allocator) {
    memset(&V, 0, sizeof V);
    V.alloc = allocator;
    InitializeCriticalSection(&V.error_lock);
    V.error_lock_ready = true;
    V.compiler_dll = LoadLibraryW(L"d3dcompiler_47.dll");
    V.compile = V.compiler_dll ? (compile_fn)(void*)GetProcAddress(V.compiler_dll, "D3DCompile") : NULL;
    nhal_status s = make_device();
    if (!s.code) s = make_heaps();
    if (s.code) {
        feature_shutdown();
        return s;
    }
    if (!V.compile) push_error("d3dcompiler_47.dll fehlt – HLSL-Shader gehen nicht");
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    nhal_gfx_mipgen_free(&g_mipgen, &k_mipgen_ops);
    dxc_unload();
    if (V.dev) {
        flush_uploads();
        if (V.fence) wait_idle();
        for (uint32_t i = 0; i < V.nreads; ++i) drop_buffer(V.reads[i].staging);
        V.nreads = 0;
        collect_lists();
        for (uint32_t i = 0; i < V.ntrash; ++i) destroy_garbage(&V.trash[i]);
        V.ntrash = 0;
        for (uint32_t i = 0; i < V.nbusy_lists; ++i) destroy_list(V.busy_lists[i]);
        for (uint32_t i = 0; i < V.nfree_lists; ++i) destroy_list(V.free_lists[i]);
        for (uint32_t i = 0; i < V.nfree_pages; ++i) release(V.free_pages[i].res);
    }
    release(V.sig_draw);
    release(V.sig_draw_indexed);
    release(V.sig_dispatch);
    cpu_heap_free_all(&V.views);
    cpu_heap_free_all(&V.samplers);
    cpu_heap_free_all(&V.rtvs);
    cpu_heap_free_all(&V.dsvs);
    release(V.gpu_views);
    release(V.gpu_samplers);
    release(V.fence);
    if (V.fence_event) CloseHandle(V.fence_event);
    release(V.queue);
    release(V.info_queue);
    release(V.dev);
    release(V.adapter);
    release(V.factory);
    if (V.compiler_dll) FreeLibrary(V.compiler_dll);
    zfree(V.trash, (size_t)V.cap_trash * sizeof(garbage));
    zfree(V.reads, (size_t)V.cap_reads * sizeof(read_request));
    zfree(V.pending, (size_t)V.cap_pending * sizeof(user_serial));
    zfree(V.busy_lists, (size_t)V.cap_busy_lists * sizeof(d_list*));
    zfree(V.free_lists, (size_t)V.cap_free_lists * sizeof(d_list*));
    zfree(V.free_pages, (size_t)V.cap_free_pages * sizeof(d_page));
    if (V.error_lock_ready) DeleteCriticalSection(&V.error_lock);
    const nhal_allocator* a = V.alloc;
    memset(&V, 0, sizeof V);
    V.alloc = a;
}

static const nhal_gfx_device_v2 table = {
    sizeof(nhal_gfx_device_v2),
    gfx_ready, gfx_poll, gfx_info, gfx_take_error,
    buffer_create, buffer_destroy, buffer_write, buffer_read, buffer_mapped,
    texture_create, texture_destroy, texture_write,
    sampler_create, sampler_destroy,
    shader_create, shader_destroy,
    group_layout_create, group_layout_destroy, group_create, group_destroy,
    render_pipeline_create, compute_pipeline_create, pipeline_destroy,
    query_set_create, query_set_destroy,
    commands_begin, commands_submit, gfx_completed, gfx_wait,
    commands_copy_buffer, commands_copy_texture_to_buffer, commands_resolve_queries,
    render_pass_begin, compute_pass_begin, pass_end,
    pass_set_pipeline, pass_set_buffer, pass_set_texture, pass_set_sampler, pass_set_group, pass_set_constants,
    pass_set_vertex_buffer, pass_set_index_buffer, pass_set_viewport, pass_set_scissor,
    pass_draw, pass_draw_indexed, pass_draw_indirect, pass_draw_indexed_indirect,
    pass_dispatch, pass_dispatch_indirect, pass_begin_occlusion, pass_end_occlusion,
    surface_create, surface_destroy, surface_configure, surface_format, surface_acquire, surface_present,
    texture_view_create, texture_write_level, pass_set_stencil_reference, pass_barrier,
    fence_create, fence_destroy, commands_signal_fence, fence_status, fence_wait, fence_reset,
    group_pool_create, group_pool_reset, group_pool_destroy,
    surface_configure_ex, surface_depth, commands_generate_mipmaps, depth_resolve_support, format_support,
    surface_color_spaces, surface_headroom, surface_potential_headroom,
};

const nhal_feature_impl nhal_impl_gfx_device = { 2u, feature_init, feature_shutdown, &table };
