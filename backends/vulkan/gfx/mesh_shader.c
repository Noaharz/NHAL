/*
 * gfx.mesh_shader – Vulkan (VK_EXT_mesh_shader). Teilt Gerät und Strukturen
 * mit gfx.device (vulkan/gfx/vk.h). Object heißt in Vulkan "Task".
 * GLSL wie bei gfx.device; NHAL setzt local_size aus object_threads bzw.
 * mesh_threads und schaltet GL_EXT_mesh_shader für Task- und Mesh-Stufe ein.
 * Die Fragment-Stufe braucht für perprimitiveEXT ein eigenes
 * "#extension GL_EXT_mesh_shader : require" (z. B. in #ifdef NHAL_STAGE_FRAGMENT).
 */
#define _GNU_SOURCE

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

#include "nhal/features/gfx/mesh_shader.h"
#include "vulkan/gfx/vk.h"

#include <string.h>

static bool threads_ok(const uint32_t t[3]) {
    return t[0] && t[1] && t[2] && (uint64_t)t[0] * t[1] * t[2] <= 1024u;
}

static nhal_status mesh_pipeline_create(const nhal_gfx_mesh_pipeline_desc* d, nhal_gfx_pipeline** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    if (!nhal_vk.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-Gerät");
    const nhal_gfx_layout* groups[NHAL_GFX_MAX_GROUPS];
    VkDescriptorSetLayout gdsl[NHAL_GFX_MAX_GROUPS];
    nhal_vk_layouts_of(d->groups, groups, gdsl);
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
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Threads je Gruppe: jede Achse > 0, zusammen höchstens 1024");
    if (d->payload_bytes > 16384u) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Nutzlast über 16384 Bytes");

    nhal_gfx_pipeline* p = (nhal_gfx_pipeline*)nhal_vk_alloc(sizeof *p);
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Pipeline");
    p->kind = VK_NHAL_MESH;
    p->pl = layout;
    p->shape = shape;
    VkShaderModule mods[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    bool owned[3] = { false, false, false };
    const char* entries[3] = { "main", "main", "main" };
    const VkShaderStageFlagBits stage[3] = { VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT, VK_SHADER_STAGE_FRAGMENT_BIT };
    const char* names[3] = { d->object_entry, d->mesh_entry, d->fragment_entry };
    const uint32_t* threads[3] = { d->object_threads, d->mesh_threads, NULL };
    VkPipelineShaderStageCreateInfo stages[3];
    uint32_t nst = 0;
    for (int i = 0; i < 3 && !s.code; ++i) {
        if (!names[i]) continue;
        s = nhal_vk_stage_module(d->shader, names[i], stage[i], threads[i], &mods[i], &owned[i], &entries[i]);
        if (!s.code)
            stages[nst++] = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                               stage[i], mods[i], entries[i], NULL };
    }
    if (!s.code) s = nhal_vk_make_layout(p, gdsl);
    if (!s.code) {
        nhal_vk_gfx_state g;
        nhal_vk_fill_gfx_state(&g, d->color_count, d->colors, d->depth_format, d->depth_test, d->depth_write,
                               d->depth_compare, d->cull, d->front_face, shape.samples);
        VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        ci.pNext = &g.rendering;
        ci.stageCount = nst;
        ci.pStages = stages;
        ci.pViewportState = &g.viewport; /* Mesh-Pipelines: kein Vertex-Input, keine Topologie */
        ci.pRasterizationState = &g.raster;
        ci.pMultisampleState = &g.ms;
        ci.pDepthStencilState = &g.depth;
        ci.pColorBlendState = &g.blend;
        ci.pDynamicState = &g.dynamic;
        ci.layout = p->layout;
        if (vkCreateGraphicsPipelines(nhal_vk.device, VK_NULL_HANDLE, 1, &ci, NULL, &p->pipeline) != VK_SUCCESS)
            s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vulkan lehnt die Mesh-Pipeline ab");
    }
    for (int i = 0; i < 3; ++i) {
        if (owned[i]) vkDestroyShaderModule(nhal_vk.device, mods[i], NULL);
    }
    if (s.code) {
        nhal_vk_free_pipeline(p);
        return s;
    }
    *out = p;
    return nhal_status_ok();
}

static void mesh_draw(nhal_gfx_pass* p, uint32_t x, uint32_t y, uint32_t z) {
    if (!nhal_vk_ready_to_draw(p, VK_NHAL_MESH)) return;
    if (x > 65535u || y > 65535u || z > 65535u) {
        nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Höchstens 65535 Gruppen je Achse"));
        return;
    }
    if (!x || !y || !z) return;
    nhal_vk.draw_mesh(p->owner->cb, x, y, z);
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator; /* Speicher kommt über gfx.device */
    if (!nhal_vk.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-Gerät");
    if (!nhal_vk.mesh_capable)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das Vulkan-Gerät kann keine Mesh-Shader (VK_EXT_mesh_shader)");
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_gfx_mesh_shader_v1 table = {
    sizeof(nhal_gfx_mesh_shader_v1),
    mesh_pipeline_create,
    mesh_draw,
};

const nhal_feature_impl nhal_impl_gfx_mesh_shader = { 1u, feature_init, feature_shutdown, &table };
