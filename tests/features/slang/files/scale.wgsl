@binding(1) @group(1) var<storage, read_write> data_0 : array<f32>;

struct M_std140_0
{
    @align(16) mul_0 : f32,
    @align(4) p0_0 : f32,
    @align(8) p1_0 : f32,
    @align(4) p2_0 : f32,
};

@binding(0) @group(3) var<uniform> m_0 : M_std140_0;
@binding(0) @group(0) var<storage, read> addv_0 : array<f32>;

@compute
@workgroup_size(64, 1, 1)
fn scale(@builtin(global_invocation_id) id_0 : vec3<u32>)
{
    var _S1 : u32 = id_0.x;
    data_0[_S1] = data_0[_S1] * m_0.mul_0 + addv_0[_S1];
    return;
}

