// Mesh: Object → Mesh → Fragment; Rechteck in der linken Hälfte, Farbe als Nutzlast.
#include "nhal.slangh"
struct Payload { float4 color; };
struct U { float4 color; };
NHAL_RESOURCE(ConstantBuffer<U>, u, b, 0, 0);

groupshared Payload payload;
[shader("amplification")]
[numthreads(1, 1, 1)]
void obj(uint t : SV_GroupIndex) {
    if (t == 0) payload.color = u.color;
    DispatchMesh(1, 1, 1, payload);
}

struct VOut { float4 pos : SV_Position; };
struct POut { float4 color : COLOR0; };
static const float2 kPos[4] = { float2(-1, -1), float2(0, -1), float2(0, 1), float2(-1, 1) };
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(6, 1, 1)]
void msh(uint t : SV_GroupIndex, in payload Payload p, out vertices VOut v[4], out indices uint3 tri[2],
         out primitives POut prim[2]) {
    SetMeshOutputCounts(4, 2);
    if (t < 4) { VOut o; o.pos = float4(kPos[t], 0.0, 1.0); v[t] = o; }
    if (t < 2) { tri[t] = t == 0 ? uint3(0, 1, 2) : uint3(0, 2, 3); POut q; q.color = p.color; prim[t] = q; }
}

[shader("fragment")]
float4 frag(float4 pos : SV_Position, float4 color : COLOR0) : SV_Target { return color; }
