// gfx.atomics64: Tiefe (obere 32 Bit) und ID (untere 32 Bit) in einem Wert,
// atomar Maximum und Minimum. Für WGSL entfällt das Ziel von selbst.
#include "nhal.slangh"

NHAL_RESOURCE(RWStructuredBuffer<uint64_t>, cells, u, 0, 0);

[shader("compute")]
[numthreads(64, 1, 1)]
void minmax(uint3 id : SV_DispatchThreadID) {
    const uint key = (id.x * 7919u) % 1000u;
    const uint64_t v = (uint64_t(key) << 32) | uint64_t(id.x);
    nhal_atomic_max_u64(cells, 0u, v);
    nhal_atomic_min_u64(cells, 1u, v);
}
