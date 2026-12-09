// Raytracing: Ray Queries im Compute-Shader; Treffer als (Instanz-Index + 1) | (ID + 1) << 8.
#include "nhal.slangh"
NHAL_RESOURCE(RaytracingAccelerationStructure, as, t, 0, 0);
NHAL_RESOURCE(RWStructuredBuffer<uint>, outv, u, 1, 0);

[shader("compute")]
[numthreads(8, 8, 1)]
void trace(uint3 id : SV_DispatchThreadID) {
    if (id.x >= 32 || id.y >= 32) return;
    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;
    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);
    q.Proceed();
    uint res = 0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);
    outv[id.y * 32 + id.x] = res;
}
