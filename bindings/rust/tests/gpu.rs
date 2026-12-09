//! gfx.device (Compute-Weg) über die Rust-Bindings: Puffer, Shader in allen
//! Sprachen der Backends, Compute-Pipeline, Dispatch, Kopie, Zurücklesen.

use nhal::{buffer_usage, BindingKind, Context, GfxDevice, Request, ShaderSource};
use std::time::Duration;

const MSL: &str = "#include <metal_stdlib>\nusing namespace metal;\n\
kernel void double_it(device float* data [[buffer(0)]], uint id [[thread_position_in_grid]]) {\n\
    data[id] = data[id] * 2.0;\n}\n";
const WGSL: &str = "@group(0) @binding(0) var<storage, read_write> data: array<f32>;\n\
@compute @workgroup_size(64) fn double_it(@builtin(global_invocation_id) id: vec3<u32>) {\n\
    if (id.x < arrayLength(&data)) { data[id.x] = data[id.x] * 2.0; }\n}\n";
const HLSL: &str = "RWStructuredBuffer<float> data : register(u0);\n\
[numthreads(NHAL_WORKGROUP_SIZE)] void double_it(uint3 id : SV_DispatchThreadID) {\n\
    uint n, stride; data.GetDimensions(n, stride);\n    if (id.x < n) data[id.x] = data[id.x] * 2.0;\n}\n";
const GLSL: &str = "layout(set = 0, binding = 0) buffer Data { float data[]; };\n\
void double_it() { uint i = gl_GlobalInvocationID.x; if (i < data.length()) data[i] = data[i] * 2.0; }\n";

fn main() {
    let ctx = Context::new(&[Request::optional::<GfxDevice>()]).expect("nhal_init");
    let Some(gpu) = ctx.gpu() else {
        println!("gpu: gfx.device nicht aktiv");
        return;
    };
    if let Err(e) = gpu.wait_ready(Duration::from_secs(10)) {
        println!("gpu: kein Gerät – {}", e.reason);
        return;
    }
    let info = gpu.info();
    assert!(!info.backend.is_empty());

    let input: Vec<f32> = (0..256).map(|i| i as f32).collect();
    let data = gpu.buffer_f32(&input, buffer_usage::STORAGE | buffer_usage::COPY_SRC | buffer_usage::COPY_DST).unwrap();
    let readback = gpu.buffer(data.size(), buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    assert!(gpu.buffer(6, buffer_usage::STORAGE, None).is_err()); /* kein Vielfaches von 4 */
    assert!(gpu.shader(&ShaderSource::default()).is_err()); /* keine passende Sprache */

    let src = ShaderSource {
        msl: Some(MSL.into()),
        wgsl: Some(WGSL.into()),
        hlsl: Some(HLSL.into()),
        glsl: Some(GLSL.into()),
        spirv: None,
    };
    let shader = gpu.shader(&src).unwrap();
    let pipe = gpu.compute_pipeline(&shader, "double_it", &[(0, BindingKind::StorageBuffer)], 0, [64, 1, 1]).unwrap();

    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.compute_pass().unwrap();
        p.set_pipeline(&pipe);
        p.set_buffer(0, &data, 0, 0);
        p.dispatch(256 / 64, 1, 1);
    }
    c.copy_buffer(&data, 0, &readback, 0, data.size());
    let serial = c.submit().unwrap();
    assert!(serial > 0);
    let out = readback.read_f32().unwrap();
    assert!(out.iter().enumerate().all(|(i, &v)| v == 2.0 * i as f32), "{:?}", &out[..8]);
    assert!(gpu.completed() >= serial);

    /* buffer_write wirkt vor der nächsten Liste: zweimal verdoppeln ab 1. */
    data.write(0, &1.0f32.to_le_bytes()).unwrap();
    for _ in 0..2 {
        let mut c = gpu.commands().unwrap();
        {
            let mut p = c.compute_pass().unwrap();
            p.set_pipeline(&pipe);
            p.set_buffer(0, &data, 0, 0);
            p.dispatch(4, 1, 1);
        }
        c.submit().unwrap();
    }
    let first = data.read(0, 4).unwrap();
    assert_eq!(f32::from_le_bytes([first[0], first[1], first[2], first[3]]), 4.0);
    assert!(gpu.take_error().is_none());
    println!("gpu: {} ({}) – Puffer, Shader, Compute-Pipeline, Dispatch, Kopie, Zurücklesen, buffer_write", info.backend, info.device_name);
}
