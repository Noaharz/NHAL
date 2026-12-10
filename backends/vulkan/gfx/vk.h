/*
 * Interne Strukturen des Vulkan-Backends (gfx.device; später gfx.mesh_shader,
 * gfx.raytracing). Grundsätze:
 *   - Alle Texturen leben in VK_IMAGE_LAYOUT_GENERAL; Swapchain-Bilder
 *     wechseln nur zum Präsentieren nach PRESENT_SRC.
 *   - Vor und nach jedem Pass und jeder Kopie steht eine volle Speicher-
 *     barriere. Das ersetzt die Barrieren, die Metal und WebGPU selbst setzen.
 *   - Fortschritt über eine Timeline-Semaphore; jede Übergabe an die Queue
 *     erhöht ihren Wert. Die Seriennummern der App sind davon getrennt.
 *   - Freigaben warten in einer Müllliste, bis die GPU nicht mehr daran arbeitet.
 */
#ifndef NHAL_BACKEND_VULKAN_GFX_VK_H
#define NHAL_BACKEND_VULKAN_GFX_VK_H

#if defined(__linux__)
#define VK_USE_PLATFORM_XLIB_KHR 1
#define VK_USE_PLATFORM_WAYLAND_KHR 1
#endif

#include "common/gfx/validate.h"

#include <vulkan/vulkan.h>

typedef enum vk_pipeline_kind { VK_NHAL_RENDER = 1, VK_NHAL_COMPUTE, VK_NHAL_MESH } vk_pipeline_kind;

struct nhal_gfx_buffer {
    VkBuffer buf;
    VkDeviceMemory mem;
    void* mapped; /* HOST_VISIBLE: dauerhaft gemappt */
    uint64_t size;
    uint32_t usage;
};

struct nhal_gfx_texture {
    VkImage image;
    VkDeviceMemory mem; /* VK_NULL_HANDLE bei Views */
    VkImageView view;   /* alle Aspekte (Render-Ziel) */
    VkImageView sview;  /* zum Lesen im Shader: bei Tiefe+Stencil nur Tiefe, sonst = view */
    uint32_t width, height; /* erste Stufe der View */
    nhal_gfx_format format;
    uint32_t usage;
    uint32_t samples;
    bool swapchain; /* gehört einer Oberfläche */
    nhal_gfx_sub sub;
};

struct nhal_gfx_sampler {
    VkSampler sampler;
    bool compare;
};

struct nhal_gfx_shader {
    char* glsl;
    size_t glsl_bytes;
    VkShaderModule spirv; /* aus desc.spirv, sonst VK_NULL_HANDLE */
};

struct nhal_gfx_group_layout {
    VkDescriptorSetLayout dsl;
    nhal_gfx_layout layout;
};

struct nhal_gfx_group {
    nhal_gfx_group_pool* owner_pool;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    nhal_gfx_layout layout;
};

struct nhal_gfx_pipeline {
    vk_pipeline_kind kind;
    VkPipeline pipeline;
    VkPipelineLayout layout;
    VkDescriptorSetLayout slot_dsl; /* Push-Deskriptoren für Slot-Bindungen, gehört der Pipeline */
    nhal_gfx_pass_shape shape;
    nhal_gfx_pipeline_layout pl;
};

struct nhal_gfx_query_set {
    VkQueryPool pool;
    nhal_gfx_query_set_desc desc;
};

typedef struct vk_slot {
    VkBuffer buffer;
    VkDeviceSize offset, range;
    VkImageView view;
    VkSampler sampler;
    VkAccelerationStructureKHR accel; /* gfx.raytracing */
} vk_slot;

typedef enum vk_pass_kind { VK_PASS_NONE = 0, VK_PASS_RENDER, VK_PASS_COMPUTE } vk_pass_kind;

struct nhal_gfx_pass {
    nhal_gfx_commands* owner;
    vk_pass_kind kind;
    nhal_gfx_pipeline* pipeline;
    nhal_gfx_slot slots[NHAL_GFX_MAX_BINDINGS];
    vk_slot res[NHAL_GFX_MAX_BINDINGS];
    nhal_gfx_group* groups[NHAL_GFX_MAX_GROUPS];
    const nhal_gfx_group* applied[NHAL_GFX_MAX_GROUPS];
    uint8_t constants[NHAL_GFX_MAX_CONSTANTS];
    uint32_t constants_size;
    bool slots_dirty, constants_dirty;
    bool has_index;
    nhal_gfx_pass_shape shape;
    uint32_t width, height;
    nhal_gfx_query_set* occlusion;
    uint32_t occlusion_index;
    bool occlusion_open;
    nhal_gfx_query_set* ts_set;
    uint32_t ts_end;
    bool manual_barriers;
};

struct nhal_gfx_commands {
    VkCommandBuffer cb;
    nhal_status error;
    nhal_gfx_pass pass;
    nhal_gfx_fence_list fences;
};

/* Gemeinsamer Zustand, gehört gfx.device. */
typedef struct vk_shared {
    const nhal_allocator* alloc;
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties mem;
    VkCommandPool pool;
    VkDescriptorSetLayout empty_dsl;
    VkFormat ds_format; /* DEPTH24_STENCIL8: D24_UNORM_S8_UINT, sonst D32_SFLOAT_S8_UINT */
    PFN_vkCmdPushDescriptorSetKHR push_descriptors;
    bool mesh_capable, ray_capable;
    bool address_capable;   /* bufferDeviceAddress an, alle Puffer mit Adresse */
    bool atomics64_capable; /* shaderBufferInt64Atomics und shaderInt64 an */
    /* gfx.mesh_shader */
    PFN_vkCmdDrawMeshTasksEXT draw_mesh;
    /* gfx.raytracing */
    PFN_vkGetAccelerationStructureBuildSizesKHR as_sizes;
    PFN_vkCreateAccelerationStructureKHR as_create;
    PFN_vkDestroyAccelerationStructureKHR as_destroy;
    PFN_vkCmdBuildAccelerationStructuresKHR as_build;
    PFN_vkGetAccelerationStructureDeviceAddressKHR as_address;
    uint32_t scratch_align;
} vk_shared;

extern vk_shared nhal_vk;

void nhal_vk_record(nhal_gfx_commands* c, nhal_status s);
void nhal_vk_push_error(const char* msg);
void* nhal_vk_alloc(size_t size);
void nhal_vk_free(void* p, size_t size);
/* GLSL einer Stufe übersetzen bzw. SPIR-V-Modul liefern; *entry bekommt den
 * Namen des Einstiegspunkts im Modul. Fehler mit Text über take_error. */
nhal_status nhal_vk_stage_module(const nhal_gfx_shader* s, const char* entry, VkShaderStageFlagBits stage,
                                 const uint32_t workgroup[3], VkShaderModule* out, bool* owned, const char** spv_entry);
/* Pipeline-Layout aus Slot-Bindungen, Gruppen und Konstanten bauen. */
VkFormat nhal_vk_format(nhal_gfx_format f);
/* Vor draw/dispatch: prüfen und Gruppen, Slots, Konstanten binden. */
bool nhal_vk_ready_to_draw(nhal_gfx_pass* p, vk_pipeline_kind want);

/* Für gfx.mesh_shader: Ziel-, Raster- und Mischzustand einer Grafik-Pipeline. */
typedef struct nhal_vk_gfx_state {
    VkPipelineRenderingCreateInfo rendering;
    VkFormat formats[NHAL_GFX_MAX_COLOR_TARGETS];
    VkPipelineColorBlendAttachmentState blends[NHAL_GFX_MAX_COLOR_TARGETS];
    VkPipelineColorBlendStateCreateInfo blend;
    VkPipelineRasterizationStateCreateInfo raster;
    VkPipelineMultisampleStateCreateInfo ms;
    VkPipelineDepthStencilStateCreateInfo depth;
    VkPipelineViewportStateCreateInfo viewport;
    VkDynamicState dyn_states[3];
    VkPipelineDynamicStateCreateInfo dynamic;
} nhal_vk_gfx_state;

void nhal_vk_fill_gfx_state(nhal_vk_gfx_state* g, uint32_t color_count, const nhal_gfx_color_target* colors,
                            nhal_gfx_format depth, bool test, bool write, nhal_gfx_compare cmp, nhal_gfx_cull cull,
                            nhal_gfx_front_face front, uint32_t samples);
/* Gruppen-Layouts einer Beschreibung; Pipeline-Layout für p->pl bauen; Pipeline verwerfen. */
void nhal_vk_layouts_of(const nhal_gfx_group_layout* const in[NHAL_GFX_MAX_GROUPS], const nhal_gfx_layout* out[NHAL_GFX_MAX_GROUPS],
                        VkDescriptorSetLayout dsl[NHAL_GFX_MAX_GROUPS]);
nhal_status nhal_vk_make_layout(nhal_gfx_pipeline* p, const VkDescriptorSetLayout groups[NHAL_GFX_MAX_GROUPS]);
void nhal_vk_free_pipeline(nhal_gfx_pipeline* p);

/* Für gfx.raytracing: Puffer anlegen und später freigeben, Adresse, Barriere. */
nhal_status nhal_vk_make_buffer(uint64_t size, VkBufferUsageFlags usage, bool host, nhal_gfx_buffer* b);
void nhal_vk_drop_buffer(nhal_gfx_buffer* b);
VkDeviceAddress nhal_vk_address(VkBuffer b);
void nhal_vk_full_barrier(VkCommandBuffer cb);
/* Struktur und ihren Puffer freigeben, sobald die GPU fertig ist. */
void nhal_vk_drop_accel(VkAccelerationStructureKHR accel);

#endif /* NHAL_BACKEND_VULKAN_GFX_VK_H */
