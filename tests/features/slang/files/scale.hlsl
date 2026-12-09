#ifdef NHAL_ENTRY_scale
#pragma pack_matrix(column_major)
#ifdef SLANG_HLSL_ENABLE_NVAPI
#include "nvHLSLExtns.h"
#endif

#ifndef __DXC_VERSION_MAJOR
// warning X3557: loop doesn't seem to do anything, forcing loop to unroll
#pragma warning(disable : 3557)
#endif

RWStructuredBuffer<float > data_0 : register(u1, space1);

struct M_0
{
    float mul_0;
    float p0_0;
    float p1_0;
    float p2_0;
};

cbuffer m_0 : register(b0, space3)
{
    M_0 m_0;
}
StructuredBuffer<float > addv_0 : register(t0);

[numthreads(64, 1, 1)]
void scale(uint3 id_0 : SV_DispatchThreadID)
{
    data_0[id_0.x] = data_0[id_0.x] * m_0.mul_0 + addv_0.Load(id_0.x);
    return;
}


#endif
