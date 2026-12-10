/*
 * gfx.atomics64 – Vulkan (shaderBufferInt64Atomics, shaderInt64).
 * Keine eigenen Aufrufe; gfx.device schaltet die Gerätefunktionen ein.
 */
#include "nhal/features/gfx/atomics64.h"
#include "vulkan/gfx/vk.h"

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    if (!nhal_vk.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Vulkan-Gerät");
    if (!nhal_vk.atomics64_capable)
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Das Vulkan-Gerät kann keine 64-Bit-Atomics (shaderBufferInt64Atomics)");
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_gfx_atomics64_v1 table = { sizeof(nhal_gfx_atomics64_v1) };

const nhal_feature_impl nhal_impl_gfx_atomics64 = { 1u, feature_init, feature_shutdown, &table };
