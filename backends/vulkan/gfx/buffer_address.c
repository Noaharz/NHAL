/*
 * gfx.buffer_address – Vulkan (bufferDeviceAddress, shaderInt64).
 * gfx.device legt jeden Puffer mit Geräteadresse an, wenn das Gerät es kann.
 * Zwischen Passes setzt gfx.device volle Barrieren; pass_use hat daher nichts
 * zu tun.
 */
#include "nhal/features/gfx/buffer_address.h"
#include "vulkan/gfx/vk.h"

static uint64_t buffer_address(nhal_gfx_buffer* b) {
    if (!b || !b->buf) return 0;
    return (uint64_t)nhal_vk_address(b->buf);
}

static void pass_use(nhal_gfx_pass* p, nhal_gfx_buffer* b, bool write) {
    (void)write;
    if (p && p->owner && !b) nhal_vk_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer ist NULL"));
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    if (!nhal_vk.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-Gerät");
    if (!nhal_vk.address_capable)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das Vulkan-Gerät kann keine Pufferadressen (bufferDeviceAddress, shaderInt64)");
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_gfx_buffer_address_v1 table = {
    sizeof(nhal_gfx_buffer_address_v1),
    buffer_address,
    pass_use,
};

const nhal_feature_impl nhal_impl_gfx_buffer_address = { 1u, feature_init, feature_shutdown, &table };
