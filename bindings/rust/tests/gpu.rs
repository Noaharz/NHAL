//! gfx.device (Compute-Weg) über die Rust-Bindings: Puffer, Shader in allen
//! Sprachen der Backends, Compute-Pipeline, Dispatch, Kopie, Zurücklesen.

use nhal::{buffer_usage, BindingKind, Context, GfxDevice, Request, ShaderSource, TensorGpu};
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
    let ctx = Context::new(&[Request::optional::<GfxDevice>(), Request::optional::<TensorGpu>()]).expect("nhal_init");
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
    tensors(&ctx, &gpu);
    println!("gpu: {} ({}) – Puffer, Shader, Compute-Pipeline, Dispatch, Kopie, Zurücklesen, buffer_write", info.backend, info.device_name);
}

fn close(a: &[f32], b: &[f32]) -> bool {
    a.len() == b.len() && a.iter().zip(b).all(|(x, y)| (x - y).abs() <= 1e-4 * y.abs().max(1.0))
}

/// compute.tensor_gpu: matmul (auch transponiert), elementweise mit Broadcast, softmax, layer_norm, Fehler.
fn tensors(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    let Some(tg) = gpu.tensors(ctx) else {
        println!("gpu: compute.tensor_gpu nicht aktiv");
        return;
    };
    let tg = tg.unwrap();
    let a = tg.tensor(&[2, 3], Some(&[1., 2., 3., 4., 5., 6.])).unwrap();
    let b = tg.tensor(&[3, 2], Some(&[7., 8., 9., 10., 11., 12.])).unwrap();
    let bt = tg.tensor(&[2, 3], Some(&[7., 9., 11., 8., 10., 12.])).unwrap();
    let row = tg.tensor(&[2], Some(&[1., -100.])).unwrap();
    let (m, m2, s, r, sm, ln, tr, sum) = (
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2, 2], None).unwrap(),
        tg.tensor(&[2], None).unwrap(),
    );
    assert_eq!(a.len(), 6);
    assert!(tg.tensor(&[2, 3], Some(&[1.0])).is_err());
    let mut c = gpu.commands().unwrap();
    assert!(tg.add(&mut c, &a, &b, &m).is_err()); /* Formen passen nicht, Liste bleibt unverändert */
    tg.matmul(&mut c, &a, &b, &m, false, false).unwrap();
    tg.matmul(&mut c, &a, &bt, &m2, false, true).unwrap();
    tg.add(&mut c, &m, &row, &s).unwrap(); /* Broadcast über die letzte Achse */
    tg.relu(&mut c, &s, &r).unwrap();
    tg.softmax(&mut c, &m, &sm).unwrap();
    tg.layer_norm(&mut c, &m, 1e-5, &ln).unwrap();
    tg.transpose(&mut c, &m, &tr).unwrap();
    tg.sum_last(&mut c, &m, &sum).unwrap();
    c.submit().unwrap();
    let mm = [58f32, 64., 139., 154.];
    assert!(close(&m.download().unwrap(), &mm));
    assert!(close(&m2.download().unwrap(), &mm));
    assert!(close(&r.download().unwrap(), &[59., 0., 140., 54.]));
    let e = (-6f32).exp();
    assert!(close(&sm.download().unwrap(), &[e / (1. + e), 1. / (1. + e), (-15f32).exp() / (1. + (-15f32).exp()), 1. / (1. + (-15f32).exp())]));
    let l = ln.download().unwrap();
    assert!((l[0] + 1.0).abs() < 1e-3 && (l[1] - 1.0).abs() < 1e-3);
    assert!(close(&tr.download().unwrap(), &[58., 139., 64., 154.]));
    assert!(close(&sum.download().unwrap(), &[122., 293.]));
    a.upload(&[0.; 6]).unwrap();
    let mut c = gpu.commands().unwrap();
    tg.matmul(&mut c, &a, &b, &m, false, false).unwrap();
    c.submit().unwrap();
    assert_eq!(m.download().unwrap(), vec![0.0; 4]);
    println!("gpu: compute.tensor_gpu – matmul (auch transponiert), add mit Broadcast, relu, softmax, layer_norm, transpose, sum_last, upload");
}
