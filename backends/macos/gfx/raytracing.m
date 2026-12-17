/*
 * gfx.raytracing – macOS (Metal, MTLAccelerationStructure).
 * Teilt Gerät und Strukturen mit gfx.device (macos/gfx/metal.h).
 */
#include "nhal/features/gfx/raytracing.h"
#include "macos/gfx/metal.h"
#include "common/gfx/raytracing_check.h"

#import <Foundation/Foundation.h>
#include <string.h>

#define MAX_INSTANCES 65536u

struct nhal_gfx_accel {
    bool top;
    bool built;
    uint32_t max_instances;
    __strong id<MTLAccelerationStructure> mtl;
    __strong MTLPrimitiveAccelerationStructureDescriptor* blas_desc;
    __strong NSArray<id<MTLAccelerationStructure>>* blases; /* TLAS: beim letzten Bau benutzte BLAS */
    NSUInteger scratch, refit_scratch;
    bool allow_update;
    uint32_t last_count;     /* TLAS: Instanzen beim letzten Bau */
    const void** last_blas;  /* TLAS mit allow_update: BLAS je Instanz (max_instances Einträge) */
};

static void record(nhal_gfx_commands* c, nhal_status s) { nhal_mtl_record(c, s); }

static nhal_status make_accel(MTLAccelerationStructureDescriptor* d, nhal_gfx_accel* a) {
    const MTLAccelerationStructureSizes sizes = [nhal_mtl.device accelerationStructureSizesWithDescriptor:d];
    a->mtl = [nhal_mtl.device newAccelerationStructureWithSize:sizes.accelerationStructureSize];
    a->scratch = sizes.buildScratchBufferSize;
    a->refit_scratch = sizes.refitScratchBufferSize;
    if (!a->mtl) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Metal konnte die Beschleunigungsstruktur nicht anlegen");
    return nhal_status_ok();
}

static void free_accel(nhal_gfx_accel* a) {
    @autoreleasepool {
        if (a->last_blas) nhal_mtl_free((void*)a->last_blas, sizeof(void*) * a->max_instances);
        a->mtl = nil;
        a->blas_desc = nil;
        a->blases = nil;
        nhal_mtl_free(a, sizeof *a);
    }
}

static nhal_status blas_create(const nhal_gfx_blas_desc* d, nhal_gfx_accel** out) {
    @autoreleasepool {
        if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
        *out = NULL;
        const char* why = nhal_rt_check_blas(d);
        if (why) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why);
        MTLAccelerationStructureGeometryDescriptor* gd = nil;
        if (d->aabbs) {
            MTLAccelerationStructureBoundingBoxGeometryDescriptor* box =
                [MTLAccelerationStructureBoundingBoxGeometryDescriptor descriptor];
            box.boundingBoxBuffer = d->aabbs->mtl;
            box.boundingBoxBufferOffset = (NSUInteger)d->aabb_offset;
            box.boundingBoxStride = d->aabb_stride;
            box.boundingBoxCount = d->aabb_count;
            gd = box;
        } else {
            MTLAccelerationStructureTriangleGeometryDescriptor* geo = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
            geo.vertexBuffer = d->vertices->mtl;
            geo.vertexBufferOffset = (NSUInteger)d->vertex_offset;
            geo.vertexStride = d->vertex_stride;
            if (d->indices) {
                geo.indexBuffer = d->indices->mtl;
                geo.indexBufferOffset = (NSUInteger)d->index_offset;
                geo.indexType = d->index_format == NHAL_GFX_INDEX_UINT32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
            }
            geo.triangleCount = d->triangle_count;
            gd = geo;
        }
        gd.opaque = d->opaque;
        MTLPrimitiveAccelerationStructureDescriptor* pd = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
        pd.geometryDescriptors = @[ gd ];
        if (d->allow_update) pd.usage = MTLAccelerationStructureUsageRefit;
        nhal_gfx_accel* a = (nhal_gfx_accel*)nhal_mtl_alloc(sizeof *a);
        if (!a) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die BLAS");
        a->allow_update = d->allow_update;
        a->blas_desc = pd;
        const nhal_status s = make_accel(pd, a);
        if (s.code) {
            free_accel(a);
            return s;
        }
        *out = a;
        return nhal_status_ok();
    }
}

/* Immer mit eigener ID je Instanz (ohne instance_ids = Position). */
static MTLInstanceAccelerationStructureDescriptor* tlas_descriptor(uint32_t count, bool update) {
    MTLInstanceAccelerationStructureDescriptor* d = [MTLInstanceAccelerationStructureDescriptor descriptor];
    d.instanceCount = count;
    d.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
    if (update) d.usage = MTLAccelerationStructureUsageRefit;
    return d;
}

static nhal_status tlas_create(const nhal_gfx_tlas_desc* d, nhal_gfx_accel** out) {
    @autoreleasepool {
        if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
        *out = NULL;
        if (!d->max_instances || d->max_instances > MAX_INSTANCES)
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "max_instances: 1..65536");
        nhal_gfx_accel* a = (nhal_gfx_accel*)nhal_mtl_alloc(sizeof *a);
        if (!a) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLAS");
        a->top = true;
        a->max_instances = d->max_instances;
        a->allow_update = d->allow_update;
        if (d->allow_update) {
            a->last_blas = (const void**)nhal_mtl_alloc(sizeof(void*) * d->max_instances);
            if (!a->last_blas) {
                free_accel(a);
                return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLAS");
            }
        }
        const nhal_status s = make_accel(tlas_descriptor(d->max_instances, d->allow_update), a);
        if (s.code) {
            free_accel(a);
            return s;
        }
        *out = a;
        return nhal_status_ok();
    }
}

static void accel_destroy(nhal_gfx_accel* a) {
    if (a) free_accel(a); /* läuft noch Arbeit, hält Metal die Struktur selbst fest */
}

/* Bereitet die Liste auf einen Bau vor: kein offener Pass, Blit-Encoder beendet. */
static bool begin_build(nhal_gfx_commands* c) {
    @autoreleasepool {
        if (!c) return false;
        if (c->pass.kind != NHAL_MTL_PASS_NONE) {
            record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bauen geht nicht in einem offenen Pass"));
            return false;
        }
        if (c->blit) {
            [c->blit endEncoding];
            c->blit = nil;
        }
        return true;
    }
}

static void build(nhal_gfx_commands* c, nhal_gfx_accel* a, MTLAccelerationStructureDescriptor* d) {
    @autoreleasepool {
        id<MTLBuffer> scratch = [nhal_mtl.device newBufferWithLength:a->scratch ? a->scratch : 16u
                                                             options:MTLResourceStorageModePrivate];
        id<MTLAccelerationStructureCommandEncoder> enc = [c->cb accelerationStructureCommandEncoder];
        [enc buildAccelerationStructure:a->mtl descriptor:d scratchBuffer:scratch scratchBufferOffset:0];
        [enc endEncoding];
        a->built = true;
    }
}

static void refit(nhal_gfx_commands* c, nhal_gfx_accel* a, MTLAccelerationStructureDescriptor* d) {
    @autoreleasepool {
        id<MTLBuffer> scratch = [nhal_mtl.device newBufferWithLength:a->refit_scratch ? a->refit_scratch : 16u
                                                             options:MTLResourceStorageModePrivate];
        id<MTLAccelerationStructureCommandEncoder> enc = [c->cb accelerationStructureCommandEncoder];
        [enc refitAccelerationStructure:a->mtl descriptor:d destination:nil scratchBuffer:scratch scratchBufferOffset:0];
        [enc endEncoding];
    }
}

static void commands_refit_blas(nhal_gfx_commands* c, nhal_gfx_accel* a) {
    if (!c) return;
    if (!a || a->top || !a->allow_update || !a->built) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "refit_blas braucht eine gebaute BLAS mit allow_update"));
        return;
    }
    if (!begin_build(c)) return;
    refit(c, a, a->blas_desc);
}

static void commands_build_blas(nhal_gfx_commands* c, nhal_gfx_accel* a) {
    if (!c) return;
    if (!a || a->top) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "build_blas braucht eine BLAS"));
        return;
    }
    if (!begin_build(c)) return;
    build(c, a, a->blas_desc);
}

static void commands_build_tlas_ex(nhal_gfx_commands* c, nhal_gfx_accel* t, const nhal_gfx_tlas_build* b) {
    @autoreleasepool {
        if (!c) return;
        if (!t || !t->top) {
            record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "build_tlas braucht eine TLAS"));
            return;
        }
        const char* why = nhal_rt_check_build(b, t->max_instances);
        if (!why && b->refit) why = nhal_rt_check_refit(t->allow_update, t->built, t->last_count, t->last_blas, b);
        if (why) {
            record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why));
            return;
        }
        const nhal_gfx_instance* in = b->instances;
        const uint32_t n = b->count;
        NSMutableArray<id<MTLAccelerationStructure>>* blases = [NSMutableArray array];
        NSMutableData* data = [NSMutableData dataWithLength:sizeof(MTLAccelerationStructureUserIDInstanceDescriptor) * n];
        MTLAccelerationStructureUserIDInstanceDescriptor* out = (MTLAccelerationStructureUserIDInstanceDescriptor*)data.mutableBytes;
        for (uint32_t i = 0; i < n; ++i) {
            const nhal_gfx_accel* bl = in[i].blas;
            if (!bl || bl->top || !bl->built) {
                record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Instanz ohne gebaute BLAS (erst build_blas)"));
                return;
            }
            NSUInteger index = [blases indexOfObjectIdenticalTo:bl->mtl];
            if (index == NSNotFound) {
                index = blases.count;
                [blases addObject:bl->mtl];
            }
            for (int col = 0; col < 4; ++col) { /* MTLPackedFloat4x3: vier Spalten zu je drei Zeilen */
                out[i].transformationMatrix.columns[col].x = in[i].transform[0 * 4 + col];
                out[i].transformationMatrix.columns[col].y = in[i].transform[1 * 4 + col];
                out[i].transformationMatrix.columns[col].z = in[i].transform[2 * 4 + col];
            }
            out[i].options = MTLAccelerationStructureInstanceOptionNone;
            out[i].mask = in[i].mask ? (in[i].mask & 0xFFu) : 0xFFu;
            out[i].intersectionFunctionTableOffset = 0;
            out[i].accelerationStructureIndex = (uint32_t)index;
            out[i].userID = b->instance_ids ? b->instance_ids[i] : i;
        }
        if (!begin_build(c)) return;
        MTLInstanceAccelerationStructureDescriptor* d = tlas_descriptor(n, t->allow_update);
        d.instancedAccelerationStructures = blases;
        d.instanceDescriptorBuffer = [nhal_mtl.device newBufferWithBytes:data.bytes length:data.length
                                                                 options:MTLResourceStorageModeShared];
        t->blases = blases;
        if (b->refit) {
            refit(c, t, d);
            return;
        }
        build(c, t, d);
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
    @autoreleasepool {
        if (!p) return;
        if (p->kind == NHAL_MTL_PASS_NONE) {
            record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pass ist schon beendet"));
            return;
        }
        if (!t || !t->top || !t->built || slot >= NHAL_GFX_MAX_BUFFER_SLOTS) {
            record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT,
                                               "pass_set_tlas braucht eine gebaute TLAS und einen Puffer-Slot unter 26"));
            return;
        }
        p->applied[slot] = NULL;
        p->slots[slot] = nhal_gfx_slot_accel();
        if (p->compute) {
            [p->compute setAccelerationStructure:t->mtl atBufferIndex:slot];
            for (id<MTLAccelerationStructure> b in t->blases) [p->compute useResource:b usage:MTLResourceUsageRead];
            return;
        }
        [p->render setVertexAccelerationStructure:t->mtl atBufferIndex:slot];
        [p->render setFragmentAccelerationStructure:t->mtl atBufferIndex:slot];
        for (id<MTLAccelerationStructure> b in t->blases)
            [p->render useResource:b usage:MTLResourceUsageRead stages:MTLRenderStageVertex | MTLRenderStageFragment];
    }
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator; /* Speicher kommt über gfx.device */
    if (!nhal_mtl.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Metal-Gerät");
    if (!nhal_mtl.device.supportsRaytracing)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Diese GPU kann kein Raytracing (supportsRaytracing)");
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_gfx_raytracing_v1 table = {
    sizeof(nhal_gfx_raytracing_v1), blas_create, tlas_create, accel_destroy,
    commands_build_blas, commands_build_tlas, pass_set_tlas,
    commands_refit_blas, commands_build_tlas_ex,
};

const nhal_feature_impl nhal_impl_gfx_raytracing = { 1u, feature_init, feature_shutdown, &table };
