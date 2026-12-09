#ifdef NHAL_ENTRY_tri
#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
struct tri_Result_0
{
    float4 pos_0 [[position]];
};

struct VOut_0
{
    float4 pos_1;
};

[[vertex]] tri_Result_0 tri(uint i_0 [[vertex_id]])
{
    thread VOut_0 o_0;
    (&o_0)->pos_1 = float4(float((i_0 << 1U) & 2U) * 2.0f - 1.0f, 1.0f - float(i_0 & 2U) * 2.0f, 0.5f, 1.0f);
    thread tri_Result_0 _S1;
    (&_S1)->pos_0 = o_0.pos_1;
    return _S1;
}


#endif
#ifdef NHAL_ENTRY_mrt
#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
struct FOut_0
{
    float4 c0_0 [[color(0)]];
    float4 c1_0 [[color(1)]];
};

struct C_0
{
    float4 color_0;
};

struct Tint_0
{
    float4 color_1;
};

struct KernelContext_0
{
    C_0 constant* c_0;
    Tint_0 constant* tint_0;
};

[[fragment]] FOut_0 mrt(float4 pos_0 [[position]], C_0 constant* c_1 [[buffer(30)]], Tint_0 constant* tint_1 [[buffer(0)]])
{
    thread KernelContext_0 kernelContext_0;
    (&kernelContext_0)->c_0 = c_1;
    (&kernelContext_0)->tint_0 = tint_1;
    thread FOut_0 o_0;
    (&o_0)->c0_0 = c_1->color_0;
    (&o_0)->c1_0 = tint_1->color_1;
    return o_0;
}


#endif
#ifdef NHAL_ENTRY_rect
#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
constant array<float2, int(4)> kPos_0 = { { float2(-1.0f, -1.0f), float2(1.0f, -1.0f), float2(1.0f, 1.0f), float2(-1.0f, 1.0f) } };
struct rect_Result_0
{
    float4 pos_0 [[position]];
};

struct VOut_0
{
    float4 pos_1;
};

[[vertex]] rect_Result_0 rect(uint i_0 [[vertex_id]])
{
    thread VOut_0 o_0;
    (&o_0)->pos_1 = float4(kPos_0[i_0], 0.5f, 1.0f);
    thread rect_Result_0 _S1;
    (&_S1)->pos_0 = o_0.pos_1;
    return _S1;
}


#endif
#ifdef NHAL_ENTRY_solid
#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
struct pixelOutput_0
{
    float4 output_0 [[color(0)]];
};

struct C_0
{
    float4 color_0;
};

[[fragment]] pixelOutput_0 solid(float4 pos_0 [[position]], C_0 constant* c_0 [[buffer(30)]])
{
    pixelOutput_0 _S1 = { c_0->color_0 };
    return _S1;
}


#endif
