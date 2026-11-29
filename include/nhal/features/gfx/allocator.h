/*
 * gfx.allocator, Version 1: GPU-Speicher in großen Puffern unterteilen.
 *
 * Plattformunabhängig auf gfx.device (Version 2). Zwei Werkzeuge:
 *
 *   Heap: langlebige Bereiche (Meshes, Materialdaten). Große Puffer (Blöcke)
 *         werden in Bereiche mit Ausrichtung unterteilt; freie Nachbarn
 *         wachsen wieder zusammen. Größer als ein Block → eigener Puffer.
 *         heap_free_after() gibt erst frei, wenn die GPU die Seriennummer
 *         erreicht hat (completed()) – passend zu Frames in Flight. Ein
 *         späteres heap_free() desselben Bereichs gibt sofort frei und nimmt
 *         ihn aus der Warteliste.
 *   Ring: kurzlebige Daten pro Frame (Uniforms, dynamische Vertices).
 *         ring_alloc() schiebt sich durch einen Puffer; ring_end_frame(serial)
 *         schließt den Frame ab, sein Bereich wird wieder frei, sobald die GPU
 *         die Nummer erreicht hat. Ist der Ring voll, liefert ring_alloc
 *         NHAL_ERR_BUSY (zu viele Frames in Flight oder Ring zu klein).
 *
 * Ein Bereich ist (buffer, offset, size): direkt nutzbar mit buffer_write,
 * pass_set_buffer, pass_set_vertex_buffer usw. Für Uniform- und Storage-
 * Bindungen align = 256 wählen (Ausrichtung von gfx.device).
 *
 * Threads: wie gfx.device – alle Aufrufe aus einem Thread.
 */
#ifndef NHAL_FEATURES_GFX_ALLOCATOR_H
#define NHAL_FEATURES_GFX_ALLOCATOR_H

#include "nhal/features/gfx/device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nhal_gfx_heap nhal_gfx_heap;
typedef struct nhal_gfx_ring nhal_gfx_ring;

typedef struct nhal_gfx_range {
    nhal_gfx_buffer* buffer;
    uint64_t offset;
    uint64_t size;
    uint32_t id; /* Heap: Kennung für free; Ring: 0 */
} nhal_gfx_range;

typedef struct nhal_gfx_heap_desc {
    uint64_t block_size; /* 0 = 4 MiB; Vielfaches von 256 */
    uint32_t usage;      /* NHAL_GFX_BUFFER_* für alle Blöcke */
    uint32_t max_blocks; /* 0 = unbegrenzt */
} nhal_gfx_heap_desc;

typedef struct nhal_gfx_heap_stats {
    uint32_t blocks;
    uint32_t allocations;
    uint32_t pending_frees; /* heap_free_after, GPU noch nicht so weit */
    uint64_t reserved;      /* Summe der Blockgrößen */
    uint64_t used;
    uint64_t largest_free;  /* größter zusammenhängender freier Bereich */
} nhal_gfx_heap_stats;

typedef struct nhal_gfx_ring_desc {
    uint64_t size;  /* Vielfaches von 256 */
    uint32_t usage; /* NHAL_GFX_BUFFER_* */
} nhal_gfx_ring_desc;

typedef struct nhal_gfx_allocator_v1 {
    uint32_t struct_size;

    nhal_status (*heap_create)(const nhal_gfx_device_v2* device, const nhal_gfx_heap_desc* desc, nhal_gfx_heap** out);
    void (*heap_destroy)(nhal_gfx_heap* heap); /* gibt alle Blöcke frei */
    /* align: Zweierpotenz 4..65536. */
    nhal_status (*heap_alloc)(nhal_gfx_heap* heap, uint64_t size, uint64_t align, nhal_gfx_range* out);
    void (*heap_free)(nhal_gfx_heap* heap, const nhal_gfx_range* range);
    void (*heap_free_after)(nhal_gfx_heap* heap, const nhal_gfx_range* range, uint64_t serial);
    void (*heap_stats)(nhal_gfx_heap* heap, nhal_gfx_heap_stats* out);

    nhal_status (*ring_create)(const nhal_gfx_device_v2* device, const nhal_gfx_ring_desc* desc, nhal_gfx_ring** out);
    void (*ring_destroy)(nhal_gfx_ring* ring);
    nhal_status (*ring_alloc)(nhal_gfx_ring* ring, uint64_t size, uint64_t align, nhal_gfx_range* out);
    /* serial: Nummer des commands_submit, das die Daten dieses Frames nutzt. */
    void (*ring_end_frame)(nhal_gfx_ring* ring, uint64_t serial);
    uint64_t (*ring_used)(nhal_gfx_ring* ring);
} nhal_gfx_allocator_v1;

static inline const nhal_gfx_allocator_v1* nhal_get_gfx_allocator_v1(const nhal_context* ctx) {
    return (const nhal_gfx_allocator_v1*)nhal_get(ctx, NHAL_FEATURE_GFX_ALLOCATOR, 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX_ALLOCATOR_H */
