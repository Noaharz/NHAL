/*
 * gfx.atomics64 – Windows (D3D12, Shader-Modell 6.6). 64-Bit-Atomics auf
 * Raw- und Structured-Puffern gehören ab 6.6 zum Pflichtumfang. Solange das
 * Feature läuft, übersetzt gfx.device Compute-Shader mit DXC (cs_6_6).
 */
#include "nhal/features/gfx/atomics64.h"
#include "windows/gfx/d3d12.h"

static nhal_status feature_init(const nhal_allocator* allocator) {
    (void)allocator;
    return nhal_d3d_enable_sm66_compute();
}

static void feature_shutdown(void) { nhal_d3d_disable_sm66_compute(); }

static const nhal_gfx_atomics64_v1 table = { sizeof(nhal_gfx_atomics64_v1) };

const nhal_feature_impl nhal_impl_gfx_atomics64 = { 1u, feature_init, feature_shutdown, &table };
