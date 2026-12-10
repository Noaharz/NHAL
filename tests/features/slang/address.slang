// nhal: targets msl spirv
// gfx.buffer_address: Eine Tabelle enthält Zeiger auf Vertex- und
// Index-Puffer (wie vertexAddr/indexAddr beim Raytracing); der Shader liest
// nur über diese Zeiger und schreibt über einen Zeiger aus den Konstanten.
#include "nhal.slangh"

struct Mesh {
    float* vertices;
    uint* indices;
};

struct Params {
    float* extra; // zweiter Weg: Zeiger in den Push-Konstanten
    uint count;
};

NHAL_RESOURCE(StructuredBuffer<Mesh>, meshes, t, 0, 0);
NHAL_RESOURCE(RWStructuredBuffer<float>, outv, u, 1, 0);
NHAL_CONSTANTS(Params, c);

[shader("compute")]
[numthreads(64, 1, 1)]
void gather(uint3 id : SV_DispatchThreadID) {
    if (id.x >= c.count) return;
    const Mesh m = meshes[id.x & 1u];
    const float v = m.vertices[m.indices[id.x]];
    outv[id.x] = v;
    c.extra[id.x] = v * 2.0;
}
