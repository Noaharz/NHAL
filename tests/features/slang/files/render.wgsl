struct C_std140_0
{
    @align(16) color_0 : vec4<f32>,
};

@binding(0) @group(3) var<uniform> c_0 : C_std140_0;
struct Tint_std140_0
{
    @align(16) color_1 : vec4<f32>,
};

@binding(0) @group(0) var<uniform> tint_0 : Tint_std140_0;
const kPos_0 : array<vec2<f32>, i32(4)> = array<vec2<f32>, i32(4)>( vec2<f32>(-1.0f, -1.0f), vec2<f32>(1.0f, -1.0f), vec2<f32>(1.0f, 1.0f), vec2<f32>(-1.0f, 1.0f) );
struct VOut_0
{
    @builtin(position) pos_0 : vec4<f32>,
};

@vertex
fn tri(@builtin(vertex_index) i_0 : u32) -> VOut_0
{
    var o_0 : VOut_0;
    o_0.pos_0 = vec4<f32>(f32((((i_0 << (u32(1)))) & (u32(2)))) * 2.0f - 1.0f, 1.0f - f32((i_0 & (u32(2)))) * 2.0f, 0.5f, 1.0f);
    return o_0;
}

struct FOut_0
{
    @location(0) c0_0 : vec4<f32>,
    @location(1) c1_0 : vec4<f32>,
};

@fragment
fn mrt(@builtin(position) pos_1 : vec4<f32>) -> FOut_0
{
    var o_1 : FOut_0;
    o_1.c0_0 = c_0.color_0;
    o_1.c1_0 = tint_0.color_1;
    return o_1;
}

@vertex
fn rect(@builtin(vertex_index) i_1 : u32) -> VOut_0
{
    var o_2 : VOut_0;
    o_2.pos_0 = vec4<f32>(kPos_0[i_1], 0.5f, 1.0f);
    return o_2;
}

struct pixelOutput_0
{
    @location(0) output_0 : vec4<f32>,
};

@fragment
fn solid(@builtin(position) pos_2 : vec4<f32>) -> pixelOutput_0
{
    var _S1 : pixelOutput_0 = pixelOutput_0( c_0.color_0 );
    return _S1;
}

