// Compute: Slot 0 lesen, Gruppe 1 Slot 1 schreiben, Push-Konstanten.
#include "nhal.slangh"
struct M { float mul; float p0; float p1; float p2; };
NHAL_RESOURCE(StructuredBuffer<float>, addv, t, 0, 0);
NHAL_RESOURCE(RWStructuredBuffer<float>, data, u, 1, 1);
NHAL_CONSTANTS(M, m);

[shader("compute")]
[numthreads(64, 1, 1)]
void scale(uint3 id : SV_DispatchThreadID) {
    data[id.x] = data[id.x] * m.mul + addv[id.x];
}
