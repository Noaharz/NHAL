// G-Buffer mit fünf Farbzielen, drei davon in 16-Bit-Formaten.
#include "nhal.slangh"

struct VOut {
    float4 pos : SV_Position;
};

[shader("vertex")]
VOut tri(uint i : SV_VertexID) {
    VOut o;
    const float2 p = float2((i << 1) & 2, i & 2);
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

struct GBuffer {
    float4 albedo : SV_Target0;   // RGBA8_UNORM
    float rough : SV_Target1;     // R16_FLOAT
    float2 motion : SV_Target2;   // RG16_FLOAT
    float4 normal : SV_Target3;   // RGBA16_UNORM
    float4 emissive : SV_Target4; // RGBA16_FLOAT
};

[shader("fragment")]
GBuffer gbuf(VOut v) {
    GBuffer g;
    g.albedo = float4(1.0, 0.5, 0.0, 1.0);
    g.rough = 0.25;
    g.motion = float2(0.5, -2.0);
    g.normal = float4(0.25, 0.5, 0.75, 1.0);
    g.emissive = float4(1.5, 2.0, -1.0, 0.125);
    return g;
}
