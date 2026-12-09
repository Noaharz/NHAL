#ifdef NHAL_ENTRY_tri
#pragma pack_matrix(column_major)
#ifdef SLANG_HLSL_ENABLE_NVAPI
#include "nvHLSLExtns.h"
#endif

#ifndef __DXC_VERSION_MAJOR
// warning X3557: loop doesn't seem to do anything, forcing loop to unroll
#pragma warning(disable : 3557)
#endif

struct VOut_0
{
    float4 pos_0 : SV_Position;
};

VOut_0 tri(uint i_0 : SV_VertexID)
{
    VOut_0 o_0;
    o_0.pos_0 = float4(float((i_0 << 1L) & 2U) * 2.0f - 1.0f, 1.0f - float(i_0 & 2U) * 2.0f, 0.5f, 1.0f);
    return o_0;
}


#endif
#ifdef NHAL_ENTRY_mrt
#pragma pack_matrix(column_major)
#ifdef SLANG_HLSL_ENABLE_NVAPI
#include "nvHLSLExtns.h"
#endif

#ifndef __DXC_VERSION_MAJOR
// warning X3557: loop doesn't seem to do anything, forcing loop to unroll
#pragma warning(disable : 3557)
#endif

struct C_0
{
    float4 color_0;
};

cbuffer c_0 : register(b0, space3)
{
    C_0 c_0;
}
struct Tint_0
{
    float4 color_1;
};

cbuffer tint_0 : register(b0)
{
    Tint_0 tint_0;
}
struct FOut_0
{
    float4 c0_0 : SV_Target0;
    float4 c1_0 : SV_Target1;
};

struct VOut_0
{
    float4 pos_0 : SV_Position;
};

FOut_0 mrt(VOut_0 v_0)
{
    FOut_0 o_0;
    o_0.c0_0 = c_0.color_0;
    o_0.c1_0 = tint_0.color_1;
    return o_0;
}


#endif
#ifdef NHAL_ENTRY_rect
#pragma pack_matrix(column_major)
#ifdef SLANG_HLSL_ENABLE_NVAPI
#include "nvHLSLExtns.h"
#endif

#ifndef __DXC_VERSION_MAJOR
// warning X3557: loop doesn't seem to do anything, forcing loop to unroll
#pragma warning(disable : 3557)
#endif

static const float2  kPos_0[4L] = { float2(-1.0f, -1.0f), float2(1.0f, -1.0f), float2(1.0f, 1.0f), float2(-1.0f, 1.0f) };
struct VOut_0
{
    float4 pos_0 : SV_Position;
};

VOut_0 rect(uint i_0 : SV_VertexID)
{
    VOut_0 o_0;
    o_0.pos_0 = float4(kPos_0[i_0], 0.5f, 1.0f);
    return o_0;
}


#endif
#ifdef NHAL_ENTRY_solid
#pragma pack_matrix(column_major)
#ifdef SLANG_HLSL_ENABLE_NVAPI
#include "nvHLSLExtns.h"
#endif

#ifndef __DXC_VERSION_MAJOR
// warning X3557: loop doesn't seem to do anything, forcing loop to unroll
#pragma warning(disable : 3557)
#endif

struct C_0
{
    float4 color_0;
};

cbuffer c_0 : register(b0, space3)
{
    C_0 c_0;
}
struct VOut_0
{
    float4 pos_0 : SV_Position;
};

float4 solid(VOut_0 v_0) : SV_TARGET
{
    return c_0.color_0;
}


#endif
