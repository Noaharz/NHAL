/*
 * gfx.device – Vulkan (Linux; Grundsätze in vulkan/gfx/vk.h).
 *
 * Braucht Vulkan 1.3 (Dynamic Rendering, Synchronization2, Timeline-
 * Semaphoren) und VK_KHR_push_descriptor. GLSL übersetzt glslang zur Laufzeit.
 * Mit NHAL_VULKAN_VALIDATION=1 im Environment schaltet NHAL die Validierungs-
 * schicht ein (falls installiert); ihre Meldungen landen in take_error().
 */
#define _GNU_SOURCE

/* Vulkan-Strukturen werden als { VK_STRUCTURE_TYPE_… } angelegt, der Rest ist
 * absichtlich null. GCC warnt sonst bei jeder einzelnen. */
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

#include "nhal/features/gfx/device.h"
#include "common/gfx/surface_window.h"
#include "vulkan/gfx/vk.h"

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

vk_shared nhal_vk;

#define REC(cmds, status)          \
    do {                           \
        nhal_vk_record((cmds), status); \
        return;                    \
    } while (0)

#define VK_OK(expr) ((expr) == VK_SUCCESS)

/* ── Zustand ───────────────────────────────────────────────────────────── */

typedef struct garbage {
    uint64_t value; /* frei, sobald die Timeline das erreicht hat; UINT64_MAX = nach dem nächsten Abschicken */
    VkBuffer buffer;
    VkImage image;
    VkImageView view, view2;
    VkDeviceMemory memory;
    VkCommandBuffer cb;
    VkPipeline pipeline;
    VkPipelineLayout layout;
    VkDescriptorSetLayout dsl;
    VkDescriptorPool dpool;
    VkQueryPool qpool;
    VkSampler sampler;
    VkShaderModule module;
    VkAccelerationStructureKHR accel;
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

static struct {
    VkSemaphore timeline;
    uint64_t submitted;          /* letzter Wert, der an die Queue ging */
    uint64_t user;               /* letzte Seriennummer der App */
    user_serial* pending;        /* Seriennummern, deren Arbeit noch läuft */
    uint32_t npending, cap_pending;
    uint64_t user_done;
    garbage* trash;
    uint32_t ntrash, cap_trash;
    read_request* reads;
    uint32_t nreads, cap_reads;
    VkCommandBuffer upload;
    uint32_t open_lists;
    pthread_mutex_t error_lock;
    nhal_gfx_error_ring errors;
    VkDebugUtilsMessengerEXT messenger;
    bool timestamps, first_instance, precise_occlusion, anisotropy;
    uint32_t depth_resolve; /* Bits für depth_resolve_support() */
    double timestamp_period;
    uint64_t max_buffer;
    bool glslang_ready;
} V;

/* ── Helfer ────────────────────────────────────────────────────────────── */

void* nhal_vk_alloc(size_t size) {
    void* p = nhal_vk.alloc->alloc(nhal_vk.alloc->user, size, 16);
    if (p) memset(p, 0, size);
    return p;
}

void nhal_vk_free(void* p, size_t size) {
    if (p) nhal_vk.alloc->free(nhal_vk.alloc->user, p, size);
}

void nhal_vk_push_error(const char* msg) {
    pthread_mutex_lock(&V.error_lock);
    nhal_gfx_error_push(&V.errors, msg);
    pthread_mutex_unlock(&V.error_lock);
}

void nhal_vk_record(nhal_gfx_commands* c, nhal_status s) {
    if (c && c->error.code == NHAL_OK && s.code != NHAL_OK) c->error = s;
}

static bool grow(void** arr, uint32_t* cap, size_t elem, uint32_t need) {
    if (need <= *cap) return true;
    uint32_t n = *cap ? *cap * 2u : 16u;
    while (n < need) n *= 2u;
    void* p = nhal_vk_alloc((size_t)n * elem);
    if (!p) return false;
    if (*arr) {
        memcpy(p, *arr, (size_t)*cap * elem);
        nhal_vk_free(*arr, (size_t)*cap * elem);
    }
    *arr = p;
    *cap = n;
    return true;
}

static nhal_status not_ready(void) {
    return nhal_vk.device ? nhal_status_ok() : nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-Gerät");
}

VkFormat nhal_vk_format(nhal_gfx_format f) {
    switch (f) {
    case NHAL_GFX_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
    case NHAL_GFX_FORMAT_RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case NHAL_GFX_FORMAT_RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case NHAL_GFX_FORMAT_BGRA8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case NHAL_GFX_FORMAT_BGRA8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case NHAL_GFX_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case NHAL_GFX_FORMAT_RG32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case NHAL_GFX_FORMAT_RGBA16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case NHAL_GFX_FORMAT_RGBA32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case NHAL_GFX_FORMAT_DEPTH32_FLOAT: return VK_FORMAT_D32_SFLOAT;
    case NHAL_GFX_FORMAT_DEPTH16_UNORM: return VK_FORMAT_D16_UNORM;
    case NHAL_GFX_FORMAT_DEPTH24_STENCIL8: return nhal_vk.ds_format;
    case NHAL_GFX_FORMAT_R16_FLOAT: return VK_FORMAT_R16_SFLOAT;
    case NHAL_GFX_FORMAT_RG16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case NHAL_GFX_FORMAT_RGBA16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static int memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < nhal_vk.mem.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (nhal_vk.mem.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    }
    return -1;
}

static uint64_t completed_value(void) {
    uint64_t v = 0;
    if (V.timeline) vkGetSemaphoreCounterValue(nhal_vk.device, V.timeline, &v);
    return v;
}

void nhal_vk_full_barrier(VkCommandBuffer cb);
static void full_barrier(VkCommandBuffer cb) { nhal_vk_full_barrier(cb); }

void nhal_vk_full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL,
                            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT };
    VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cb, &di);
}

static VkImageAspectFlags aspect_of(nhal_gfx_format f) {
    if (!nhal_gfx_is_depth(f)) return VK_IMAGE_ASPECT_COLOR_BIT;
    return nhal_gfx_has_stencil(f) ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
}

/* Ganzes Bild (alle Stufen und Layer) von einem Layout ins andere. */
static void image_layout(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = (VkImageSubresourceRange){ aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
}

/* ── Müll ──────────────────────────────────────────────────────────────── */

static void destroy_garbage(const garbage* g) {
    VkDevice d = nhal_vk.device;
    if (g->accel && nhal_vk.as_destroy) nhal_vk.as_destroy(d, g->accel, NULL);
    if (g->cb) vkFreeCommandBuffers(d, nhal_vk.pool, 1, &g->cb);
    if (g->pipeline) vkDestroyPipeline(d, g->pipeline, NULL);
    if (g->layout) vkDestroyPipelineLayout(d, g->layout, NULL);
    if (g->dsl) vkDestroyDescriptorSetLayout(d, g->dsl, NULL);
    if (g->dpool) vkDestroyDescriptorPool(d, g->dpool, NULL);
    if (g->qpool) vkDestroyQueryPool(d, g->qpool, NULL);
    if (g->sampler) vkDestroySampler(d, g->sampler, NULL);
    if (g->module) vkDestroyShaderModule(d, g->module, NULL);
    if (g->view) vkDestroyImageView(d, g->view, NULL);
    if (g->view2) vkDestroyImageView(d, g->view2, NULL);
    if (g->image) vkDestroyImage(d, g->image, NULL);
    if (g->buffer) vkDestroyBuffer(d, g->buffer, NULL);
    if (g->memory) vkFreeMemory(d, g->memory, NULL);
}

/* Erst freigeben, wenn alles Abgeschickte (und noch Aufgezeichnete) fertig ist. */
static void trash(garbage g) {
    const bool recording = V.open_lists || V.upload; /* noch nicht abgeschickte Befehle können es benutzen */
    g.value = recording ? UINT64_MAX : V.submitted;
    if (!recording && g.value <= completed_value()) {
        destroy_garbage(&g);
        return;
    }
    if (!grow((void**)&V.trash, &V.cap_trash, sizeof(garbage), V.ntrash + 1u)) {
        vkDeviceWaitIdle(nhal_vk.device); /* kein Speicher für die Liste: lieber warten als zu früh freigeben */
        destroy_garbage(&g);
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

/* Nach dem Abschicken: Müll, der auf "nächstes Abschicken" wartete, bekommt jetzt eine Nummer. */
static void stamp_garbage(void) {
    if (V.open_lists || V.upload) return;
    for (uint32_t i = 0; i < V.ntrash; ++i) {
        if (V.trash[i].value == UINT64_MAX) V.trash[i].value = V.submitted;
    }
}

/* ── Queue ─────────────────────────────────────────────────────────────── */

typedef struct submit_extra {
    VkSemaphore wait, signal; /* binäre Semaphoren (Oberflächen), sonst NULL */
} submit_extra;

/* Schickt bis zu zwei Befehlspuffer ab und erhöht die Timeline. */
static bool submit(VkCommandBuffer a, VkCommandBuffer b, const submit_extra* x) {
    VkCommandBufferSubmitInfo cbs[2];
    uint32_t n = 0;
    if (a) cbs[n++] = (VkCommandBufferSubmitInfo){ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, a, 0 };
    if (b) cbs[n++] = (VkCommandBufferSubmitInfo){ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, b, 0 };
    VkSemaphoreSubmitInfo sig[2];
    uint32_t ns = 0;
    sig[ns++] = (VkSemaphoreSubmitInfo){ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, V.timeline, V.submitted + 1u,
                                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0 };
    if (x && x->signal)
        sig[ns++] = (VkSemaphoreSubmitInfo){ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, x->signal, 0,
                                             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0 };
    VkSemaphoreSubmitInfo wait = { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, x ? x->wait : VK_NULL_HANDLE, 0,
                                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0 };
    VkSubmitInfo2 si = { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
    si.commandBufferInfoCount = n;
    si.pCommandBufferInfos = cbs;
    si.signalSemaphoreInfoCount = ns;
    si.pSignalSemaphoreInfos = sig;
    if (x && x->wait) {
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &wait;
    }
    const VkResult r = vkQueueSubmit2(nhal_vk.queue, 1, &si, VK_NULL_HANDLE);
    if (r != VK_SUCCESS) {
        char msg[96];
        snprintf(msg, sizeof msg, "vkQueueSubmit2 fehlgeschlagen (VkResult %d)", (int)r);
        nhal_vk_push_error(msg);
        return false;
    }
    ++V.submitted;
    return true;
}

static VkCommandBuffer begin_cb(void) {
    VkCommandBufferAllocateInfo alloc_info = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, nhal_vk.pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (!VK_OK(vkAllocateCommandBuffers(nhal_vk.device, &alloc_info, &cb))) return VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}

static VkCommandBuffer upload_cb(void) {
    if (!V.upload) V.upload = begin_cb();
    return V.upload;
}

/* Liefert den Upload-Puffer (beendet, mit Barriere am Ende) zum Mitschicken oder NULL. */
static VkCommandBuffer take_upload(void) {
    VkCommandBuffer cb = V.upload;
    if (!cb) return VK_NULL_HANDLE;
    full_barrier(cb); /* Uploads wirken vor allem, was danach abgeschickt wird */
    vkEndCommandBuffer(cb);
    V.upload = VK_NULL_HANDLE;
    return cb;
}

static void release_cb_after(VkCommandBuffer cb) {
    if (!cb) return;
    garbage g;
    memset(&g, 0, sizeof g);
    g.cb = cb;
    const uint32_t open = V.open_lists;
    VkCommandBuffer up = V.upload;
    V.open_lists = 0; /* gehört zur eben abgeschickten Arbeit */
    V.upload = VK_NULL_HANDLE;
    trash(g);
    V.open_lists = open;
    V.upload = up;
}

static void flush_uploads(void) {
    VkCommandBuffer up = take_upload();
    if (!up) return;
    submit(up, VK_NULL_HANDLE, NULL);
    release_cb_after(up);
}

/* ── Puffer-Grundlagen ─────────────────────────────────────────────────── */

static VkBufferUsageFlags buffer_usage(uint32_t u) {
    VkBufferUsageFlags f = VK_BUFFER_USAGE_TRANSFER_DST_BIT; /* Startdaten und Nullen */
    if (u & NHAL_GFX_BUFFER_VERTEX) f |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (u & NHAL_GFX_BUFFER_INDEX) f |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (u & NHAL_GFX_BUFFER_UNIFORM) f |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (u & NHAL_GFX_BUFFER_STORAGE) f |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (u & NHAL_GFX_BUFFER_COPY_SRC) f |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (u & NHAL_GFX_BUFFER_INDIRECT) f |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    return f;
}

/* Legt VkBuffer und Speicher an; host = sichtbar und dauerhaft gemappt. */
static nhal_status make_buffer(uint64_t size, VkBufferUsageFlags usage, bool host, nhal_gfx_buffer* b) {
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    ci.size = size;
    const bool addr = nhal_vk.address_capable || nhal_vk.ray_capable;
    if (addr) usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT; /* gfx.buffer_address, Raytracing */
    if (nhal_vk.ray_capable) { /* Raytracing liest Vertices/Indizes über Geräteadressen */
        if (usage & (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!VK_OK(vkCreateBuffer(nhal_vk.device, &ci, NULL, &b->buf)))
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkCreateBuffer fehlgeschlagen");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(nhal_vk.device, b->buf, &req);
    const VkMemoryPropertyFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    int type = memory_type(req.memoryTypeBits, want);
    if (type < 0 && !host) type = memory_type(req.memoryTypeBits, 0);
    VkMemoryAllocateFlagsInfo flags = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0 };
    VkMemoryAllocateInfo alloc_info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, addr ? &flags : NULL, req.size,
                                        (uint32_t)(type < 0 ? 0 : type) };
    if (type < 0 || !VK_OK(vkAllocateMemory(nhal_vk.device, &alloc_info, NULL, &b->mem))) {
        vkDestroyBuffer(nhal_vk.device, b->buf, NULL);
        b->buf = VK_NULL_HANDLE;
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein passender GPU-Speicher");
    }
    vkBindBufferMemory(nhal_vk.device, b->buf, b->mem, 0);
    if (host && !VK_OK(vkMapMemory(nhal_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->mapped))) b->mapped = NULL;
    b->size = size;
    return nhal_status_ok();
}

static void drop_buffer(nhal_gfx_buffer* b) {
    garbage g;
    memset(&g, 0, sizeof g);
    g.buffer = b->buf;
    g.memory = b->mem;
    trash(g);
}

nhal_status nhal_vk_make_buffer(uint64_t size, VkBufferUsageFlags usage, bool host, nhal_gfx_buffer* b) {
    return make_buffer(size, usage, host, b);
}

void nhal_vk_drop_buffer(nhal_gfx_buffer* b) { drop_buffer(b); }

VkDeviceAddress nhal_vk_address(VkBuffer b) {
    VkBufferDeviceAddressInfo i = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b };
    return vkGetBufferDeviceAddress(nhal_vk.device, &i);
}

void nhal_vk_drop_accel(VkAccelerationStructureKHR accel) {
    garbage g;
    memset(&g, 0, sizeof g);
    g.accel = accel;
    trash(g);
}

/* Staging-Puffer mit Daten; wird nach dem nächsten Abschicken frei. */
static nhal_gfx_buffer* staging_with(const void* data, uint64_t size) {
    nhal_gfx_buffer* s = (nhal_gfx_buffer*)nhal_vk_alloc(sizeof *s);
    if (!s) return NULL;
    if (make_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, s).code || !s->mapped) {
        if (s->buf) drop_buffer(s);
        nhal_vk_free(s, sizeof *s);
        return NULL;
    }
    memcpy(s->mapped, data, (size_t)size);
    return s;
}

static void staging_done(nhal_gfx_buffer* s) {
    garbage g;
    memset(&g, 0, sizeof g);
    g.buffer = s->buf;
    g.memory = s->mem;
    g.value = UINT64_MAX; /* gehört zum Upload-Puffer, der mit dem nächsten Abschicken geht */
    if (grow((void**)&V.trash, &V.cap_trash, sizeof(garbage), V.ntrash + 1u)) {
        V.trash[V.ntrash++] = g;
    } else {
        flush_uploads();
        vkDeviceWaitIdle(nhal_vk.device);
        destroy_garbage(&g);
    }
    nhal_vk_free(s, sizeof *s);
}

/* ── Gerät: Bereitschaft, Info, Fehler, poll ───────────────────────────── */

static nhal_status gfx_ready(void) { return not_ready(); }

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
    if (!nhal_vk.device) return;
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
        nhal_vk_free(r.staging, sizeof *r.staging);
        r.fn(r.user, nhal_status_ok()); /* erst nach dem Aufräumen: der Rückruf darf erneut lesen */
    }
    advance_user();
    collect_garbage();
}

static uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void gfx_info(nhal_gfx_info* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->backend = "vulkan";
    out->shader_language = NHAL_GFX_SHADER_GLSL;
    if (!nhal_vk.device) return;
    memcpy(out->device_name, nhal_vk.props.deviceName, sizeof out->device_name - 1u); /* gekürzt, wenn länger */
    out->device_name[sizeof out->device_name - 1u] = '\0';
    out->unified_memory = nhal_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
                          nhal_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    out->persistent_mapping = true;
    out->blocking_wait = true;
    out->timestamp_queries = V.timestamps;
    out->indirect_first_instance = V.first_instance;
    out->timestamp_period = V.timestamp_period;
    out->max_texture_size = nhal_vk.props.limits.maxImageDimension2D;
    out->max_buffer_size = V.max_buffer;
    const VkPhysicalDeviceLimits* l = &nhal_vk.props.limits;
    out->max_color_targets = min_u32(l->maxColorAttachments, NHAL_GFX_MAX_COLOR_TARGETS);
    out->max_color_bytes_per_sample = NHAL_GFX_MAX_COLOR_TARGETS * 16u; /* Vulkan kennt keine Grenze */
    out->max_sampled_textures_per_stage = min_u32(l->maxPerStageDescriptorSampledImages, NHAL_GFX_MAX_BINDINGS);
    out->max_samplers_per_stage = min_u32(l->maxPerStageDescriptorSamplers, NHAL_GFX_MAX_SAMPLER_SLOTS);
    out->max_storage_buffers_per_stage = min_u32(l->maxPerStageDescriptorStorageBuffers, NHAL_GFX_MAX_BUFFER_SLOTS);
    out->max_uniform_buffers_per_stage = min_u32(l->maxPerStageDescriptorUniformBuffers, NHAL_GFX_MAX_BUFFER_SLOTS);
}

/* Was das Gerät mit dem Format kann (optimale Kachelung), geschnitten mit den NHAL-Regeln. */
static uint32_t format_support(nhal_gfx_format f) {
    if (!nhal_vk.device || !nhal_gfx_format_bytes(f)) return 0;
    VkFormatProperties fp;
    memset(&fp, 0, sizeof fp);
    vkGetPhysicalDeviceFormatProperties(nhal_vk.phys, nhal_vk_format(f), &fp);
    const VkFormatFeatureFlags x = fp.optimalTilingFeatures;
    const uint32_t rules = nhal_gfx_format_support_of(f, true, true);
    uint32_t r = 0;
    if (x & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) r |= NHAL_GFX_FORMAT_SUPPORT_SAMPLED;
    if (x & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) r |= NHAL_GFX_FORMAT_SUPPORT_FILTER;
    if (x & (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        r |= NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET;
    if (x & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) r |= NHAL_GFX_FORMAT_SUPPORT_BLEND;
    if (x & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) r |= NHAL_GFX_FORMAT_SUPPORT_STORAGE;
    if (nhal_gfx_is_depth(f)) r &= ~(uint32_t)NHAL_GFX_FORMAT_SUPPORT_FILTER; /* wie die anderen Backends */
    return r & (rules | NHAL_GFX_FORMAT_SUPPORT_FILTER | NHAL_GFX_FORMAT_SUPPORT_BLEND);
}

static bool gfx_take_error(char* buf, size_t cap) {
    pthread_mutex_lock(&V.error_lock);
    const bool any = nhal_gfx_error_take(&V.errors, buf, cap);
    pthread_mutex_unlock(&V.error_lock);
    return any;
}

/* ── Puffer ────────────────────────────────────────────────────────────── */

static nhal_status buffer_create(const nhal_gfx_buffer_desc* d, const void* initial, nhal_gfx_buffer** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_check_buffer_desc(d)).code) return s;
    if (d->size > V.max_buffer) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer größer als info().max_buffer_size");
    const bool host = (d->usage & NHAL_GFX_BUFFER_HOST_VISIBLE) != 0;
    nhal_gfx_buffer* b = (nhal_gfx_buffer*)nhal_vk_alloc(sizeof *b);
    if (!b) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Puffer");
    if ((s = make_buffer(d->size, buffer_usage(d->usage), host, b)).code) {
        nhal_vk_free(b, sizeof *b);
        return s;
    }
    b->usage = d->usage;
    if (host && b->mapped) {
        if (initial) {
            memcpy(b->mapped, initial, (size_t)d->size);
        } else {
            memset(b->mapped, 0, (size_t)d->size);
        }
    } else if (initial) {
        nhal_gfx_buffer* st = staging_with(initial, d->size);
        if (!st) {
            drop_buffer(b);
            nhal_vk_free(b, sizeof *b);
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Startdaten");
        }
        const VkBufferCopy r = { 0, 0, d->size };
        vkCmdCopyBuffer(upload_cb(), st->buf, b->buf, 1, &r);
        staging_done(st);
    } else { /* wie WebGPU und Metal: genullt */
        vkCmdFillBuffer(upload_cb(), b->buf, 0, VK_WHOLE_SIZE, 0);
    }
    *out = b;
    return nhal_status_ok();
}

static void buffer_destroy(nhal_gfx_buffer* b) {
    if (!b) return;
    drop_buffer(b);
    nhal_vk_free(b, sizeof *b);
}

static nhal_status buffer_write(nhal_gfx_buffer* b, uint64_t offset, const void* data, uint64_t size) {
    if (!b || !data) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer oder Daten fehlen");
    if (!(b->usage & NHAL_GFX_BUFFER_COPY_DST)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "buffer_write braucht Usage COPY_DST");
    nhal_status s = nhal_gfx_check_range(b->size, offset, size);
    if (s.code) return s;
    nhal_gfx_buffer* st = staging_with(data, size);
    if (!st) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Upload");
    const VkBufferCopy r = { 0, offset, size };
    vkCmdCopyBuffer(upload_cb(), st->buf, b->buf, 1, &r);
    staging_done(st);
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
    nhal_gfx_buffer* st = (nhal_gfx_buffer*)nhal_vk_alloc(sizeof *st);
    if (!st || make_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, st).code || !st->mapped) {
        if (st && st->buf) drop_buffer(st);
        nhal_vk_free(st, sizeof *st);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Lesepuffer");
    }
    VkCommandBuffer cb = begin_cb();
    full_barrier(cb);
    const VkBufferCopy r = { offset, 0, size };
    vkCmdCopyBuffer(cb, b->buf, st->buf, 1, &r);
    full_barrier(cb);
    vkEndCommandBuffer(cb);
    VkCommandBuffer up = take_upload();
    if (!submit(up, cb, NULL)) {
        drop_buffer(st);
        nhal_vk_free(st, sizeof *st);
        return nhal_status_error(NHAL_ERR_IO, "Lesen ließ sich nicht abschicken (Details: take_error)");
    }
    release_cb_after(up);
    release_cb_after(cb);
    stamp_garbage();
    V.reads[V.nreads++] = (read_request){ V.submitted, st, dst, size, fn, user };
    return nhal_status_ok();
}

static void* buffer_mapped(nhal_gfx_buffer* b) {
    return (b && (b->usage & NHAL_GFX_BUFFER_HOST_VISIBLE)) ? b->mapped : NULL;
}

/* ── Texturen, Sampler ─────────────────────────────────────────────────── */

static VkImageViewType view_type(nhal_gfx_dimension d) {
    return d == NHAL_GFX_DIM_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE : d == NHAL_GFX_DIM_2D_ARRAY ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                                                          : VK_IMAGE_VIEW_TYPE_2D;
}

/* view (alle Aspekte) und sview (zum Lesen) für den Ausschnitt t->sub im Format f. */
static void make_views(nhal_gfx_texture* t, nhal_gfx_format f) {
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = t->image;
    vi.viewType = view_type(t->sub.view_dim);
    vi.format = nhal_vk_format(f);
    vi.subresourceRange = (VkImageSubresourceRange){ aspect_of(f), t->sub.base_mip, t->sub.mip_count, t->sub.base_layer,
                                                     t->sub.layer_count };
    vkCreateImageView(nhal_vk.device, &vi, NULL, &t->view);
    t->sview = t->view;
    if (nhal_gfx_has_stencil(f)) {
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        vkCreateImageView(nhal_vk.device, &vi, NULL, &t->sview);
    }
}

static nhal_status texture_create(const nhal_gfx_texture_desc* d, nhal_gfx_texture** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_check_texture_desc(d, nhal_vk.props.limits.maxImageDimension2D)).code) return s;
    const bool depth = nhal_gfx_is_depth(d->format);
    const uint32_t samples = nhal_gfx_samples(d->sample_count);
    const nhal_gfx_sub sub = nhal_gfx_sub_of(d);
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = nhal_vk_format(d->format);
    ci.extent = (VkExtent3D){ d->width, d->height, 1 };
    ci.mipLevels = sub.mips;
    ci.arrayLayers = sub.layers;
    if (sub.dim == NHAL_GFX_DIM_CUBE) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (nhal_gfx_srgb_partner(d->format) != NHAL_GFX_FORMAT_NONE) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.samples = samples == 4 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    VkImageUsageFlags u = 0;
    if (d->usage & NHAL_GFX_TEXTURE_SAMPLED) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (d->usage & NHAL_GFX_TEXTURE_STORAGE) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (d->usage & NHAL_GFX_TEXTURE_RENDER_TARGET)
        u |= depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (d->usage & NHAL_GFX_TEXTURE_COPY_SRC) u |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (d->usage & NHAL_GFX_TEXTURE_COPY_DST) u |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.usage = u;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    nhal_gfx_texture* t = (nhal_gfx_texture*)nhal_vk_alloc(sizeof *t);
    if (!t) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Textur");
    if (!VK_OK(vkCreateImage(nhal_vk.device, &ci, NULL, &t->image))) {
        nhal_vk_free(t, sizeof *t);
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Vulkan lehnt Format oder Usage dieser Textur ab");
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(nhal_vk.device, t->image, &req);
    int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = memory_type(req.memoryTypeBits, 0);
    VkMemoryAllocateInfo alloc_info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)(type < 0 ? 0 : type) };
    if (type < 0 || !VK_OK(vkAllocateMemory(nhal_vk.device, &alloc_info, NULL, &t->mem))) {
        vkDestroyImage(nhal_vk.device, t->image, NULL);
        nhal_vk_free(t, sizeof *t);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein GPU-Speicher für die Textur");
    }
    vkBindImageMemory(nhal_vk.device, t->image, t->mem, 0);
    t->sub = sub;
    t->format = d->format;
    make_views(t, d->format);
    image_layout(upload_cb(), t->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, aspect_of(d->format));
    t->width = d->width;
    t->height = d->height;
    t->format = d->format;
    t->usage = d->usage;
    t->samples = samples;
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
    nhal_gfx_texture* v = (nhal_gfx_texture*)nhal_vk_alloc(sizeof *v);
    if (!v) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die View");
    v->image = t->image;
    v->sub = sub;
    make_views(v, format);
    v->width = nhal_gfx_mip_size(sub.width0, sub.base_mip);
    v->height = nhal_gfx_mip_size(sub.height0, sub.base_mip);
    v->format = format;
    v->usage = t->usage;
    v->samples = 1;
    *out = v;
    return nhal_status_ok();
}

static void texture_destroy(nhal_gfx_texture* t) {
    if (!t || t->swapchain) return;
    garbage g;
    memset(&g, 0, sizeof g);
    g.view = t->view;
    if (t->sview != t->view) g.view2 = t->sview;
    if (!t->sub.view) {
        g.image = t->image;
        g.memory = t->mem;
    }
    trash(g);
    nhal_vk_free(t, sizeof *t);
}

static nhal_status texture_write_level(nhal_gfx_texture* t, uint32_t mip, uint32_t layer, const void* data, uint32_t bpr) {
    if (!t) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur fehlt");
    uint32_t w = 0, h = 0;
    const nhal_status s = nhal_gfx_check_write_level(&t->sub, t->format, t->usage, mip, layer, data, bpr, &w, &h);
    if (s.code) return s;
    const uint32_t bpp = nhal_gfx_format_bytes(t->format);
    nhal_gfx_buffer* st = staging_with(data, (uint64_t)bpr * h);
    if (!st) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Upload");
    VkBufferImageCopy r;
    memset(&r, 0, sizeof r);
    r.bufferRowLength = bpr / bpp;
    r.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 };
    r.imageExtent = (VkExtent3D){ w, h, 1 };
    vkCmdCopyBufferToImage(upload_cb(), st->buf, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    staging_done(st);
    return nhal_status_ok();
}

static nhal_status texture_write(nhal_gfx_texture* t, const void* data, uint32_t bpr) {
    return texture_write_level(t, 0, 0, data, bpr);
}

static VkCompareOp compare_op(nhal_gfx_compare c);

static nhal_status sampler_create(const nhal_gfx_sampler_desc* d, nhal_gfx_sampler** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    ci.magFilter = ci.minFilter = d->filter == NHAL_GFX_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = d->mip_filter == NHAL_GFX_MIP_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = ci.addressModeV = ci.addressModeW =
        d->address == NHAL_GFX_ADDRESS_REPEAT ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.maxLod = d->mip_filter == NHAL_GFX_MIP_NONE ? 0.25f : VK_LOD_CLAMP_NONE;
    if (d->compare_enable) {
        if (d->compare > NHAL_GFX_COMPARE_NEVER) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültiger Vergleich");
        ci.compareEnable = VK_TRUE;
        ci.compareOp = compare_op(d->compare);
    }
    const uint32_t aniso = nhal_gfx_sampler_anisotropy(d);
    if (!aniso) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Anisotropie verlangt filter LINEAR und mip_filter LINEAR");
    if (aniso > 1u && V.anisotropy) { /* ohne das Geräte-Feature isotrop */
        ci.anisotropyEnable = VK_TRUE;
        const float lim = nhal_vk.props.limits.maxSamplerAnisotropy;
        ci.maxAnisotropy = (float)aniso < lim ? (float)aniso : lim;
    }
    nhal_gfx_sampler* sm = (nhal_gfx_sampler*)nhal_vk_alloc(sizeof *sm);
    if (!sm) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Sampler");
    if (!VK_OK(vkCreateSampler(nhal_vk.device, &ci, NULL, &sm->sampler))) {
        nhal_vk_free(sm, sizeof *sm);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkCreateSampler fehlgeschlagen");
    }
    sm->compare = d->compare_enable;
    *out = sm;
    return nhal_status_ok();
}

static void sampler_destroy(nhal_gfx_sampler* s) {
    if (!s) return;
    garbage g;
    memset(&g, 0, sizeof g);
    g.sampler = s->sampler;
    trash(g);
    nhal_vk_free(s, sizeof *s);
}

/* ── Shader ────────────────────────────────────────────────────────────── */

static nhal_status shader_create(const nhal_gfx_shader_desc* d, nhal_gfx_shader** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if (!d->glsl && !(d->spirv && d->spirv_size))
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Shader hat weder GLSL noch SPIR-V (Vulkan braucht eins davon)");
    nhal_gfx_shader* sh = (nhal_gfx_shader*)nhal_vk_alloc(sizeof *sh);
    if (!sh) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Shader");
    if (d->glsl) {
        sh->glsl_bytes = strlen(d->glsl) + 1u;
        sh->glsl = (char*)nhal_vk_alloc(sh->glsl_bytes);
        if (!sh->glsl) {
            nhal_vk_free(sh, sizeof *sh);
            return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Quelltext");
        }
        memcpy(sh->glsl, d->glsl, sh->glsl_bytes);
    } else {
        if (d->spirv_size % 4u) {
            nhal_vk_free(sh, sizeof *sh);
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "spirv_size ist kein Vielfaches von 4");
        }
        VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, d->spirv_size,
                                        (const uint32_t*)d->spirv };
        if (!VK_OK(vkCreateShaderModule(nhal_vk.device, &ci, NULL, &sh->spirv))) {
            nhal_vk_free(sh, sizeof *sh);
            return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vulkan lehnt das SPIR-V ab");
        }
    }
    *out = sh;
    return nhal_status_ok();
}

static void shader_destroy(nhal_gfx_shader* s) {
    if (!s) return;
    if (s->spirv) {
        garbage g;
        memset(&g, 0, sizeof g);
        g.module = s->spirv;
        trash(g);
    }
    nhal_vk_free(s->glsl, s->glsl_bytes);
    nhal_vk_free(s, sizeof *s);
}

static glslang_stage_t glslang_stage(VkShaderStageFlagBits stage) {
    switch (stage) {
    case VK_SHADER_STAGE_VERTEX_BIT: return GLSLANG_STAGE_VERTEX;
    case VK_SHADER_STAGE_FRAGMENT_BIT: return GLSLANG_STAGE_FRAGMENT;
    case VK_SHADER_STAGE_TASK_BIT_EXT: return GLSLANG_STAGE_TASK;
    case VK_SHADER_STAGE_MESH_BIT_EXT: return GLSLANG_STAGE_MESH;
    default: return GLSLANG_STAGE_COMPUTE;
    }
}

static const char* stage_define(VkShaderStageFlagBits stage) {
    switch (stage) {
    case VK_SHADER_STAGE_VERTEX_BIT: return "NHAL_STAGE_VERTEX";
    case VK_SHADER_STAGE_FRAGMENT_BIT: return "NHAL_STAGE_FRAGMENT";
    case VK_SHADER_STAGE_TASK_BIT_EXT: return "NHAL_STAGE_OBJECT";
    case VK_SHADER_STAGE_MESH_BIT_EXT: return "NHAL_STAGE_MESH";
    default: return "NHAL_STAGE_COMPUTE";
    }
}

static bool valid_identifier(const char* s) {
    if (!s || !*s) return false;
    for (const char* p = s; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (p != s && c >= '0' && c <= '9'))) return false;
    }
    return true;
}

nhal_status nhal_vk_stage_module(const nhal_gfx_shader* sh, const char* entry, VkShaderStageFlagBits stage,
                                 const uint32_t wg[3], VkShaderModule* out, bool* owned, const char** spv_entry) {
    *out = VK_NULL_HANDLE;
    *owned = false;
    if (!sh || !entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder Einstiegspunkt fehlt");
    if (sh->spirv) {
        *out = sh->spirv;
        *spv_entry = entry;
        return nhal_status_ok();
    }
    if (!valid_identifier(entry)) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Einstiegspunkt ist kein gültiger Name");
    char head[256];
    int n = snprintf(head, sizeof head, "#version 460\n#define %s 1\n#define NHAL_ENTRY_%s 1\n", stage_define(stage), entry);
    if (stage == VK_SHADER_STAGE_MESH_BIT_EXT || stage == VK_SHADER_STAGE_TASK_BIT_EXT)
        n += snprintf(head + n, sizeof head - (size_t)n, "#extension GL_EXT_mesh_shader : require\n");
    char tail[256];
    int t = 0;
    if (wg) /* hinter dem Quelltext, damit #extension-Zeilen der App am Anfang bleiben dürfen */
        t = snprintf(tail, sizeof tail, "\nlayout(local_size_x = %u, local_size_y = %u, local_size_z = %u) in;", wg[0], wg[1], wg[2]);
    snprintf(tail + t, sizeof tail - (size_t)t, "\nvoid main() { %s(); }\n", entry);
    const size_t len = (size_t)n + sh->glsl_bytes + strlen(tail);
    char* src = (char*)nhal_vk_alloc(len);
    if (!src) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher zum Übersetzen");
    snprintf(src, len, "%s%s%s", head, sh->glsl, tail);
    glslang_input_t in;
    memset(&in, 0, sizeof in);
    in.language = GLSLANG_SOURCE_GLSL;
    in.stage = glslang_stage(stage);
    in.client = GLSLANG_CLIENT_VULKAN;
    in.client_version = GLSLANG_TARGET_VULKAN_1_3;
    in.target_language = GLSLANG_TARGET_SPV;
    in.target_language_version = GLSLANG_TARGET_SPV_1_6;
    in.code = src;
    in.default_version = 460;
    in.default_profile = GLSLANG_NO_PROFILE;
    in.messages = GLSLANG_MSG_DEFAULT_BIT;
    in.resource = glslang_default_resource();
    glslang_shader_t* shader = glslang_shader_create(&in);
    glslang_program_t* prog = NULL;
    nhal_status st = nhal_status_ok();
    if (!shader || !glslang_shader_preprocess(shader, &in) || !glslang_shader_parse(shader, &in)) {
        char msg[256];
        snprintf(msg, sizeof msg, "GLSL (%s, %s): %s", entry, stage_define(stage),
                 shader ? glslang_shader_get_info_log(shader) : "glslang fehlt");
        nhal_vk_push_error(msg);
        st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "GLSL ließ sich nicht übersetzen (Details: take_error)");
    } else {
        prog = glslang_program_create();
        glslang_program_add_shader(prog, shader);
        if (!glslang_program_link(prog, GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT)) {
            nhal_vk_push_error(glslang_program_get_info_log(prog));
            st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "GLSL ließ sich nicht binden (Details: take_error)");
        } else {
            glslang_program_SPIRV_generate(prog, in.stage);
            VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
                                            glslang_program_SPIRV_get_size(prog) * 4u, glslang_program_SPIRV_get_ptr(prog) };
            if (!VK_OK(vkCreateShaderModule(nhal_vk.device, &ci, NULL, out)))
                st = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vulkan lehnt das erzeugte SPIR-V ab");
            else {
                *owned = true;
                *spv_entry = "main";
            }
        }
    }
    if (prog) glslang_program_delete(prog);
    if (shader) glslang_shader_delete(shader);
    nhal_vk_free(src, len);
    return st;
}

/* ── Gruppen ───────────────────────────────────────────────────────────── */

static VkDescriptorType descriptor_type(nhal_gfx_binding_kind k) {
    switch (k) {
    case NHAL_GFX_BIND_UNIFORM_BUFFER: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case NHAL_GFX_BIND_STORAGE_BUFFER:
    case NHAL_GFX_BIND_READ_STORAGE_BUFFER: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case NHAL_GFX_BIND_SAMPLED_TEXTURE:
    case NHAL_GFX_BIND_DEPTH_TEXTURE: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case NHAL_GFX_BIND_STORAGE_TEXTURE: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case NHAL_GFX_BIND_ACCELERATION_STRUCTURE: return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    default: return VK_DESCRIPTOR_TYPE_SAMPLER;
    }
}

static VkShaderStageFlags stage_flags(uint32_t s) {
    VkShaderStageFlags f = 0;
    if (s & NHAL_GFX_STAGE_VERTEX) f |= VK_SHADER_STAGE_VERTEX_BIT;
    if (s & NHAL_GFX_STAGE_FRAGMENT) f |= VK_SHADER_STAGE_FRAGMENT_BIT;
    if (s & NHAL_GFX_STAGE_COMPUTE) f |= VK_SHADER_STAGE_COMPUTE_BIT;
    if (s & NHAL_GFX_STAGE_OBJECT) f |= VK_SHADER_STAGE_TASK_BIT_EXT;
    if (s & NHAL_GFX_STAGE_MESH) f |= VK_SHADER_STAGE_MESH_BIT_EXT;
    return f;
}

static VkResult make_dsl(const nhal_gfx_layout* l, bool push, VkDescriptorSetLayout* out) {
    VkDescriptorSetLayoutBinding b[NHAL_GFX_MAX_BINDINGS];
    for (uint32_t i = 0; i < l->count; ++i) {
        b[i] = (VkDescriptorSetLayoutBinding){ l->bindings[i].slot, descriptor_type(l->bindings[i].kind), 1,
                                               stage_flags(l->bindings[i].stages), NULL };
    }
    VkDescriptorSetLayoutCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    ci.flags = push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0;
    ci.bindingCount = l->count;
    ci.pBindings = b;
    return vkCreateDescriptorSetLayout(nhal_vk.device, &ci, NULL, out);
}

static nhal_status group_layout_create(const nhal_gfx_group_layout_desc* d, nhal_gfx_group_layout** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    nhal_gfx_layout layout;
    if ((s = nhal_gfx_copy_layout(d->bindings, d->binding_count, &layout)).code) return s;
    nhal_gfx_group_layout* l = (nhal_gfx_group_layout*)nhal_vk_alloc(sizeof *l);
    if (!l) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für das Layout");
    if (!VK_OK(make_dsl(&layout, false, &l->dsl))) {
        nhal_vk_free(l, sizeof *l);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkCreateDescriptorSetLayout fehlgeschlagen");
    }
    l->layout = layout;
    *out = l;
    return nhal_status_ok();
}

static void group_layout_destroy(nhal_gfx_group_layout* l) {
    if (!l) return;
    garbage g;
    memset(&g, 0, sizeof g);
    g.dsl = l->dsl;
    trash(g);
    nhal_vk_free(l, sizeof *l);
}

/* Beschreibt einen Eintrag als VkWriteDescriptorSet (dst/binding setzt der Aufrufer). */
static void fill_write(VkWriteDescriptorSet* w, VkDescriptorBufferInfo* bi, VkDescriptorImageInfo* ii,
                       VkWriteDescriptorSetAccelerationStructureKHR* aw, nhal_gfx_binding_kind kind, const vk_slot* r) {
    w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w->descriptorCount = 1;
    w->descriptorType = descriptor_type(kind);
    if (kind == NHAL_GFX_BIND_ACCELERATION_STRUCTURE) {
        *aw = (VkWriteDescriptorSetAccelerationStructureKHR){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
                                                              NULL, 1, &r->accel };
        w->pNext = aw;
    } else if (kind <= NHAL_GFX_BIND_READ_STORAGE_BUFFER) {
        *bi = (VkDescriptorBufferInfo){ r->buffer, r->offset, r->range };
        w->pBufferInfo = bi;
    } else {
        *ii = (VkDescriptorImageInfo){ r->sampler, r->view, VK_IMAGE_LAYOUT_GENERAL };
        w->pImageInfo = ii;
    }
}

static nhal_status group_create(const nhal_gfx_group_desc* d, nhal_gfx_group** out) {
    if (!out || !d || !d->layout) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc, layout oder out fehlt");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_pool_room(d->pool)).code) return s;
    const nhal_gfx_layout* l = &d->layout->layout;
    nhal_gfx_slot slots[NHAL_GFX_MAX_BINDINGS];
    vk_slot res[NHAL_GFX_MAX_BINDINGS];
    nhal_gfx_binding_kind kinds[NHAL_GFX_MAX_BINDINGS];
    memset(slots, 0, sizeof slots);
    memset(res, 0, sizeof res);
    for (uint32_t i = 0; i < d->entry_count && i < NHAL_GFX_MAX_BINDINGS && d->entries; ++i) {
        const nhal_gfx_group_entry* e = &d->entries[i];
        if (e->slot >= NHAL_GFX_MAX_BINDINGS) break;
        nhal_gfx_binding_kind kind = (nhal_gfx_binding_kind)0;
        for (uint32_t k = 0; k < l->count; ++k) {
            if (l->bindings[k].slot == e->slot) kind = l->bindings[k].kind;
        }
        kinds[e->slot] = kind;
        if (kind >= NHAL_GFX_BIND_UNIFORM_BUFFER && kind <= NHAL_GFX_BIND_READ_STORAGE_BUFFER && e->buffer) {
            if (e->offset >= e->buffer->size || (e->size && e->size > e->buffer->size - e->offset))
                return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Bindungsbereich außerhalb des Puffers");
            slots[e->slot] = nhal_gfx_slot_buffer(e->buffer->usage, e->offset);
            res[e->slot] = (vk_slot){ e->buffer->buf, e->offset, e->size ? e->size : VK_WHOLE_SIZE, VK_NULL_HANDLE, VK_NULL_HANDLE };
        } else if ((kind == NHAL_GFX_BIND_SAMPLED_TEXTURE || kind == NHAL_GFX_BIND_STORAGE_TEXTURE ||
                    kind == NHAL_GFX_BIND_DEPTH_TEXTURE) && e->texture) {
            slots[e->slot] = nhal_gfx_slot_texture(e->texture->usage, e->texture->format, &e->texture->sub);
            res[e->slot].view = e->texture->sview;
        } else if ((kind == NHAL_GFX_BIND_SAMPLER || kind == NHAL_GFX_BIND_COMPARISON_SAMPLER) && e->sampler) {
            slots[e->slot] = nhal_gfx_slot_sampler(e->sampler->compare);
            res[e->slot].sampler = e->sampler->sampler;
        }
    }
    if ((s = nhal_gfx_check_group(l, d->entries, d->entry_count, slots)).code) return s;
    nhal_gfx_group* g = (nhal_gfx_group*)nhal_vk_alloc(sizeof *g);
    if (!g) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Gruppe");
    VkDescriptorPoolSize sizes[NHAL_GFX_MAX_BINDINGS];
    for (uint32_t i = 0; i < l->count; ++i) sizes[i] = (VkDescriptorPoolSize){ descriptor_type(l->bindings[i].kind), 1 };
    VkDescriptorPoolCreateInfo pci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pci.maxSets = 1;
    pci.poolSizeCount = l->count;
    pci.pPoolSizes = sizes;
    VkDescriptorSetAllocateInfo alloc_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    alloc_info.descriptorSetCount = 1;
    alloc_info.pSetLayouts = &d->layout->dsl;
    if (!VK_OK(vkCreateDescriptorPool(nhal_vk.device, &pci, NULL, &g->pool)) ||
        (alloc_info.descriptorPool = g->pool, !VK_OK(vkAllocateDescriptorSets(nhal_vk.device, &alloc_info, &g->set)))) {
        if (g->pool) vkDestroyDescriptorPool(nhal_vk.device, g->pool, NULL);
        nhal_vk_free(g, sizeof *g);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Deskriptoren ließen sich nicht anlegen");
    }
    VkWriteDescriptorSet w[NHAL_GFX_MAX_BINDINGS];
    VkDescriptorBufferInfo bi[NHAL_GFX_MAX_BINDINGS];
    VkDescriptorImageInfo ii[NHAL_GFX_MAX_BINDINGS];
    VkWriteDescriptorSetAccelerationStructureKHR aw[NHAL_GFX_MAX_BINDINGS];
    memset(w, 0, sizeof w);
    for (uint32_t i = 0; i < l->count; ++i) {
        const uint32_t slot = l->bindings[i].slot;
        fill_write(&w[i], &bi[i], &ii[i], &aw[i], kinds[slot], &res[slot]);
        w[i].dstSet = g->set;
        w[i].dstBinding = slot;
    }
    vkUpdateDescriptorSets(nhal_vk.device, l->count, w, 0, NULL);
    g->layout = *l;
    if (d->pool) {
        g->owner_pool = d->pool;
        nhal_gfx_pool_add(d->pool, g);
    }
    *out = g;
    return nhal_status_ok();
}

static void free_group(nhal_gfx_group* g) {
    garbage gb;
    memset(&gb, 0, sizeof gb);
    gb.dpool = g->pool;
    trash(gb);
    nhal_vk_free(g, sizeof *g);
}

static void group_destroy(nhal_gfx_group* g) {
    if (g && !g->owner_pool) free_group(g);
}

static nhal_status group_pool_create(const nhal_gfx_group_pool_desc* d, nhal_gfx_group_pool** out) {
    return nhal_gfx_pool_create(nhal_vk.alloc, d, out);
}
static void group_pool_reset(nhal_gfx_group_pool* p) { nhal_gfx_pool_reset(p, free_group); }
static void group_pool_destroy(nhal_gfx_group_pool* p) { nhal_gfx_pool_destroy(nhal_vk.alloc, p, free_group); }

/* ── Pipelines ─────────────────────────────────────────────────────────── */

void nhal_vk_layouts_of(const nhal_gfx_group_layout* const in[NHAL_GFX_MAX_GROUPS], const nhal_gfx_layout* out[NHAL_GFX_MAX_GROUPS],
                        VkDescriptorSetLayout dsl[NHAL_GFX_MAX_GROUPS]) {
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) {
        out[g] = in[g] ? &in[g]->layout : NULL;
        dsl[g] = in[g] ? in[g]->dsl : VK_NULL_HANDLE;
    }
}

/* Pipeline-Layout: Set 0 = Slots (Push-Deskriptoren) oder Gruppe 0, Sets 1–2 Gruppen, Lücken leer. */
nhal_status nhal_vk_make_layout(nhal_gfx_pipeline* p, const VkDescriptorSetLayout groups[NHAL_GFX_MAX_GROUPS]) {
    const nhal_gfx_pipeline_layout* pl = &p->pl;
    if (pl->slots.count && !VK_OK(make_dsl(&pl->slots, true, &p->slot_dsl)))
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Layout der Slot-Bindungen fehlgeschlagen");
    VkDescriptorSetLayout sets[NHAL_GFX_MAX_GROUPS];
    uint32_t n = 0;
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) {
        if ((pl->group_mask & (1u << g)) || (g == 0 && pl->slots.count)) n = g + 1u;
    }
    for (uint32_t g = 0; g < n; ++g) {
        sets[g] = (g == 0 && pl->slots.count) ? p->slot_dsl : groups[g] ? groups[g] : nhal_vk.empty_dsl;
    }
    const VkPushConstantRange pc = { VK_SHADER_STAGE_ALL, 0, NHAL_GFX_MAX_CONSTANTS };
    VkPipelineLayoutCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    ci.setLayoutCount = n;
    ci.pSetLayouts = sets;
    ci.pushConstantRangeCount = pl->constants_size ? 1u : 0u;
    ci.pPushConstantRanges = &pc;
    if (!VK_OK(vkCreatePipelineLayout(nhal_vk.device, &ci, NULL, &p->layout)))
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkCreatePipelineLayout fehlgeschlagen");
    return nhal_status_ok();
}

void nhal_vk_free_pipeline(nhal_gfx_pipeline* p) {
    garbage g;
    memset(&g, 0, sizeof g);
    g.pipeline = p->pipeline;
    g.layout = p->layout;
    g.dsl = p->slot_dsl;
    trash(g);
    nhal_vk_free(p, sizeof *p);
}


static VkFormat vertex_format(nhal_gfx_vertex_format f) {
    switch (f) {
    case NHAL_GFX_VERTEX_FLOAT32: return VK_FORMAT_R32_SFLOAT;
    case NHAL_GFX_VERTEX_FLOAT32X2: return VK_FORMAT_R32G32_SFLOAT;
    case NHAL_GFX_VERTEX_FLOAT32X3: return VK_FORMAT_R32G32B32_SFLOAT;
    case NHAL_GFX_VERTEX_FLOAT32X4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case NHAL_GFX_VERTEX_UNORM8X4: return VK_FORMAT_R8G8B8A8_UNORM;
    default: return VK_FORMAT_R32_UINT;
    }
}

static VkCompareOp compare_op(nhal_gfx_compare c) {
    switch (c) {
    case NHAL_GFX_COMPARE_LESS_EQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case NHAL_GFX_COMPARE_GREATER: return VK_COMPARE_OP_GREATER;
    case NHAL_GFX_COMPARE_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case NHAL_GFX_COMPARE_EQUAL: return VK_COMPARE_OP_EQUAL;
    case NHAL_GFX_COMPARE_NOT_EQUAL: return VK_COMPARE_OP_NOT_EQUAL;
    case NHAL_GFX_COMPARE_ALWAYS: return VK_COMPARE_OP_ALWAYS;
    case NHAL_GFX_COMPARE_NEVER: return VK_COMPARE_OP_NEVER;
    default: return VK_COMPARE_OP_LESS;
    }
}

static VkStencilOp stencil_op(nhal_gfx_stencil_op o) {
    switch (o) {
    case NHAL_GFX_STENCIL_ZERO: return VK_STENCIL_OP_ZERO;
    case NHAL_GFX_STENCIL_REPLACE: return VK_STENCIL_OP_REPLACE;
    case NHAL_GFX_STENCIL_INVERT: return VK_STENCIL_OP_INVERT;
    case NHAL_GFX_STENCIL_INCREMENT_CLAMP: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case NHAL_GFX_STENCIL_DECREMENT_CLAMP: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case NHAL_GFX_STENCIL_INCREMENT_WRAP: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case NHAL_GFX_STENCIL_DECREMENT_WRAP: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

static void blend_state(const nhal_gfx_color_target* t, VkPipelineColorBlendAttachmentState* b) {
    memset(b, 0, sizeof *b);
    const uint32_t m = t->write_mask ? t->write_mask : NHAL_GFX_WRITE_ALL; /* Bits wie VkColorComponentFlags */
    b->colorWriteMask = m;
    if (t->blend == NHAL_GFX_BLEND_NONE) return;
    b->blendEnable = VK_TRUE;
    b->colorBlendOp = b->alphaBlendOp = VK_BLEND_OP_ADD;
    switch (t->blend) {
    case NHAL_GFX_BLEND_PREMULTIPLIED:
        b->srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        b->dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        b->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        b->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    case NHAL_GFX_BLEND_ADDITIVE:
        b->srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        b->dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        b->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        b->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        break;
    case NHAL_GFX_BLEND_ADD:
        b->srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        b->dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        b->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        b->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        break;
    case NHAL_GFX_BLEND_MULTIPLY:
        b->srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
        b->dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        b->srcAlphaBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
        b->dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        break;
    default:
        b->srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        b->dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        b->srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        b->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    }
}

/* Gemeinsamer Teil für Render- und Mesh-Pipelines: Ziele, Raster, Tiefe, Mischen. */
typedef nhal_vk_gfx_state gfx_state;

void nhal_vk_fill_gfx_state(gfx_state* g, uint32_t color_count, const nhal_gfx_color_target* colors, nhal_gfx_format depth,
                           bool test, bool write, nhal_gfx_compare cmp, nhal_gfx_cull cull, nhal_gfx_front_face front,
                           uint32_t samples) {
    memset(g, 0, sizeof *g);
    for (uint32_t i = 0; i < color_count; ++i) {
        g->formats[i] = nhal_vk_format(colors[i].format);
        blend_state(&colors[i], &g->blends[i]);
    }
    g->rendering = (VkPipelineRenderingCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    g->rendering.colorAttachmentCount = color_count;
    g->rendering.pColorAttachmentFormats = g->formats;
    g->rendering.depthAttachmentFormat = depth != NHAL_GFX_FORMAT_NONE ? nhal_vk_format(depth) : VK_FORMAT_UNDEFINED;
    g->rendering.stencilAttachmentFormat = nhal_gfx_has_stencil(depth) ? nhal_vk_format(depth) : VK_FORMAT_UNDEFINED;
    g->blend = (VkPipelineColorBlendStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    g->blend.attachmentCount = color_count;
    g->blend.pAttachments = g->blends;
    g->raster = (VkPipelineRasterizationStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    g->raster.polygonMode = VK_POLYGON_MODE_FILL;
    g->raster.lineWidth = 1.0f;
    g->raster.cullMode = cull == NHAL_GFX_CULL_BACK ? VK_CULL_MODE_BACK_BIT : cull == NHAL_GFX_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT
                                                                                                        : VK_CULL_MODE_NONE;
    /* Der Viewport ist gespiegelt (y nach oben wie bei Metal/WebGPU); das dreht auch den Drehsinn. */
    g->raster.frontFace = front == NHAL_GFX_FRONT_CW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    g->ms = (VkPipelineMultisampleStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    g->ms.rasterizationSamples = samples == 4 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    g->depth = (VkPipelineDepthStencilStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    g->depth.depthTestEnable = depth != NHAL_GFX_FORMAT_NONE;
    g->depth.depthWriteEnable = write;
    g->depth.depthCompareOp = test ? compare_op(cmp) : VK_COMPARE_OP_ALWAYS;
    g->viewport = (VkPipelineViewportStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    g->viewport.viewportCount = g->viewport.scissorCount = 1;
    g->dyn_states[0] = VK_DYNAMIC_STATE_VIEWPORT;
    g->dyn_states[1] = VK_DYNAMIC_STATE_SCISSOR;
    g->dyn_states[2] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;
    g->dynamic = (VkPipelineDynamicStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    g->dynamic.dynamicStateCount = 3;
    g->dynamic.pDynamicStates = g->dyn_states;
}

static nhal_status render_pipeline_create(const nhal_gfx_render_pipeline_desc* d, nhal_gfx_pipeline** out) {
    if (!out || !d) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc oder out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    const nhal_gfx_layout* groups[NHAL_GFX_MAX_GROUPS];
    VkDescriptorSetLayout gdsl[NHAL_GFX_MAX_GROUPS];
    nhal_vk_layouts_of(d->groups, groups, gdsl);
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

    nhal_gfx_pipeline* p = (nhal_gfx_pipeline*)nhal_vk_alloc(sizeof *p);
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Pipeline");
    p->kind = VK_NHAL_RENDER;
    p->pl = layout;
    p->shape = shape;
    VkShaderModule mods[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    bool owned[2] = { false, false };
    const char* entries[2] = { "main", "main" };
    VkPipelineShaderStageCreateInfo stages[2];
    uint32_t nst = 0;
    s = nhal_vk_stage_module(d->shader, d->vertex_entry, VK_SHADER_STAGE_VERTEX_BIT, NULL, &mods[0], &owned[0], &entries[0]);
    if (!s.code && d->fragment_entry)
        s = nhal_vk_stage_module(d->shader, d->fragment_entry, VK_SHADER_STAGE_FRAGMENT_BIT, NULL, &mods[1], &owned[1],
                                 &entries[1]);
    if (!s.code) s = nhal_vk_make_layout(p, gdsl);
    if (!s.code) {
        stages[nst++] = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                           VK_SHADER_STAGE_VERTEX_BIT, mods[0], entries[0], NULL };
        if (mods[1])
            stages[nst++] = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                               VK_SHADER_STAGE_FRAGMENT_BIT, mods[1], entries[1], NULL };
        VkVertexInputBindingDescription vb[NHAL_GFX_MAX_VERTEX_BUFFERS];
        VkVertexInputAttributeDescription va[NHAL_GFX_MAX_VERTEX_BUFFERS * NHAL_GFX_MAX_VERTEX_ATTRIBUTES];
        uint32_t na = 0;
        for (uint32_t i = 0; i < d->vertex_buffer_count; ++i) {
            const nhal_gfx_vertex_buffer_layout* l = &d->vertex_buffers[i];
            vb[i] = (VkVertexInputBindingDescription){ i, l->stride, l->per_instance ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                                    : VK_VERTEX_INPUT_RATE_VERTEX };
            for (uint32_t a = 0; a < l->attribute_count; ++a) {
                va[na++] = (VkVertexInputAttributeDescription){ l->attributes[a].location, i,
                                                                vertex_format(l->attributes[a].format), l->attributes[a].offset };
            }
        }
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        vi.vertexBindingDescriptionCount = d->vertex_buffer_count;
        vi.pVertexBindingDescriptions = vb;
        vi.vertexAttributeDescriptionCount = na;
        vi.pVertexAttributeDescriptions = va;
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = d->topology == NHAL_GFX_TRIANGLE_STRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                    : d->topology == NHAL_GFX_LINES          ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                    : d->topology == NHAL_GFX_POINTS         ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                                                             : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        gfx_state g;
        nhal_vk_fill_gfx_state(&g, d->color_count, d->colors, d->depth_format, d->depth_test, d->depth_write, d->depth_compare,
                       d->cull, d->front_face, shape.samples);
        if (d->stencil_test) {
            g.depth.stencilTestEnable = VK_TRUE;
            const nhal_gfx_stencil_face* f[2] = { &d->stencil_front, &d->stencil_back };
            VkStencilOpState* o[2] = { &g.depth.front, &g.depth.back };
            for (int i = 0; i < 2; ++i) {
                o[i]->failOp = stencil_op(f[i]->fail_op);
                o[i]->passOp = stencil_op(f[i]->pass_op);
                o[i]->depthFailOp = stencil_op(f[i]->depth_fail_op);
                o[i]->compareOp = compare_op(f[i]->compare);
                o[i]->compareMask = nhal_gfx_stencil_mask(d->stencil_read_mask);
                o[i]->writeMask = nhal_gfx_stencil_mask(d->stencil_write_mask);
            }
        }
        if (d->depth_bias || d->depth_bias_slope != 0.0f || d->depth_bias_clamp != 0.0f) {
            g.raster.depthBiasEnable = VK_TRUE;
            g.raster.depthBiasConstantFactor = (float)d->depth_bias;
            g.raster.depthBiasSlopeFactor = d->depth_bias_slope;
            g.raster.depthBiasClamp = d->depth_bias_clamp;
        }
        VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        ci.pNext = &g.rendering;
        ci.stageCount = nst;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &g.viewport;
        ci.pRasterizationState = &g.raster;
        ci.pMultisampleState = &g.ms;
        ci.pDepthStencilState = &g.depth;
        ci.pColorBlendState = &g.blend;
        ci.pDynamicState = &g.dynamic;
        ci.layout = p->layout;
        if (!VK_OK(vkCreateGraphicsPipelines(nhal_vk.device, VK_NULL_HANDLE, 1, &ci, NULL, &p->pipeline)))
            s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vulkan lehnt die Pipeline ab");
    }
    for (int i = 0; i < 2; ++i) {
        if (owned[i]) vkDestroyShaderModule(nhal_vk.device, mods[i], NULL);
    }
    if (s.code) {
        nhal_vk_free_pipeline(p);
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
    VkDescriptorSetLayout gdsl[NHAL_GFX_MAX_GROUPS];
    nhal_vk_layouts_of(d->groups, groups, gdsl);
    nhal_gfx_pipeline_layout layout;
    if ((s = nhal_gfx_make_pipeline_layout(d->bindings, d->binding_count, groups, d->constants_size,
                                           NHAL_GFX_STAGE_COMPUTE, "Compute-Bindungen brauchen stages = COMPUTE", &layout))
            .code)
        return s;
    const uint32_t* wg = d->workgroup_size;
    if (!wg[0] || !wg[1] || !wg[2] || (uint64_t)wg[0] * wg[1] * wg[2] > 256u)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "workgroup_size: jede Achse > 0, zusammen höchstens 256");
    if (!d->shader || !d->entry) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Shader oder entry fehlt");
    nhal_gfx_pipeline* p = (nhal_gfx_pipeline*)nhal_vk_alloc(sizeof *p);
    if (!p) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Pipeline");
    p->kind = VK_NHAL_COMPUTE;
    p->pl = layout;
    VkShaderModule mod = VK_NULL_HANDLE;
    bool owned = false;
    const char* entry = "main";
    s = nhal_vk_stage_module(d->shader, d->entry, VK_SHADER_STAGE_COMPUTE_BIT, wg, &mod, &owned, &entry);
    if (!s.code) s = nhal_vk_make_layout(p, gdsl);
    if (!s.code) {
        VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        ci.stage = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                      VK_SHADER_STAGE_COMPUTE_BIT, mod, entry, NULL };
        ci.layout = p->layout;
        if (!VK_OK(vkCreateComputePipelines(nhal_vk.device, VK_NULL_HANDLE, 1, &ci, NULL, &p->pipeline)))
            s = nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vulkan lehnt die Compute-Pipeline ab");
    }
    if (owned) vkDestroyShaderModule(nhal_vk.device, mod, NULL);
    if (s.code) {
        nhal_vk_free_pipeline(p);
        return s;
    }
    *out = p;
    return nhal_status_ok();
}

static void pipeline_destroy(nhal_gfx_pipeline* p) {
    if (p) nhal_vk_free_pipeline(p);
}

/* ── Abfragen ──────────────────────────────────────────────────────────── */

static nhal_status query_set_create(const nhal_gfx_query_set_desc* d, nhal_gfx_query_set** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if ((s = nhal_gfx_check_query_set_desc(d, V.timestamps)).code) return s;
    nhal_gfx_query_set* q = (nhal_gfx_query_set*)nhal_vk_alloc(sizeof *q);
    if (!q) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Abfragen");
    VkQueryPoolCreateInfo ci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    ci.queryType = d->type == NHAL_GFX_QUERY_OCCLUSION ? VK_QUERY_TYPE_OCCLUSION : VK_QUERY_TYPE_TIMESTAMP;
    ci.queryCount = d->count;
    if (!VK_OK(vkCreateQueryPool(nhal_vk.device, &ci, NULL, &q->pool))) {
        nhal_vk_free(q, sizeof *q);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkCreateQueryPool fehlgeschlagen");
    }
    vkCmdResetQueryPool(upload_cb(), q->pool, 0, d->count); /* Werte vor dem ersten Lesen definiert */
    q->desc = *d;
    *out = q;
    return nhal_status_ok();
}

static void query_set_destroy(nhal_gfx_query_set* q) {
    if (!q) return;
    garbage g;
    memset(&g, 0, sizeof g);
    g.qpool = q->pool;
    trash(g);
    nhal_vk_free(q, sizeof *q);
}

/* ── Befehlslisten ─────────────────────────────────────────────────────── */

static nhal_status commands_begin(nhal_gfx_commands** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    nhal_gfx_commands* c = (nhal_gfx_commands*)nhal_vk_alloc(sizeof *c);
    if (!c) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Befehlsliste");
    c->cb = begin_cb();
    if (!c->cb) {
        nhal_vk_free(c, sizeof *c);
        return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "vkAllocateCommandBuffers fehlgeschlagen");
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
    if (c->pass.kind != VK_PASS_NONE) {
        pass_end(&c->pass);
        nhal_vk_record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "submit mit offenem Pass"));
    }
    vkEndCommandBuffer(c->cb);
    nhal_status s = c->error;
    --V.open_lists;
    if (s.code == NHAL_OK) {
        VkCommandBuffer up = take_upload();
        if (submit(up, c->cb, NULL)) {
            ++V.user;
            if (grow((void**)&V.pending, &V.cap_pending, sizeof(user_serial), V.npending + 1u)) {
                V.pending[V.npending++] = (user_serial){ V.user, V.submitted };
            } else {
                vkQueueWaitIdle(nhal_vk.queue); /* ohne Liste lieber warten */
                V.user_done = V.user;
            }
            if (serial) *serial = V.user;
            nhal_gfx_fence_signal(&c->fences, V.user);
        } else {
            s = nhal_status_error(NHAL_ERR_IO, "Abschicken fehlgeschlagen (Details: take_error)");
        }
        release_cb_after(up);
        release_cb_after(c->cb);
    } else {
        vkFreeCommandBuffers(nhal_vk.device, nhal_vk.pool, 1, &c->cb); /* nie abgeschickt */
    }
    nhal_gfx_fence_signal(&c->fences, 0); /* nur noch nicht gesetzte (Fehlerfall) */
    stamp_garbage();
    collect_garbage();
    nhal_vk_free(c, sizeof *c);
    return s;
}

static uint64_t gfx_completed(void) {
    if (!nhal_vk.device) return 0;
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
    VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
    wi.semaphoreCount = 1;
    wi.pSemaphores = &V.timeline;
    wi.pValues = &value;
    const VkResult r = vkWaitSemaphores(nhal_vk.device, &wi, timeout_ns);
    advance_user();
    return r == VK_SUCCESS ? nhal_status_ok() : nhal_status_error(NHAL_ERR_BUSY, "Zeit abgelaufen, GPU noch nicht so weit");
}

static nhal_status fence_create(nhal_gfx_fence** out) {
    if (!out) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "out ist NULL");
    *out = (nhal_gfx_fence*)nhal_vk_alloc(sizeof **out);
    return *out ? nhal_status_ok() : nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für den Fence");
}
static void fence_destroy(nhal_gfx_fence* f) {
    if (f) nhal_vk_free(f, sizeof *f);
}
static void commands_signal_fence(nhal_gfx_commands* c, nhal_gfx_fence* f) {
    if (!c) return;
    if (!f || !nhal_gfx_fence_add(&c->fences, f))
        nhal_vk_record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Fence fehlt oder mehr als NHAL_GFX_MAX_FENCES"));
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
    if (c->pass.kind != VK_PASS_NONE) {
        nhal_vk_record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kopieren geht nicht in einem offenen Pass"));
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
    full_barrier(c->cb);
    const VkBufferCopy r = { so, dof, size };
    vkCmdCopyBuffer(c->cb, src->buf, dst->buf, 1, &r);
    full_barrier(c->cb);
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
    full_barrier(c->cb);
    VkBufferImageCopy r;
    memset(&r, 0, sizeof r);
    r.bufferOffset = offset;
    r.bufferRowLength = bpr / bpp;
    r.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, src->sub.base_mip, src->sub.base_layer, 1 };
    r.imageExtent = (VkExtent3D){ src->width, src->height, 1 };
    vkCmdCopyImageToBuffer(c->cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->buf, 1, &r);
    full_barrier(c->cb);
}

static void commands_resolve_queries(nhal_gfx_commands* c, nhal_gfx_query_set* q, uint32_t first, uint32_t count,
                                     nhal_gfx_buffer* dst, uint64_t offset) {
    if (!c) return;
    if (!q || !dst) REC(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Abfragen oder Ziel fehlen"));
    const nhal_status s = nhal_gfx_check_resolve(&q->desc, first, count, dst->size, dst->usage, offset);
    if (s.code) REC(c, s);
    if (!can_copy(c)) return;
    full_barrier(c->cb);
    vkCmdCopyQueryPoolResults(c->cb, q->pool, first, count, dst->buf, offset, 8,
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    full_barrier(c->cb);
}

/* ── Passes ────────────────────────────────────────────────────────────── */

static nhal_gfx_pass* open_pass(nhal_gfx_commands* c) {
    if (!c) return NULL;
    if (c->pass.kind != VK_PASS_NONE) {
        nhal_vk_record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Es ist schon ein Pass offen"));
        return NULL;
    }
    nhal_gfx_pass* p = &c->pass;
    nhal_gfx_commands* owner = p->owner;
    memset(p, 0, sizeof *p);
    p->owner = owner;
    return p;
}

static nhal_gfx_tex_info tex_info(const nhal_gfx_texture* t) {
    nhal_gfx_tex_info i;
    memset(&i, 0, sizeof i);
    if (t) i = nhal_gfx_tex_info_of(&t->sub, t->samples ? t->samples : 1u, t->usage, t->format);
    return i;
}

static nhal_gfx_pass* fail(nhal_gfx_commands* c, nhal_status s) {
    nhal_vk_record(c, s);
    return NULL;
}

static void timestamps_begin(nhal_gfx_pass* p, const nhal_gfx_pass_timestamps* t) {
    if (!t || !t->set) return;
    VkCommandBuffer cb = p->owner->cb;
    vkCmdResetQueryPool(cb, t->set->pool, t->begin_index, 1);
    vkCmdResetQueryPool(cb, t->set->pool, t->end_index, 1);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, t->set->pool, t->begin_index);
    p->ts_set = t->set;
    p->ts_end = t->end_index;
}

static void set_viewport(VkCommandBuffer cb, float x, float y, float w, float h) {
    const VkViewport vp = { x, y + h, w, -h, 0.0f, 1.0f }; /* gespiegelt: y nach oben wie bei Metal und WebGPU */
    vkCmdSetViewport(cb, 0, 1, &vp);
}

static uint32_t depth_resolve_support(void) { return V.depth_resolve; }

static VkResolveModeFlagBits vk_resolve(nhal_gfx_resolve_mode m) {
    return m == NHAL_GFX_RESOLVE_SAMPLE0 ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT
         : m == NHAL_GFX_RESOLVE_MIN     ? VK_RESOLVE_MODE_MIN_BIT
         : m == NHAL_GFX_RESOLVE_MAX     ? VK_RESOLVE_MODE_MAX_BIT
                                         : VK_RESOLVE_MODE_NONE;
}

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
    VkCommandBuffer cb = c->cb;
    full_barrier(cb);
    if (d->occlusion) {
        vkCmdResetQueryPool(cb, d->occlusion->pool, 0, d->occlusion->desc.count); /* wie dokumentiert: zurücksetzen */
        p->occlusion = d->occlusion;
    }
    timestamps_begin(p, &d->timestamps);
    VkRenderingAttachmentInfo ca[NHAL_GFX_MAX_COLOR_TARGETS];
    for (uint32_t i = 0; i < n; ++i) {
        const nhal_gfx_color_attachment* a = &d->colors[i];
        ca[i] = (VkRenderingAttachmentInfo){ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        ca[i].imageView = a->texture->view;
        ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (a->resolve) {
            ca[i].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            ca[i].resolveImageView = a->resolve->view;
            ca[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        ca[i].loadOp = a->load == NHAL_GFX_LOAD_KEEP ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca[i].storeOp = a->store == NHAL_GFX_STORE_DISCARD ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        memcpy(ca[i].clearValue.color.float32, a->clear_color, sizeof a->clear_color);
    }
    VkRenderingAttachmentInfo da = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    if (d->depth) {
        da.imageView = d->depth->view;
        da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        da.loadOp = d->depth_load == NHAL_GFX_LOAD_KEEP ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = d->depth_store == NHAL_GFX_STORE_DISCARD ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        da.clearValue.depthStencil.depth = d->clear_depth;
        if (d->depth_resolve_mode) {
            da.resolveMode = vk_resolve(d->depth_resolve_mode);
            da.resolveImageView = d->depth_resolve->view;
            da.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
    }
    VkRenderingAttachmentInfo sa = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    const bool stencil = d->depth && nhal_gfx_has_stencil(d->depth->format);
    if (stencil) {
        sa.imageView = d->depth->view;
        sa.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        sa.loadOp = d->stencil_load == NHAL_GFX_LOAD_KEEP ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        sa.storeOp = d->stencil_store == NHAL_GFX_STORE_DISCARD ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        sa.clearValue.depthStencil.stencil = d->clear_stencil & 0xFFu;
        if (d->stencil_resolve_mode) {
            sa.resolveMode = vk_resolve(d->stencil_resolve_mode);
            sa.resolveImageView = d->depth_resolve->view;
            sa.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
    }
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = (VkRect2D){ { 0, 0 }, { p->width, p->height } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = n;
    ri.pColorAttachments = ca;
    ri.pDepthAttachment = d->depth ? &da : NULL;
    ri.pStencilAttachment = stencil ? &sa : NULL;
    vkCmdBeginRendering(cb, &ri);
    vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    set_viewport(cb, 0, 0, (float)p->width, (float)p->height);
    const VkRect2D sc = { { 0, 0 }, { p->width, p->height } };
    vkCmdSetScissor(cb, 0, 1, &sc);
    p->kind = VK_PASS_RENDER;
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
    full_barrier(c->cb);
    timestamps_begin(p, t);
    p->kind = VK_PASS_COMPUTE;
    p->manual_barriers = d && d->manual_barriers;
    return p;
}

static void pass_end(nhal_gfx_pass* p) {
    if (!p || p->kind == VK_PASS_NONE) return;
    VkCommandBuffer cb = p->owner->cb;
    if (p->occlusion_open) {
        vkCmdEndQuery(cb, p->occlusion->pool, p->occlusion_index);
        nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pass_end mit offener Occlusion-Abfrage"));
    }
    if (p->kind == VK_PASS_RENDER) vkCmdEndRendering(cb);
    if (p->ts_set) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, p->ts_set->pool, p->ts_end);
    full_barrier(cb);
    p->kind = VK_PASS_NONE;
}

static bool pass_open(nhal_gfx_pass* p) {
    if (!p) return false;
    if (p->kind == VK_PASS_NONE) {
        nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pass ist schon beendet"));
        return false;
    }
    return true;
}

static VkPipelineBindPoint bind_point(const nhal_gfx_pass* p) {
    return p->kind == VK_PASS_COMPUTE ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
}

static void pass_set_pipeline(nhal_gfx_pass* p, nhal_gfx_pipeline* pl) {
    if (!pass_open(p)) return;
    if (!pl) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pipeline ist NULL"));
    const bool compute = pl->kind == VK_NHAL_COMPUTE;
    if (compute != (p->kind == VK_PASS_COMPUTE))
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pipeline-Art passt nicht zum Pass"));
    if (!compute && !nhal_gfx_shape_equal(&pl->shape, &p->shape))
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Formate oder sample_count der Pipeline passen nicht zu den Zielen"));
    vkCmdBindPipeline(p->owner->cb, bind_point(p), pl->pipeline);
    p->pipeline = pl;
    memset(p->applied, 0, sizeof p->applied); /* anderes Layout: alles neu binden */
    p->slots_dirty = p->constants_dirty = true;
}

static bool check_slot(nhal_gfx_pass* p, uint32_t slot) {
    if (!pass_open(p)) return false;
    if (slot >= NHAL_GFX_MAX_BINDINGS) {
        nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Slot über NHAL_GFX_MAX_BINDINGS"));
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
    p->res[slot] = (vk_slot){ b->buf, offset, size ? size : VK_WHOLE_SIZE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    p->slots_dirty = true;
}

static void pass_set_texture(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_texture* t) {
    if (!check_slot(p, slot)) return;
    if (!t) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur ist NULL"));
    p->slots[slot] = nhal_gfx_slot_texture(t->usage, t->format, &t->sub);
    p->res[slot] = (vk_slot){ VK_NULL_HANDLE, 0, 0, t->sview, VK_NULL_HANDLE };
    p->slots_dirty = true;
}

static void pass_set_sampler(nhal_gfx_pass* p, uint32_t slot, nhal_gfx_sampler* s) {
    if (!check_slot(p, slot)) return;
    nhal_status ks = nhal_gfx_check_sampler_slot(slot);
    if (ks.code) REC(p->owner, ks);
    if (!s) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Sampler ist NULL"));
    p->slots[slot] = nhal_gfx_slot_sampler(s->compare);
    p->res[slot] = (vk_slot){ VK_NULL_HANDLE, 0, 0, VK_NULL_HANDLE, s->sampler };
    p->slots_dirty = true;
}

static void pass_set_group(nhal_gfx_pass* p, uint32_t index, nhal_gfx_group* g) {
    if (!pass_open(p)) return;
    if (index >= NHAL_GFX_MAX_GROUPS || !g)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Gruppe fehlt oder Index über NHAL_GFX_MAX_GROUPS"));
    p->groups[index] = g;
    p->applied[index] = NULL;
}

static void pass_set_constants(nhal_gfx_pass* p, const void* data, uint32_t size) {
    if (!pass_open(p)) return;
    const nhal_status s = nhal_gfx_check_constants(data, size);
    if (s.code) REC(p->owner, s);
    memcpy(p->constants, data, size);
    p->constants_size = size;
    p->constants_dirty = true;
}

static bool render_only(nhal_gfx_pass* p, const char* what) {
    if (!pass_open(p)) return false;
    if (p->kind != VK_PASS_RENDER) {
        nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, what));
        return false;
    }
    return true;
}

static void pass_set_vertex_buffer(nhal_gfx_pass* p, uint32_t index, nhal_gfx_buffer* b, uint64_t offset) {
    if (!render_only(p, "Vertex-Puffer gibt es nur im Render-Pass")) return;
    if (index >= NHAL_GFX_MAX_VERTEX_BUFFERS || !b || !(b->usage & NHAL_GFX_BUFFER_VERTEX) || offset % 4u || offset >= b->size)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vertex-Puffer: Index, Usage VERTEX oder Offset ungültig"));
    const VkDeviceSize off = offset;
    vkCmdBindVertexBuffers(p->owner->cb, index, 1, &b->buf, &off);
}

static void pass_set_index_buffer(nhal_gfx_pass* p, nhal_gfx_buffer* b, nhal_gfx_index_format f, uint64_t offset) {
    if (!render_only(p, "Index-Puffer gibt es nur im Render-Pass")) return;
    const uint64_t isz = f == NHAL_GFX_INDEX_UINT32 ? 4u : 2u;
    if (!b || !(b->usage & NHAL_GFX_BUFFER_INDEX) || offset % isz || offset >= b->size)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Index-Puffer: Usage INDEX oder Offset ungültig"));
    vkCmdBindIndexBuffer(p->owner->cb, b->buf, offset, f == NHAL_GFX_INDEX_UINT32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    p->has_index = true;
}

static void pass_set_viewport(nhal_gfx_pass* p, float x, float y, float w, float h) {
    if (!render_only(p, "Viewport gibt es nur im Render-Pass")) return;
    if (!(w > 0.0f) || !(h > 0.0f)) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Viewport ohne Fläche"));
    set_viewport(p->owner->cb, x, y, w, h);
}

static void pass_set_scissor(nhal_gfx_pass* p, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!render_only(p, "Scissor gibt es nur im Render-Pass")) return;
    const nhal_status s = nhal_gfx_check_scissor(x, y, w, h, p->width, p->height);
    if (s.code) REC(p->owner, s);
    const VkRect2D r = { { (int32_t)x, (int32_t)y }, { w, h } };
    vkCmdSetScissor(p->owner->cb, 0, 1, &r);
}

bool nhal_vk_ready_to_draw(nhal_gfx_pass* p, vk_pipeline_kind want) {
    if (!pass_open(p)) return false;
    if (!p->pipeline || p->pipeline->kind != want) {
        nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine oder eine unpassende Pipeline gesetzt"));
        return false;
    }
    nhal_gfx_pipeline* pl = p->pipeline;
    const nhal_gfx_layout* bound[NHAL_GFX_MAX_GROUPS];
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) bound[g] = p->groups[g] ? &p->groups[g]->layout : NULL;
    nhal_status s = nhal_gfx_check_bound(&pl->pl.slots, p->slots);
    if (!s.code) s = nhal_gfx_check_groups_bound(&pl->pl, bound, p->constants_size);
    if (s.code) {
        nhal_vk_record(p->owner, s);
        return false;
    }
    VkCommandBuffer cb = p->owner->cb;
    const VkPipelineBindPoint bp = bind_point(p);
    for (uint32_t g = 0; g < NHAL_GFX_MAX_GROUPS; ++g) {
        if (!(pl->pl.group_mask & (1u << g)) || p->applied[g] == p->groups[g]) continue;
        vkCmdBindDescriptorSets(cb, bp, pl->layout, g, 1, &p->groups[g]->set, 0, NULL);
        p->applied[g] = p->groups[g];
    }
    if (pl->pl.slots.count && p->slots_dirty) {
        VkWriteDescriptorSet w[NHAL_GFX_MAX_BINDINGS];
        VkDescriptorBufferInfo bi[NHAL_GFX_MAX_BINDINGS];
        VkDescriptorImageInfo ii[NHAL_GFX_MAX_BINDINGS];
        VkWriteDescriptorSetAccelerationStructureKHR aw[NHAL_GFX_MAX_BINDINGS];
        memset(w, 0, sizeof w);
        for (uint32_t i = 0; i < pl->pl.slots.count; ++i) {
            const nhal_gfx_binding_desc* b = &pl->pl.slots.bindings[i];
            fill_write(&w[i], &bi[i], &ii[i], &aw[i], b->kind, &p->res[b->slot]);
            w[i].dstBinding = b->slot;
        }
        nhal_vk.push_descriptors(cb, bp, pl->layout, 0, pl->pl.slots.count, w);
        p->slots_dirty = false;
    }
    if (pl->pl.constants_size && p->constants_dirty) {
        vkCmdPushConstants(cb, pl->layout, VK_SHADER_STAGE_ALL, 0, p->constants_size, p->constants);
        p->constants_dirty = false;
    }
    return true;
}

static void pass_draw(nhal_gfx_pass* p, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    if (!nhal_vk_ready_to_draw(p, VK_NHAL_RENDER) || !vc || !ic) return;
    vkCmdDraw(p->owner->cb, vc, ic, fv, fi);
}

static void pass_draw_indexed(nhal_gfx_pass* p, uint32_t count, uint32_t ic, uint32_t first, int32_t base, uint32_t fi) {
    if (!nhal_vk_ready_to_draw(p, VK_NHAL_RENDER)) return;
    if (!p->has_index) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kein Index-Puffer gesetzt"));
    if (!count || !ic) return;
    vkCmdDrawIndexed(p->owner->cb, count, ic, first, base, fi);
}

static bool indirect_ok(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset, uint64_t bytes) {
    if (!pass_open(p)) return false;
    const nhal_status s = b ? nhal_gfx_check_indirect(b->size, b->usage, offset, bytes)
                            : nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Argumentpuffer ist NULL");
    if (s.code) nhal_vk_record(p->owner, s);
    return s.code == NHAL_OK;
}

static void pass_draw_indirect(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset) {
    if (!indirect_ok(p, b, offset, 16u) || !nhal_vk_ready_to_draw(p, VK_NHAL_RENDER)) return;
    vkCmdDrawIndirect(p->owner->cb, b->buf, offset, 1, 16);
}

static void pass_draw_indexed_indirect(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset) {
    if (!indirect_ok(p, b, offset, 20u) || !nhal_vk_ready_to_draw(p, VK_NHAL_RENDER)) return;
    if (!p->has_index) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Kein Index-Puffer gesetzt"));
    vkCmdDrawIndexedIndirect(p->owner->cb, b->buf, offset, 1, 20);
}

static void pass_dispatch(nhal_gfx_pass* p, uint32_t x, uint32_t y, uint32_t z) {
    if (!pass_open(p)) return;
    if (p->kind != VK_PASS_COMPUTE) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "dispatch nur im Compute-Pass"));
    if (!nhal_vk_ready_to_draw(p, VK_NHAL_COMPUTE)) return;
    if (x > 65535u || y > 65535u || z > 65535u)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Höchstens 65535 Gruppen je Achse"));
    if (!x || !y || !z) return;
    vkCmdDispatch(p->owner->cb, x, y, z);
    if (!p->manual_barriers) full_barrier(p->owner->cb); /* wie Metal: Dispatches nacheinander */
}

static void pass_barrier(nhal_gfx_pass* p) {
    if (!pass_open(p)) return;
    if (p->kind != VK_PASS_COMPUTE || !p->manual_barriers)
        REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "pass_barrier nur im Compute-Pass mit manual_barriers"));
    full_barrier(p->owner->cb);
}

static void pass_set_stencil_reference(nhal_gfx_pass* p, uint32_t ref) {
    if (!render_only(p, "Stencil gibt es nur im Render-Pass")) return;
    vkCmdSetStencilReference(p->owner->cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref & 0xFFu);
}

static void pass_dispatch_indirect(nhal_gfx_pass* p, nhal_gfx_buffer* b, uint64_t offset) {
    if (!indirect_ok(p, b, offset, 12u)) return;
    if (p->kind != VK_PASS_COMPUTE) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "dispatch nur im Compute-Pass"));
    if (!nhal_vk_ready_to_draw(p, VK_NHAL_COMPUTE)) return;
    vkCmdDispatchIndirect(p->owner->cb, b->buf, offset);
    if (!p->manual_barriers) full_barrier(p->owner->cb);
}

static void pass_begin_occlusion(nhal_gfx_pass* p, uint32_t index) {
    if (!render_only(p, "Occlusion-Abfragen gibt es nur im Render-Pass")) return;
    if (!p->occlusion) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Render-Pass ohne occlusion-Set"));
    if (p->occlusion_open) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Occlusion-Abfragen nicht verschachteln"));
    if (index >= p->occlusion->desc.count) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Abfrage-Index außerhalb des Sets"));
    vkCmdBeginQuery(p->owner->cb, p->occlusion->pool, index, V.precise_occlusion ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    p->occlusion_index = index;
    p->occlusion_open = true;
}

static void pass_end_occlusion(nhal_gfx_pass* p) {
    if (!render_only(p, "Occlusion-Abfragen gibt es nur im Render-Pass")) return;
    if (!p->occlusion_open) REC(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Occlusion-Abfrage offen"));
    vkCmdEndQuery(p->owner->cb, p->occlusion->pool, p->occlusion_index);
    p->occlusion_open = false;
}

/* ── Oberflächen ───────────────────────────────────────────────────────── */

#define MAX_IMAGES 8u

struct nhal_gfx_surface {
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    nhal_gfx_texture images[MAX_IMAGES];
    uint32_t count;
    VkSemaphore acquire[MAX_IMAGES + 1u];
    VkSemaphore present[MAX_IMAGES];
    uint32_t next_acquire;
    uint32_t current; /* UINT32_MAX = keins vergeben */
    uint32_t width, height;
    nhal_gfx_format format;
    VkFormat vk_format;
    VkFormat unorm, srgb; /* angebotene Formate; srgb = VK_FORMAT_UNDEFINED, wenn keins */
    bool hdr;             /* RGBA16_SFLOAT mit EXTENDED_SRGB_LINEAR angeboten */
    VkColorSpaceKHR vk_space;
    nhal_gfx_texture* depth;
};

static bool g_have_xlib, g_have_wayland, g_have_swapchain, g_have_colorspace;

static void release_swapchain(nhal_gfx_surface* sf) {
    if (!sf->swapchain) return;
    vkDeviceWaitIdle(nhal_vk.device);
    for (uint32_t i = 0; i < sf->count; ++i) vkDestroyImageView(nhal_vk.device, sf->images[i].view, NULL);
    for (uint32_t i = 0; i <= MAX_IMAGES; ++i) {
        if (sf->acquire[i]) vkDestroySemaphore(nhal_vk.device, sf->acquire[i], NULL);
        sf->acquire[i] = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < MAX_IMAGES; ++i) {
        if (sf->present[i]) vkDestroySemaphore(nhal_vk.device, sf->present[i], NULL);
        sf->present[i] = VK_NULL_HANDLE;
    }
    vkDestroySwapchainKHR(nhal_vk.device, sf->swapchain, NULL);
    sf->swapchain = VK_NULL_HANDLE;
    sf->count = 0;
    sf->current = UINT32_MAX;
}

static nhal_status surface_create_native(const nhal_gfx_surface_desc* d, nhal_gfx_surface** out) {
    if (!out || !d || !d->handle) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "desc, handle oder out fehlt");
    *out = NULL;
    nhal_status s = not_ready();
    if (s.code) return s;
    if (d->kind != NHAL_GFX_SURFACE_XLIB && d->kind != NHAL_GFX_SURFACE_WAYLAND)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Unter Linux gibt es nur NHAL_GFX_SURFACE_XLIB und _WAYLAND");
    const bool wl = d->kind == NHAL_GFX_SURFACE_WAYLAND;
    if ((wl ? !g_have_wayland : !g_have_xlib) || !g_have_swapchain)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, wl ? "Vulkan-Treiber ohne VK_KHR_wayland_surface bzw. VK_KHR_swapchain"
                                                          : "Vulkan-Treiber ohne VK_KHR_xlib_surface bzw. VK_KHR_swapchain");
    nhal_gfx_surface* sf = (nhal_gfx_surface*)nhal_vk_alloc(sizeof *sf);
    if (!sf) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für die Oberfläche");
    VkResult made = VK_ERROR_INITIALIZATION_FAILED;
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
    if (wl) {
        const nhal_gfx_wayland* w = (const nhal_gfx_wayland*)d->handle;
        VkWaylandSurfaceCreateInfoKHR ci = { VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR };
        ci.display = (struct wl_display*)w->display;
        ci.surface = (struct wl_surface*)w->surface;
        made = vkCreateWaylandSurfaceKHR(nhal_vk.instance, &ci, NULL, &sf->surface);
    }
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
    if (!wl) {
        const nhal_gfx_xlib* x = (const nhal_gfx_xlib*)d->handle;
        VkXlibSurfaceCreateInfoKHR ci = { VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR };
        ci.dpy = (Display*)x->display;
        ci.window = (Window)x->window;
        made = vkCreateXlibSurfaceKHR(nhal_vk.instance, &ci, NULL, &sf->surface);
    }
#endif
    if (!VK_OK(made)) {
        nhal_vk_free(sf, sizeof *sf);
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Vulkan-Oberfläche ließ sich nicht anlegen");
    }
    VkBool32 ok = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(nhal_vk.phys, nhal_vk.family, sf->surface, &ok);
    if (!ok) {
        vkDestroySurfaceKHR(nhal_vk.instance, sf->surface, NULL);
        nhal_vk_free(sf, sizeof *sf);
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Die Queue kann auf diese Oberfläche nicht präsentieren");
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(nhal_vk.phys, sf->surface, &n, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (n > 64) n = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(nhal_vk.phys, sf->surface, &n, fmts);
    sf->vk_format = n ? fmts[0].format : VK_FORMAT_B8G8R8A8_UNORM;
    for (uint32_t i = 0; i < n; ++i) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) sf->vk_format = VK_FORMAT_B8G8R8A8_UNORM;
    }
    sf->unorm = sf->vk_format;
    const VkFormat want_srgb = sf->unorm == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_B8G8R8A8_SRGB;
    sf->srgb = VK_FORMAT_UNDEFINED;
    for (uint32_t i = 0; i < n; ++i) {
        if (fmts[i].format == want_srgb) sf->srgb = want_srgb;
        if (g_have_colorspace && fmts[i].format == VK_FORMAT_R16G16B16A16_SFLOAT &&
            fmts[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
            sf->hdr = true;
    }
    sf->vk_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sf->format = sf->vk_format == VK_FORMAT_R8G8B8A8_UNORM ? NHAL_GFX_FORMAT_RGBA8_UNORM : NHAL_GFX_FORMAT_BGRA8_UNORM;
    sf->current = UINT32_MAX;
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
    release_swapchain(sf);
    texture_destroy(sf->depth);
    vkDestroySurfaceKHR(nhal_vk.instance, sf->surface, NULL);
    nhal_vk_free(sf, sizeof *sf);
}

static nhal_status surface_configure_ex(nhal_gfx_surface* sf, const nhal_gfx_surface_config* c) {
    if (!sf || !c) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Oberfläche oder config fehlt");
    const uint32_t w = c->width, h = c->height;
    const bool vsync = c->vsync;
    nhal_gfx_color_space cs;
    const nhal_status cv = nhal_gfx_check_surface_config(c, &cs);
    if (cv.code) return cv;
    if (!w || !h || w > nhal_vk.props.limits.maxImageDimension2D || h > nhal_vk.props.limits.maxImageDimension2D)
        return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Ungültige Größe");
    if (c->srgb && sf->srgb == VK_FORMAT_UNDEFINED)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Die Oberfläche bietet kein sRGB-Format an");
    const bool hdr = cs == NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR;
    if (hdr && !sf->hdr)
        return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Treiber bietet RGBA16_SFLOAT mit EXTENDED_SRGB_LINEAR nicht an");
    release_swapchain(sf);
    const nhal_gfx_format base = sf->unorm == VK_FORMAT_R8G8B8A8_UNORM ? NHAL_GFX_FORMAT_RGBA8_UNORM : NHAL_GFX_FORMAT_BGRA8_UNORM;
    if (hdr) {
        sf->vk_format = VK_FORMAT_R16G16B16A16_SFLOAT;
        sf->vk_space = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
        sf->format = NHAL_GFX_FORMAT_RGBA16_FLOAT;
    } else {
        sf->vk_format = c->srgb ? sf->srgb : sf->unorm;
        sf->vk_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        sf->format = c->srgb ? nhal_gfx_srgb_partner(base) : base;
    }
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(nhal_vk.phys, sf->surface, &caps);
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX) ext = (VkExtent2D){ w, h };
    uint32_t count = caps.minImageCount + 1u;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > MAX_IMAGES) count = MAX_IMAGES;
    uint32_t np = 0;
    VkPresentModeKHR modes[16];
    vkGetPhysicalDeviceSurfacePresentModesKHR(nhal_vk.phys, sf->surface, &np, NULL);
    if (np > 16) np = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(nhal_vk.phys, sf->surface, &np, modes);
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    for (uint32_t i = 0; i < np && !vsync; ++i) {
        if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = modes[i];
        if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR && mode == VK_PRESENT_MODE_FIFO_KHR) mode = modes[i];
    }
    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = sf->surface;
    ci.minImageCount = count;
    ci.imageFormat = sf->vk_format;
    ci.imageColorSpace = sf->vk_space;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT); /* wie Metal und Web: COPY_SRC */
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    if (!VK_OK(vkCreateSwapchainKHR(nhal_vk.device, &ci, NULL, &sf->swapchain)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "vkCreateSwapchainKHR fehlgeschlagen");
    VkImage images[MAX_IMAGES];
    uint32_t got = MAX_IMAGES;
    vkGetSwapchainImagesKHR(nhal_vk.device, sf->swapchain, &got, images);
    const VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0; i < got; ++i) {
        nhal_gfx_texture* t = &sf->images[i];
        memset(t, 0, sizeof *t);
        t->image = images[i];
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = images[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = sf->vk_format;
        vi.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCreateImageView(nhal_vk.device, &vi, NULL, &t->view);
        t->width = ext.width;
        t->height = ext.height;
        t->format = sf->format;
        t->usage = NHAL_GFX_TEXTURE_RENDER_TARGET |
                   ((ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ? NHAL_GFX_TEXTURE_COPY_SRC : 0u);
        t->samples = 1;
        t->swapchain = true;
        t->sview = t->view;
        t->sub.width0 = ext.width;
        t->sub.height0 = ext.height;
        t->sub.mip_count = t->sub.layer_count = t->sub.layers = 1;
        t->sub.dim = t->sub.view_dim = NHAL_GFX_DIM_2D;
        vkCreateSemaphore(nhal_vk.device, &sci, NULL, &sf->present[i]);
    }
    for (uint32_t i = 0; i <= got; ++i) vkCreateSemaphore(nhal_vk.device, &sci, NULL, &sf->acquire[i]);
    sf->count = got;
    sf->width = ext.width;
    sf->height = ext.height;
    texture_destroy(sf->depth);
    sf->depth = NULL;
    if (c->depth_format != NHAL_GFX_FORMAT_NONE) {
        const nhal_gfx_texture_desc td = { ext.width, ext.height, c->depth_format, NHAL_GFX_TEXTURE_RENDER_TARGET, 1, 1, 1,
                                           NHAL_GFX_DIM_2D };
        const nhal_status s = texture_create(&td, &sf->depth);
        if (s.code) return s;
    }
    return nhal_status_ok();
}

static nhal_status surface_configure(nhal_gfx_surface* sf, uint32_t w, uint32_t h, bool vsync) {
    const nhal_gfx_surface_config c = { sizeof c, w, h, vsync, false, NHAL_GFX_FORMAT_NONE, NHAL_GFX_COLOR_SPACE_SRGB };
    return surface_configure_ex(sf, &c);
}

static uint32_t surface_color_spaces(nhal_gfx_surface* sf) {
    if (!sf) return 0;
    return (1u << NHAL_GFX_COLOR_SPACE_SRGB) | (sf->hdr ? 1u << NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR : 0u);
}

static float surface_headroom(nhal_gfx_surface* sf) {
    (void)sf;
    return 0.0f; /* Vulkan kennt keinen Headroom des Bildschirms */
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
    if (!sf->swapchain) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Oberfläche ist nicht konfiguriert");
    if (sf->current != UINT32_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Vorherige Textur noch nicht präsentiert");
    VkSemaphore sem = sf->acquire[sf->next_acquire];
    uint32_t index = 0;
    const VkResult r = vkAcquireNextImageKHR(nhal_vk.device, sf->swapchain, 1000000000ull, sem, VK_NULL_HANDLE, &index);
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return nhal_status_error(NHAL_ERR_BUSY, "Gerade keine Textur frei");
    if (r == VK_ERROR_OUT_OF_DATE_KHR) return nhal_status_error(NHAL_ERR_BUSY, "Oberfläche veraltet – surface_configure erneut rufen");
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "vkAcquireNextImageKHR fehlgeschlagen");
    sf->next_acquire = (sf->next_acquire + 1u) % (sf->count + 1u);
    /* Bild nach GENERAL, sobald es wirklich frei ist; spätere Arbeit liegt in der Queue dahinter. */
    VkCommandBuffer cb = begin_cb();
    image_layout(cb, sf->images[index].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
    vkEndCommandBuffer(cb);
    const submit_extra x = { sem, VK_NULL_HANDLE };
    submit(cb, VK_NULL_HANDLE, &x);
    release_cb_after(cb);
    stamp_garbage();
    sf->current = index;
    *out = &sf->images[index];
    return nhal_status_ok();
}

static nhal_status surface_present(nhal_gfx_surface* sf) {
    if (!sf || sf->current == UINT32_MAX) return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Keine Textur zum Präsentieren");
    const uint32_t index = sf->current;
    flush_uploads();
    VkCommandBuffer cb = begin_cb();
    image_layout(cb, sf->images[index].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_ASPECT_COLOR_BIT);
    vkEndCommandBuffer(cb);
    const submit_extra x = { VK_NULL_HANDLE, sf->present[index] };
    submit(cb, VK_NULL_HANDLE, &x);
    release_cb_after(cb);
    stamp_garbage();
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &sf->present[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &sf->swapchain;
    pi.pImageIndices = &index;
    const VkResult r = vkQueuePresentKHR(nhal_vk.queue, &pi);
    sf->current = UINT32_MAX;
    if (r == VK_ERROR_OUT_OF_DATE_KHR) return nhal_status_error(NHAL_ERR_BUSY, "Oberfläche veraltet – surface_configure erneut rufen");
    return (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) ? nhal_status_ok()
                                                       : nhal_status_error(NHAL_ERR_UNAVAILABLE, "vkQueuePresentKHR fehlgeschlagen");
}

/* ── Gerät anlegen ─────────────────────────────────────────────────────── */

static VKAPI_ATTR VkBool32 VKAPI_CALL on_debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                               VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    (void)type;
    (void)user;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT && data && data->pMessage)
        nhal_vk_push_error(data->pMessage);
    return VK_FALSE;
}

static bool has_ext(const VkExtensionProperties* e, uint32_t n, const char* name) {
    for (uint32_t i = 0; i < n; ++i) {
        if (!strcmp(e[i].extensionName, name)) return true;
    }
    return false;
}

static nhal_status make_instance(void) {
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    VkExtensionProperties* ext = (VkExtensionProperties*)nhal_vk_alloc((size_t)(n ? n : 1u) * sizeof *ext);
    if (!ext) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher");
    vkEnumerateInstanceExtensionProperties(NULL, &n, ext);
    const char* names[6];
    uint32_t count = 0;
    const bool surface = has_ext(ext, n, VK_KHR_SURFACE_EXTENSION_NAME);
    g_have_xlib = surface && has_ext(ext, n, "VK_KHR_xlib_surface");
    g_have_wayland = surface && has_ext(ext, n, "VK_KHR_wayland_surface");
    if (g_have_xlib || g_have_wayland) names[count++] = VK_KHR_SURFACE_EXTENSION_NAME;
    if (g_have_xlib) names[count++] = "VK_KHR_xlib_surface";
    if (g_have_wayland) names[count++] = "VK_KHR_wayland_surface";
    g_have_colorspace = (g_have_xlib || g_have_wayland) && has_ext(ext, n, "VK_EXT_swapchain_colorspace");
    if (g_have_colorspace) names[count++] = "VK_EXT_swapchain_colorspace"; /* HDR-Farbräume */
    const char* env = getenv("NHAL_VULKAN_VALIDATION");
    bool validation = env && env[0] == '1';
    const char* layer = "VK_LAYER_KHRONOS_validation";
    if (validation) {
        uint32_t nl = 0;
        vkEnumerateInstanceLayerProperties(&nl, NULL);
        VkLayerProperties lp[64];
        if (nl > 64) nl = 64;
        vkEnumerateInstanceLayerProperties(&nl, lp);
        bool found = false;
        for (uint32_t i = 0; i < nl; ++i) found |= !strcmp(lp[i].layerName, layer);
        validation = found && has_ext(ext, n, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (validation) names[count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    }
    nhal_vk_free(ext, (size_t)(n ? n : 1u) * sizeof *ext);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "NHAL";
    app.pEngineName = "NHAL";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = count;
    ci.ppEnabledExtensionNames = names;
    if (validation) {
        ci.enabledLayerCount = 1;
        ci.ppEnabledLayerNames = &layer;
    }
    if (!VK_OK(vkCreateInstance(&ci, NULL, &nhal_vk.instance)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "vkCreateInstance fehlgeschlagen (kein Vulkan-Treiber?)");
    if (validation) {
        PFN_vkCreateDebugUtilsMessengerEXT make =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(nhal_vk.instance, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT; /* nicht die allgemeinen Meldungen des Loaders */
        mi.pfnUserCallback = on_debug;
        if (make) make(nhal_vk.instance, &mi, NULL, &V.messenger);
    }
    return nhal_status_ok();
}

/* Erstes Gerät mit Vulkan 1.3, Grafik+Compute-Queue und Push-Deskriptoren; echte GPUs vor Software. */
static nhal_status pick_device(void) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(nhal_vk.instance, &n, NULL);
    VkPhysicalDevice devs[16];
    if (n > 16) n = 16;
    vkEnumeratePhysicalDevices(nhal_vk.instance, &n, devs);
    int best_score = -1;
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devs[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_3) continue;
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(devs[i], NULL, &ne, NULL);
        VkExtensionProperties* ext = (VkExtensionProperties*)nhal_vk_alloc((size_t)(ne ? ne : 1u) * sizeof *ext);
        if (!ext) continue;
        vkEnumerateDeviceExtensionProperties(devs[i], NULL, &ne, ext);
        const bool push = has_ext(ext, ne, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
        nhal_vk_free(ext, (size_t)(ne ? ne : 1u) * sizeof *ext);
        if (!push) continue;
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, NULL);
        VkQueueFamilyProperties q[16];
        if (nq > 16) nq = 16;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, q);
        for (uint32_t f = 0; f < nq; ++f) {
            const VkQueueFlags want = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((q[f].queueFlags & want) != want) continue;
            const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU   ? 3
                            : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                            : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? 0
                                                                                     : 1;
            if (score > best_score) {
                best_score = score;
                nhal_vk.phys = devs[i];
                nhal_vk.family = f;
            }
            break;
        }
    }
    if (best_score < 0)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-1.3-Gerät mit Grafik-Queue und VK_KHR_push_descriptor");
    return nhal_status_ok();
}

static nhal_status make_device(void) {
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(nhal_vk.phys, NULL, &ne, NULL);
    VkExtensionProperties* ext = (VkExtensionProperties*)nhal_vk_alloc((size_t)(ne ? ne : 1u) * sizeof *ext);
    if (!ext) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher");
    vkEnumerateDeviceExtensionProperties(nhal_vk.phys, NULL, &ne, ext);
    const char* names[8];
    uint32_t count = 0;
    names[count++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    g_have_swapchain = has_ext(ext, ne, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (g_have_swapchain) names[count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    const bool mesh_ext = has_ext(ext, ne, VK_EXT_MESH_SHADER_EXTENSION_NAME);
    const bool ray_ext = has_ext(ext, ne, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
                         has_ext(ext, ne, VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
                         has_ext(ext, ne, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    nhal_vk_free(ext, (size_t)(ne ? ne : 1u) * sizeof *ext);

    /* Was das Gerät von Mesh-Shadern und Raytracing wirklich kann */
    VkPhysicalDeviceMeshShaderFeaturesEXT q_mesh = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR q_as = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
    VkPhysicalDeviceRayQueryFeaturesKHR q_rq = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
    VkPhysicalDeviceVulkan12Features q12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceFeatures2 q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    q.pNext = &q12;
    void** tail = &q12.pNext;
    if (mesh_ext) {
        *tail = &q_mesh;
        tail = &q_mesh.pNext;
    }
    if (ray_ext) {
        *tail = &q_as;
        q_as.pNext = &q_rq;
        tail = &q_rq.pNext;
    }
    vkGetPhysicalDeviceFeatures2(nhal_vk.phys, &q);
    nhal_vk.mesh_capable = mesh_ext && q_mesh.meshShader && q_mesh.taskShader;
    nhal_vk.ray_capable = ray_ext && q_as.accelerationStructure && q_rq.rayQuery && q12.bufferDeviceAddress;
    VkPhysicalDeviceFeatures avail;
    vkGetPhysicalDeviceFeatures(nhal_vk.phys, &avail);
    nhal_vk.address_capable = q12.bufferDeviceAddress && avail.shaderInt64;
    nhal_vk.atomics64_capable = q12.shaderBufferInt64Atomics && avail.shaderInt64;
    if (nhal_vk.mesh_capable) names[count++] = VK_EXT_MESH_SHADER_EXTENSION_NAME;
    if (nhal_vk.ray_capable) {
        names[count++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
        names[count++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
        names[count++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
    }

    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.maintenance4 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    f12.timelineSemaphore = VK_TRUE;
    f12.bufferDeviceAddress = nhal_vk.ray_capable || nhal_vk.address_capable;
    f12.shaderBufferInt64Atomics = nhal_vk.atomics64_capable;
    f12.pNext = &f13;
    VkPhysicalDeviceMeshShaderFeaturesEXT f_mesh = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
    f_mesh.meshShader = f_mesh.taskShader = VK_TRUE;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR f_as = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
    f_as.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceRayQueryFeaturesKHR f_rq = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
    f_rq.rayQuery = VK_TRUE;
    void** chain = &f13.pNext;
    if (nhal_vk.mesh_capable) {
        *chain = &f_mesh;
        chain = &f_mesh.pNext;
    }
    if (nhal_vk.ray_capable) {
        *chain = &f_as;
        f_as.pNext = &f_rq;
    }
    VkPhysicalDeviceFeatures2 f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    f.pNext = &f12;
    f.features.drawIndirectFirstInstance = avail.drawIndirectFirstInstance;
    f.features.occlusionQueryPrecise = avail.occlusionQueryPrecise;
    f.features.independentBlend = avail.independentBlend;
    f.features.fragmentStoresAndAtomics = avail.fragmentStoresAndAtomics;
    f.features.shaderInt64 = avail.shaderInt64; /* uint64 in Shadern: Pufferadressen, 64-Bit-Atomics */
    f.features.shaderStorageImageWriteWithoutFormat = avail.shaderStorageImageWriteWithoutFormat;
    f.features.samplerAnisotropy = avail.samplerAnisotropy;
    V.anisotropy = avail.samplerAnisotropy;
    V.first_instance = avail.drawIndirectFirstInstance;
    V.precise_occlusion = avail.occlusionQueryPrecise;
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, nhal_vk.family, 1, &prio };
    VkDeviceCreateInfo ci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    ci.pNext = &f;
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &qi;
    ci.enabledExtensionCount = count;
    ci.ppEnabledExtensionNames = names;
    if (!VK_OK(vkCreateDevice(nhal_vk.phys, &ci, NULL, &nhal_vk.device)))
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "vkCreateDevice fehlgeschlagen (Vulkan 1.3 nötig)");
    vkGetDeviceQueue(nhal_vk.device, nhal_vk.family, 0, &nhal_vk.queue);
    nhal_vk.push_descriptors = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(nhal_vk.device, "vkCmdPushDescriptorSetKHR");
    if (!nhal_vk.push_descriptors) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "vkCmdPushDescriptorSetKHR fehlt");
#define LOAD(field, name) nhal_vk.field = (__typeof__(nhal_vk.field))vkGetDeviceProcAddr(nhal_vk.device, name)
    if (nhal_vk.mesh_capable) {
        LOAD(draw_mesh, "vkCmdDrawMeshTasksEXT");
        nhal_vk.mesh_capable = nhal_vk.draw_mesh != NULL;
    }
    if (nhal_vk.ray_capable) {
        LOAD(as_sizes, "vkGetAccelerationStructureBuildSizesKHR");
        LOAD(as_create, "vkCreateAccelerationStructureKHR");
        LOAD(as_destroy, "vkDestroyAccelerationStructureKHR");
        LOAD(as_build, "vkCmdBuildAccelerationStructuresKHR");
        LOAD(as_address, "vkGetAccelerationStructureDeviceAddressKHR");
        nhal_vk.ray_capable = nhal_vk.as_sizes && nhal_vk.as_create && nhal_vk.as_destroy && nhal_vk.as_build && nhal_vk.as_address;
        VkPhysicalDeviceAccelerationStructurePropertiesKHR ap = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
        VkPhysicalDeviceProperties2 pp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ap };
        vkGetPhysicalDeviceProperties2(nhal_vk.phys, &pp);
        nhal_vk.scratch_align = ap.minAccelerationStructureScratchOffsetAlignment ? ap.minAccelerationStructureScratchOffsetAlignment : 256u;
    }
#undef LOAD
    return nhal_status_ok();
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
        nhal_vk_record(c, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Textur fehlt"));
        return;
    }
    const nhal_status s = nhal_gfx_mipgen_run(&g_mipgen, &k_mipgen_ops, c, t, &t->sub, t->format, t->usage, t->samples);
    if (s.code) nhal_vk_record(c, s);
}

static void feature_shutdown(void);

static nhal_status feature_init(const nhal_allocator* allocator) {
    memset(&nhal_vk, 0, sizeof nhal_vk);
    memset(&V, 0, sizeof V);
    nhal_vk.alloc = allocator;
    pthread_mutex_init(&V.error_lock, NULL);
    V.glslang_ready = glslang_initialize_process() != 0;
    nhal_status s = make_instance();
    if (!s.code) s = pick_device();
    if (!s.code) s = make_device();
    if (s.code) {
        feature_shutdown();
        return s;
    }
    vkGetPhysicalDeviceProperties(nhal_vk.phys, &nhal_vk.props);
    vkGetPhysicalDeviceMemoryProperties(nhal_vk.phys, &nhal_vk.mem);
    VkPhysicalDeviceMaintenance4Properties m4 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES };
    VkPhysicalDeviceDepthStencilResolveProperties dsr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES };
    m4.pNext = &dsr;
    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &m4 };
    vkGetPhysicalDeviceProperties2(nhal_vk.phys, &p2);
    {
        static const VkResolveModeFlagBits vk_mode[4] = { VK_RESOLVE_MODE_NONE, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
                                                          VK_RESOLVE_MODE_MIN_BIT, VK_RESOLVE_MODE_MAX_BIT };
        V.depth_resolve = 0;
        for (uint32_t m = 1; m < 4; ++m) {
            if (dsr.supportedDepthResolveModes & vk_mode[m]) V.depth_resolve |= NHAL_GFX_DEPTH_RESOLVE(m);
            if (dsr.supportedStencilResolveModes & vk_mode[m]) V.depth_resolve |= NHAL_GFX_STENCIL_RESOLVE(m);
        }
        if (dsr.independentResolve) V.depth_resolve |= NHAL_GFX_RESOLVE_INDEPENDENT;
    }
    V.max_buffer = m4.maxBufferSize ? m4.maxBufferSize : (1ull << 30);
    V.timestamps = nhal_vk.props.limits.timestampComputeAndGraphics && nhal_vk.props.limits.timestampPeriod > 0.0f;
    V.timestamp_period = nhal_vk.props.limits.timestampPeriod;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(nhal_vk.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    nhal_vk.ds_format = (fp.optimalTilingFeatures & need) == need ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, nhal_vk.family };
    VkSemaphoreTypeCreateInfo tci = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0 };
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &tci, 0 };
    const nhal_gfx_layout none = { 0 };
    if (!VK_OK(vkCreateCommandPool(nhal_vk.device, &pci, NULL, &nhal_vk.pool)) ||
        !VK_OK(vkCreateSemaphore(nhal_vk.device, &sci, NULL, &V.timeline)) || !VK_OK(make_dsl(&none, false, &nhal_vk.empty_dsl))) {
        feature_shutdown();
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Grundobjekte von Vulkan ließen sich nicht anlegen");
    }
    if (!V.glslang_ready) nhal_vk_push_error("glslang ließ sich nicht starten – GLSL-Shader gehen nicht");
    return nhal_status_ok();
}

static void feature_shutdown(void) {
    nhal_gfx_mipgen_free(&g_mipgen, &k_mipgen_ops);
    if (nhal_vk.device) {
        flush_uploads();
        vkDeviceWaitIdle(nhal_vk.device);
        for (uint32_t i = 0; i < V.nreads; ++i) {
            drop_buffer(V.reads[i].staging);
            nhal_vk_free(V.reads[i].staging, sizeof *V.reads[i].staging);
        }
        V.nreads = 0;
        for (uint32_t i = 0; i < V.ntrash; ++i) destroy_garbage(&V.trash[i]);
        V.ntrash = 0;
        if (nhal_vk.empty_dsl) vkDestroyDescriptorSetLayout(nhal_vk.device, nhal_vk.empty_dsl, NULL);
        if (V.timeline) vkDestroySemaphore(nhal_vk.device, V.timeline, NULL);
        if (nhal_vk.pool) vkDestroyCommandPool(nhal_vk.device, nhal_vk.pool, NULL);
        vkDestroyDevice(nhal_vk.device, NULL);
    }
    if (V.messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT kill =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(nhal_vk.instance, "vkDestroyDebugUtilsMessengerEXT");
        if (kill) kill(nhal_vk.instance, V.messenger, NULL);
    }
    if (nhal_vk.instance) vkDestroyInstance(nhal_vk.instance, NULL);
    nhal_vk_free(V.trash, (size_t)V.cap_trash * sizeof(garbage));
    nhal_vk_free(V.reads, (size_t)V.cap_reads * sizeof(read_request));
    nhal_vk_free(V.pending, (size_t)V.cap_pending * sizeof(user_serial));
    if (V.glslang_ready) glslang_finalize_process();
    pthread_mutex_destroy(&V.error_lock);
    memset(&V, 0, sizeof V);
    const nhal_allocator* a = nhal_vk.alloc;
    memset(&nhal_vk, 0, sizeof nhal_vk);
    nhal_vk.alloc = a;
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
