#include "nhal.slangh"

// Deferred Lighting: 12 Texturen mit eigenen Samplern, ein Uniform-Puffer und
// die Ausgabe auf Slot 20 (über 15). Sampler 0..11, Uniform 12,
// Texturen 14..19 und 21..26.
NHAL_RESOURCE(SamplerState, s0, s, 0, 0);
NHAL_RESOURCE(SamplerState, s1, s, 1, 0);
NHAL_RESOURCE(SamplerState, s2, s, 2, 0);
NHAL_RESOURCE(SamplerState, s3, s, 3, 0);
NHAL_RESOURCE(SamplerState, s4, s, 4, 0);
NHAL_RESOURCE(SamplerState, s5, s, 5, 0);
NHAL_RESOURCE(SamplerState, s6, s, 6, 0);
NHAL_RESOURCE(SamplerState, s7, s, 7, 0);
NHAL_RESOURCE(SamplerState, s8, s, 8, 0);
NHAL_RESOURCE(SamplerState, s9, s, 9, 0);
NHAL_RESOURCE(SamplerState, s10, s, 10, 0);
NHAL_RESOURCE(SamplerState, s11, s, 11, 0);
NHAL_RESOURCE(Texture2D, t0, t, 14, 0);
NHAL_RESOURCE(Texture2D, t1, t, 15, 0);
NHAL_RESOURCE(Texture2D, t2, t, 16, 0);
NHAL_RESOURCE(Texture2D, t3, t, 17, 0);
NHAL_RESOURCE(Texture2D, t4, t, 18, 0);
NHAL_RESOURCE(Texture2D, t5, t, 19, 0);
NHAL_RESOURCE(Texture2D, t6, t, 21, 0);
NHAL_RESOURCE(Texture2D, t7, t, 22, 0);
NHAL_RESOURCE(Texture2D, t8, t, 23, 0);
NHAL_RESOURCE(Texture2D, t9, t, 24, 0);
NHAL_RESOURCE(Texture2D, t10, t, 25, 0);
NHAL_RESOURCE(Texture2D, t11, t, 26, 0);

struct Light {
    float4 scale;
};
NHAL_RESOURCE(ConstantBuffer<Light>, light, b, 12, 0);
NHAL_RESOURCE(RWStructuredBuffer<float>, outv, u, 20, 0);

[shader("compute")]
[numthreads(1, 1, 1)]
void lighting(uint3 id : SV_DispatchThreadID) {
    const float2 uv = float2(0.5, 0.5);
    float sum = t0.SampleLevel(s0, uv, 0).r + t1.SampleLevel(s1, uv, 0).r + t2.SampleLevel(s2, uv, 0).r +
                t3.SampleLevel(s3, uv, 0).r + t4.SampleLevel(s4, uv, 0).r + t5.SampleLevel(s5, uv, 0).r +
                t6.SampleLevel(s6, uv, 0).r + t7.SampleLevel(s7, uv, 0).r + t8.SampleLevel(s8, uv, 0).r +
                t9.SampleLevel(s9, uv, 0).r + t10.SampleLevel(s10, uv, 0).r + t11.SampleLevel(s11, uv, 0).r;
    outv[0] = sum * light.scale.x;
    outv[1] = t11.SampleLevel(s11, uv, 0).r;
}
