/*
 * gfx.raytracing – Vulkan (VK_KHR_acceleration_structure, VK_KHR_ray_query).
 * Teilt Gerät und Strukturen mit gfx.device (vulkan/gfx/vk.h).
 *
 * Eine BLAS merkt sich die Geräteadressen ihrer Vertex- und Index-Puffer; die
 * Puffer müssen bis zum Bau leben. Scratch- und Instanzpuffer entstehen je Bau
 * und werden frei, sobald die GPU fertig ist.
 */
#define _GNU_SOURCE

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

#include "nhal/features/gfx/raytracing.h"
#include "vulkan/gfx/vk.h"

#include <string.h>

#define MAX_INSTANCES 65536u

struct nhal_gfx_accel {
    bool top, built;
    uint32_t max_instances;
    VkAccelerationStructureKHR as;
    nhal_gfx_buffer storage;
    VkDeviceSize scratch;
    VkAccelerationStructureGeometryKHR geometry; /* BLAS */
    uint32_t primitives;
};

static void record(nhal_gfx_commands* c, nhal_status s) { nhal_vk_record(c, s); }

static nhal_status make_as(nhal_gfx_accel* a, VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR* geo,
                           uint32_t primitives) {
    VkAccelerationStructureBuildGeometryInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    info.type = type;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = geo;
    VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    nhal_vk.as_sizes(nhal_vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &sizes);
    nhal_status s = nhal_vk_make_buffer(sizes.accelerationStructureSize,
                                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                        false, &a->storage);
    if (s.code) return s;
    VkAccelerationStructureCreateInfoKHR ci = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
    ci.buffer = a->storage.buf;
    ci.size = sizes.accelerationStructureSize;
    ci.type = type;
    if (nhal_vk.as_create(nhal_vk.device, &ci, NULL, &a->as) != VK_SUCCESS) {
        nhal_vk_drop_buffer(&a->storage);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkCreateAccelerationStructureKHR fehlgeschlagen");
    }
    a->scratch = sizes.buildScratchSize;
    return nhal_status_ok();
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
    nhal_gfx_accel* a = (nhal_gfx_accel*)nhal_vk_alloc(sizeof *a);
    if (!a) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die BLAS");
    VkAccelerationStructureGeometryKHR* g = &a->geometry;
    g->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    g->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g->flags = d->opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
    VkAccelerationStructureGeometryTrianglesDataKHR* t = &g->geometry.triangles;
    t->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t->vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t->vertexData.deviceAddress = nhal_vk_address(d->vertices->buf) + d->vertex_offset;
    t->vertexStride = d->vertex_stride;
    t->maxVertex = d->vertex_count - 1u;
    if (d->indices) {
        t->indexType = d->index_format == NHAL_GFX_INDEX_UINT32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        t->indexData.deviceAddress = nhal_vk_address(d->indices->buf) + d->index_offset;
    } else {
        t->indexType = VK_INDEX_TYPE_NONE_KHR;
    }
    a->primitives = d->triangle_count;
    const nhal_status s = make_as(a, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, g, a->primitives);
    if (s.code) {
        nhal_vk_free(a, sizeof *a);
        return s;
    }
    *out = a;
    return nhal_status_ok();
}

static VkAccelerationStructureGeometryKHR instance_geometry(VkDeviceAddress data) {
    VkAccelerationStructureGeometryKHR g = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
    g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    g.geometry.instances.data.deviceAddress = data;
    return g;
}

static nhal_status tlas_create(const nhal_gfx_tlas_desc* d, nhal_gfx_accel** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    if (!d->max_instances || d->max_instances > MAX_INSTANCES) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "max_instances: 1..65536");
    nhal_gfx_accel* a = (nhal_gfx_accel*)nhal_vk_alloc(sizeof *a);
    if (!a) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die TLAS");
    a->top = true;
    a->max_instances = d->max_instances;
    const VkAccelerationStructureGeometryKHR g = instance_geometry(0);
    const nhal_status s = make_as(a, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &g, d->max_instances);
    if (s.code) {
        nhal_vk_free(a, sizeof *a);
        return s;
    }
    *out = a;
    return nhal_status_ok();
}

static void accel_destroy(nhal_gfx_accel* a) {
    if (!a) return;
    nhal_vk_drop_accel(a->as);
    nhal_vk_drop_buffer(&a->storage);
    nhal_vk_free(a, sizeof *a);
}

static bool begin_build(nhal_gfx_commands* c) {
    if (!c) return false;
    if (c->pass.kind != VK_PASS_NONE) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bauen geht nicht in einem offenen Pass"));
        return false;
    }
    return true;
}

/* Baut a mit geo; Scratch-Puffer lebt bis nach dem Abschicken. */
static void build(nhal_gfx_commands* c, nhal_gfx_accel* a, VkAccelerationStructureTypeKHR type,
                  const VkAccelerationStructureGeometryKHR* geo, uint32_t primitives) {
    nhal_gfx_buffer scratch;
    memset(&scratch, 0, sizeof scratch);
    const VkDeviceSize align = nhal_vk.scratch_align;
    if (nhal_vk_make_buffer(a->scratch + align, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            false, &scratch)
            .code) {
        record(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Scratch-Puffer"));
        return;
    }
    const VkDeviceAddress base = nhal_vk_address(scratch.buf);
    VkAccelerationStructureBuildGeometryInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    info.type = type;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.dstAccelerationStructure = a->as;
    info.geometryCount = 1;
    info.pGeometries = geo;
    info.scratchData.deviceAddress = (base + align - 1u) & ~(align - 1u);
    const VkAccelerationStructureBuildRangeInfoKHR range = { primitives, 0, 0, 0 };
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    nhal_vk_full_barrier(c->cb);
    nhal_vk.as_build(c->cb, 1, &info, &ranges);
    nhal_vk_full_barrier(c->cb);
    nhal_vk_drop_buffer(&scratch); /* wartet, bis die Liste abgeschickt und fertig ist */
    a->built = true;
}

static void commands_build_blas(nhal_gfx_commands* c, nhal_gfx_accel* a) {
    if (!c) return;
    if (!a || a->top) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "build_blas braucht eine BLAS"));
        return;
    }
    if (!begin_build(c)) return;
    build(c, a, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &a->geometry, a->primitives);
}

static void commands_build_tlas(nhal_gfx_commands* c, nhal_gfx_accel* t, const nhal_gfx_instance* in, uint32_t n) {
    if (!c) return;
    if (!t || !t->top) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "build_tlas braucht eine TLAS"));
        return;
    }
    if (!n || n > t->max_instances || !in) {
        record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Instanzen fehlen oder mehr als max_instances"));
        return;
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (!in[i].blas || in[i].blas->top || !in[i].blas->built) {
            record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Instanz ohne gebaute BLAS (erst build_blas)"));
            return;
        }
    }
    if (!begin_build(c)) return;
    nhal_gfx_buffer inst;
    memset(&inst, 0, sizeof inst);
    if (nhal_vk_make_buffer((uint64_t)n * sizeof(VkAccelerationStructureInstanceKHR),
                            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            true, &inst)
            .code ||
        !inst.mapped) {
        if (inst.buf) nhal_vk_drop_buffer(&inst);
        record(c, nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Instanzen"));
        return;
    }
    VkAccelerationStructureInstanceKHR* out = (VkAccelerationStructureInstanceKHR*)inst.mapped;
    for (uint32_t i = 0; i < n; ++i) {
        memset(&out[i], 0, sizeof out[i]);
        memcpy(out[i].transform.matrix, in[i].transform, sizeof in[i].transform); /* beide 3×4 zeilenweise */
        out[i].instanceCustomIndex = i;
        out[i].mask = in[i].mask ? (in[i].mask & 0xFFu) : 0xFFu;
        out[i].flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        VkAccelerationStructureDeviceAddressInfoKHR addr_info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
        addr_info.accelerationStructure = in[i].blas->as;
        out[i].accelerationStructureReference = nhal_vk.as_address(nhal_vk.device, &addr_info);
    }
    const VkAccelerationStructureGeometryKHR g = instance_geometry(nhal_vk_address(inst.buf));
    build(c, t, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &g, n);
    nhal_vk_drop_buffer(&inst);
}

static void pass_set_tlas(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_accel* t) {
    if (!p) return;
    if (p->kind == VK_PASS_NONE) {
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pass ist schon beendet"));
        return;
    }
    if (!t || !t->top || !t->built || slot >= NHAL_GFX_MAX_BINDINGS) {
        record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pass_set_tlas braucht eine gebaute TLAS und einen Slot unter 16"));
        return;
    }
    p->slots[slot] = (nhal_gfx_slot){ NHAL_GFX_SLOT_ACCEL, 0, NHAL_GFX_FORMAT_NONE, 0 };
    memset(&p->res[slot], 0, sizeof p->res[slot]);
    p->res[slot].accel = t->as;
    p->slots_dirty = true;
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    if (!nhal_vk.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-Gerät");
    if (!nhal_vk.ray_capable)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das Vulkan-Gerät kann kein Raytracing (acceleration_structure, ray_query)");
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_gfx_raytracing_v1 table = {
    sizeof(nhal_gfx_raytracing_v1), blas_create, tlas_create, accel_destroy,
    commands_build_blas, commands_build_tlas, pass_set_tlas,
};

const nhal_feature_impl nhal_impl_gfx_raytracing = { 1u, feature_init, feature_shutdown, &table };
