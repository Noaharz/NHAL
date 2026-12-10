/*
 * gfx.buffer_address – macOS (MTLBuffer.gpuAddress, macOS 13).
 * Teilt Gerät und Strukturen mit gfx.device (macos/gfx/metal.h).
 */
#include "nhal/features/gfx/buffer_address.h"
#include "macos/gfx/metal.h"

#import <Foundation/Foundation.h>

static uint64_t buffer_address(nhal_gfx_buffer* b) {
    if (!b || !b->mtl) return 0;
    if (@available(macOS 13.0, *)) return b->mtl.gpuAddress;
    return 0;
}

static void pass_use(nhal_gfx_pass* p, nhal_gfx_buffer* b, bool write) {
    if (!p || !p->owner) return;
    if (!b || !b->mtl) {
        nhal_mtl_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Puffer ist NULL"));
        return;
    }
    const MTLResourceUsage u = MTLResourceUsageRead | (write ? MTLResourceUsageWrite : 0);
    if (p->compute) [p->compute useResource:b->mtl usage:u];
    else if (p->render) [p->render useResource:b->mtl usage:u stages:MTLRenderStageVertex | MTLRenderStageFragment];
    else nhal_mtl_record(p->owner, nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, "Pass ist schon beendet"));
}

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator; /* Speicher kommt über gfx.device */
    if (!nhal_mtl.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Metal-Gerät");
    if (@available(macOS 13.0, *)) return nhal_status_ok();
    return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Pufferadressen brauchen macOS 13");
}

static void feature_shutdown(void) {}

static const nhal_gfx_buffer_address_v1 table = {
    sizeof(nhal_gfx_buffer_address_v1),
    buffer_address,
    pass_use,
};

const nhal_feature_impl nhal_impl_gfx_buffer_address = { 1u, feature_init, feature_shutdown, &table };
