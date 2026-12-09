// Render: zwei Farbziele (Konstanten und Gruppe 0), Rechteck in einer Farbe.
#include "nhal.slangh"
struct C { float4 color; };
struct Tint { float4 color; };
NHAL_CONSTANTS(C, c);
NHAL_RESOURCE(ConstantBuffer<Tint>, tint, b, 0, 0);

struct VOut { float4 pos : SV_Position; };
[shader("vertex")]
VOut tri(uint i : SV_VertexID) {
    float x = float((i << 1) & 2); float y = float(i & 2);
    VOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0); return o;
}
struct FOut { float4 c0 : SV_Target0; float4 c1 : SV_Target1; };
[shader("fragment")]
FOut mrt(VOut v) { FOut o; o.c0 = c.color; o.c1 = tint.color; return o; }
static const float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };
[shader("vertex")]
VOut rect(uint i : SV_VertexID) { VOut o; o.pos = float4(kPos[i], 0.5, 1.0); return o; }
[shader("fragment")]
float4 solid(VOut v) : SV_Target { return c.color; }
