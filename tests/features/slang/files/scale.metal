#ifdef NHAL_ENTRY_scale
#include <metal_stdlib>
#include <metal_math>
#include <metal_texture>
using namespace metal;
struct M_0
{
    float mul_0;
    float p0_0;
    float p1_0;
    float p2_0;
};

struct KernelContext_0
{
    float device* data_0;
    M_0 constant* m_0;
    const float device* addv_0;
};

[[kernel]] void scale(uint3 id_0 [[thread_position_in_grid]], float device* data_1 [[buffer(1)]], M_0 constant* m_1 [[buffer(30)]], const float device* addv_1 [[buffer(0)]])
{
    thread KernelContext_0 kernelContext_0;
    (&kernelContext_0)->data_0 = data_1;
    (&kernelContext_0)->m_0 = m_1;
    (&kernelContext_0)->addv_0 = addv_1;
    uint _S1 = id_0.x;
    *(data_1+_S1) = *(data_1+_S1) * m_1->mul_0 + addv_1[_S1];
    return;
}


#endif
