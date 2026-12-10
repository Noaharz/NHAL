/*
 * gfx.atomics64 – macOS: atomic_min/max_explicit auf atomic_ulong, ab
 * GPU-Familie Apple8. Keine eigenen Aufrufe, nur die Prüfung der GPU.
 */
#include "nhal/features/gfx/atomics64.h"
#include "macos/gfx/metal.h"

#import <Foundation/Foundation.h>

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    if (!nhal_mtl.device) return nhal_status_error(NHAL_ERR_UNAVAILABLE, "Kein Metal-Gerät");
    if (![nhal_mtl.device supportsFamily:MTLGPUFamilyApple8])
        return nhal_status_error(NHAL_ERR_UNAVAILABLE, "64-Bit-Min/Max braucht GPU-Familie Apple8 (M2, A15)");
    return nhal_status_ok();
}

static void feature_shutdown(void) {}

static const nhal_gfx_atomics64_v1 table = { sizeof(nhal_gfx_atomics64_v1) };

const nhal_feature_impl nhal_impl_gfx_atomics64 = { 1u, feature_init, feature_shutdown, &table };
