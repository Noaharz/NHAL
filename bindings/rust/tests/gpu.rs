//! gfx.device (Compute-Weg) über die Rust-Bindings: Puffer, Shader in allen
//! Sprachen der Backends, Compute-Pipeline, Dispatch, Kopie, Zurücklesen.

use nhal::{
    buffer_usage, texture_usage, Batch2dDesc, BindingKind, Context, Format, Gfx2dBatch, GfxDevice, Rect2d, Request,
    ShaderSource, Sprite, TensorGpu, Tilemap, Ui, UiBasic, UiInput, Vertex2d,
};
use nhal::ui_input::{KEY_BACKSPACE, KEY_ENTER, MOUSE_LEFT};
use nhal::{format_support, window_flags, Atomics64, BufferAddress, GfxAllocator, MeshShader, Raytracing, BlasGeometry, Instance, MeshPipelineDesc, Blend, ColorAttachment, ColorTarget, Compare, Cull, DepthAttachment, GroupEntry, QueryKind, RenderPassDesc, SamplerDesc, StencilFace, StencilOp, StencilState, TextureDesc, ViewDesc, RenderPipelineDesc, VertexAttribute, VertexFormat, VertexLayout, WindowBasic};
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
    let ctx = Context::new(&[
        Request::optional::<GfxDevice>(),
        Request::optional::<TensorGpu>(),
        Request::optional::<Gfx2dBatch>(),
        Request::optional::<UiBasic>(),
        Request::optional::<WindowBasic>(),
        Request::optional::<GfxAllocator>(),
        Request::optional::<MeshShader>(),
        Request::optional::<Raytracing>(),
        Request::optional::<BufferAddress>(),
        Request::optional::<Atomics64>(),
    ]).expect("nhal_init");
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
    assert!(info.max_color_targets >= 4 && info.max_color_targets <= 8);
    assert!(info.max_samplers_per_stage >= 16 && info.max_sampled_textures_per_stage >= 16);
    let need = format_support::SAMPLED | format_support::RENDER_TARGET | format_support::BLEND;
    assert_eq!(gpu.format_support(Format::R16Float) & need, need);
    assert_eq!(gpu.format_support(Format::Rg16Float) & need, need);

    let input: Vec<f32> = (0..256).map(|i| i as f32).collect();
    let data = gpu.buffer_f32(&input, buffer_usage::STORAGE | buffer_usage::COPY_SRC | buffer_usage::COPY_DST).unwrap();
    let readback = gpu.buffer(data.size(), buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    if let Some(a) = gpu.address(&ctx) {
        let (x, y) = (a.address(&data), a.address(&readback));
        assert!(x != 0 && y != 0 && x != y);
        println!("gpu: gfx.buffer_address – Adressen {x:#x}, {y:#x}; gfx.atomics64 {}", if gpu.atomics64(&ctx) { "aktiv" } else { "fehlt" });
    }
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
    batch2d(&ctx, &gpu);
    ui(&ctx, &gpu);
    surface(&ctx, &gpu);
    render(&gpu);
    groups_fences_mips(&gpu);
    advanced(&gpu);
    allocator(&ctx, &gpu);
    mesh(&ctx, &gpu);
    raytracing(&ctx, &gpu);
    slang_files(&gpu);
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

const RED: u32 = 0xFF0000FF;
const GREEN: u32 = 0xFF00FF00;
const BLUE: u32 = 0xFFFF0000;
const WHITE: u32 = 0xFFFFFFFF;
const YELLOW: u32 = 0xFF00FFFF;
const CYAN: u32 = 0xFFFFFF00;

/// gfx2d.batch: dasselbe Bild wie tests/features/gfx2d_test.c, Pixel zurückgelesen.
fn batch2d(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    const W: u32 = 64;
    const ROW: u32 = 256;
    let checker = gpu.texture(2, 2, Format::Rgba8Unorm, texture_usage::SAMPLED | texture_usage::COPY_DST).unwrap();
    checker.write_rgba(&[RED, GREEN, BLUE, WHITE]).unwrap();
    let atlas = gpu.texture(2, 1, Format::Rgba8Unorm, texture_usage::SAMPLED | texture_usage::COPY_DST).unwrap();
    atlas.write_rgba(&[YELLOW, CYAN]).unwrap();
    assert!(atlas.write(&[0; 4], 8).is_err());
    let target = gpu.texture(W, W, Format::Rgba8Unorm, texture_usage::RENDER_TARGET | texture_usage::COPY_SRC).unwrap();
    let readback = gpu.buffer((ROW * W) as u64, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let Some(b) = gpu.batch2d(ctx, &Batch2dDesc::default()) else {
        println!("gpu: gfx2d.batch nicht aktiv");
        return;
    };
    let mut b = b.unwrap();
    let mut small = gpu.batch2d(ctx, &Batch2dDesc { max_vertices: 8, max_indices: 12, ..Default::default() }).unwrap().unwrap();
    assert_eq!(b.measure(None, 2.0, "Hi"), (24.0, 18.0));
    assert_eq!(b.measure(None, 1.0, "Ä\nÖüß€"), (24.0, 18.0));

    b.begin(W, W);
    b.rect(0., 0., 32., 64., RED);
    b.text(None, 2., 2., 2.0, WHITE, "H");
    b.set_clip(Some(Rect2d { x: 0., y: 40., w: 8., h: 8. }));
    let v = |x: f32, y: f32| Vertex2d { x, y, u: 0., v: 0., color: GREEN };
    b.triangles(None, &[v(-64., -64.), v(200., -64.), v(-64., 200.)], &[0, 1, 2]).unwrap();
    assert!(b.triangles(None, &[v(0., 0.)], &[0, 1, 2]).is_err());
    b.set_clip(None);
    b.sprite(Some(&checker), &Sprite { x: 32., y: 0., w: 32., h: 32., ..Default::default() });
    let tiles = [0u16, 1, 1, 0xFFFF];
    let map = Tilemap {
        atlas: &atlas,
        atlas_columns: 2,
        atlas_rows: 1,
        tiles: &tiles,
        map_width: 2,
        map_height: 2,
        x: 32.,
        y: 32.,
        tile_width: 16.,
        tile_height: 16.,
        color: 0,
    };
    b.tilemap(&map).unwrap();

    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&target, None, Some([0., 0., 0., 1.])).unwrap();
        b.end(&mut p).unwrap();
        small.begin(W, W);
        for _ in 0..3 {
            small.rect(60., 60., 1., 1., BLUE);
        }
        assert_eq!(small.end(&mut p).unwrap_err().code, nhal::Code::OutOfMemory);
    }
    c.copy_texture_to_buffer(&target, &readback, 0, ROW);
    c.submit().unwrap();
    let px = readback.read(0, (ROW * W) as u64).unwrap();
    let at = |x: usize, y: usize| {
        let i = y * ROW as usize + x * 4;
        u32::from_le_bytes([px[i], px[i + 1], px[i + 2], px[i + 3]])
    };
    for (x, y, want, what) in [
        (20, 30, RED, "Rechteck"),
        (2, 2, WHITE, "Text H oben links"),
        (4, 2, RED, "Text H Lücke"),
        (4, 8, WHITE, "Text H Querstrich"),
        (2, 44, GREEN, "Dreieck im Clip"),
        (10, 44, RED, "Dreieck außerhalb des Clips"),
        (2, 38, RED, "Dreieck über dem Clip"),
        (36, 4, RED, "Sprite oben links"),
        (60, 4, GREEN, "Sprite oben rechts"),
        (36, 28, BLUE, "Sprite unten links"),
        (60, 28, WHITE, "Sprite unten rechts"),
        (36, 36, YELLOW, "Kachel 0"),
        (60, 36, CYAN, "Kachel 1"),
        (36, 60, CYAN, "Kachel 1 unten"),
        (56, 56, 0xFF000000, "leere Kachel"),
        (60, 60, BLUE, "Überlauf-Batch zeichnet, was passt"),
    ] {
        assert_eq!(at(x, y), want, "{what} bei ({x},{y})");
    }
    /* Nach dem Abschicken ist der Batch wieder frei für das nächste Bild. */
    b.begin(W, W);
    println!("gpu: gfx2d.batch – Rechteck, Text, Clip, Dreiecke, Sprite, Tilemap, Überlauf; Pixel zurückgelesen");
}

#[derive(Default)]
struct UiState {
    win: Rect2d,
    clicks: u32,
    check: bool,
    volume: f32,
    name: String,
    pick: i32,
    r_button: Rect2d,
    r_check: Rect2d,
    r_slider: Rect2d,
    r_text: Rect2d,
}

fn ui_frame(ui: &mut Ui<'_, '_>, st: &mut UiState, input: &UiInput) {
    ui.batch().begin(512, 512);
    ui.begin_frame(input);
    ui.window_begin("Einstellungen", &mut st.win, 0);
    ui.label("Hallo");
    if ui.button("Klick") {
        st.clicks += 1;
    }
    st.r_button = ui.last_item();
    ui.checkbox("Ton an", &mut st.check);
    st.r_check = ui.last_item();
    ui.slider("Lautst.", &mut st.volume, 0.0, 1.0);
    st.r_slider = ui.last_item();
    ui.text_input("Name", &mut st.name, 32);
    st.r_text = ui.last_item();
    ui.listbox("Liste", &["Eins", "Zwei", "Drei"], &mut st.pick, 2);
    ui.window_end();
    ui.end_frame();
}

/// ui.basic: Klick, Checkbox, Slider, Textfeld, Fenster ziehen; ein Bild gezeichnet und zurückgelesen.
fn ui(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    let Some(b) = gpu.batch2d(ctx, &Batch2dDesc::default()) else { return };
    let mut ui = match Ui::new(ctx, b.unwrap(), None) {
        Ok(u) => u,
        Err(e) => {
            println!("gpu: ui.basic nicht aktiv ({})", e.reason);
            return;
        }
    };
    assert!(ui.default_style().padding > 0.0);
    let mut st = UiState { win: Rect2d { x: 20., y: 20., w: 300., h: 400. }, name: "Al".into(), pick: -1, ..Default::default() };
    let at = |x: f32, y: f32, b: u32| UiInput { width: 512., height: 512., mouse_x: x, mouse_y: y, mouse_buttons: b, ..Default::default() };
    let none = at(-1., -1., 0);
    let mid = |r: Rect2d| (r.x + r.w * 0.5, r.y + r.h * 0.5);
    ui_frame(&mut ui, &mut st, &none);
    ui_frame(&mut ui, &mut st, &none);
    assert!(!ui.want_mouse() && !ui.want_keyboard());

    let (bx, by) = mid(st.r_button);
    ui_frame(&mut ui, &mut st, &at(bx, by, MOUSE_LEFT));
    assert_eq!(st.clicks, 0);
    ui_frame(&mut ui, &mut st, &at(bx, by, 0));
    assert_eq!(st.clicks, 1);
    assert!(ui.want_mouse());

    let (cx, cy) = mid(st.r_check);
    ui_frame(&mut ui, &mut st, &at(cx, cy, MOUSE_LEFT));
    ui_frame(&mut ui, &mut st, &at(cx, cy, 0));
    assert!(st.check);

    let (sx, sy) = (st.r_slider.x + 4., mid(st.r_slider).1);
    ui_frame(&mut ui, &mut st, &at(sx + 30., sy, MOUSE_LEFT));
    ui_frame(&mut ui, &mut st, &at(sx + 400., sy, MOUSE_LEFT));
    ui_frame(&mut ui, &mut st, &at(sx + 400., sy, 0));
    assert!((st.volume - 1.0).abs() < 1e-6);

    let (fx, fy) = (st.r_text.x + 10., mid(st.r_text).1);
    ui_frame(&mut ui, &mut st, &at(fx, fy, MOUSE_LEFT));
    ui_frame(&mut ui, &mut st, &at(fx, fy, 0));
    assert!(ui.want_keyboard());
    ui_frame(&mut ui, &mut st, &UiInput { text: Some("i ü".into()), ..none.clone() });
    assert_eq!(st.name, "Ali ü");
    ui_frame(&mut ui, &mut st, &UiInput { keys: KEY_BACKSPACE, ..none.clone() });
    assert_eq!(st.name, "Ali ");
    let caret = ui.text_cursor().expect("Textcursor im fokussierten Feld");
    assert!(caret.x > st.r_text.x && caret.x < st.r_text.x + st.r_text.w && caret.h > 0.0);
    ui_frame(&mut ui, &mut st, &UiInput { keys: KEY_ENTER, ..none.clone() });
    assert!(!ui.want_keyboard());
    assert!(ui.text_cursor().is_none());

    let (tx, ty) = (st.win.x + 60., st.win.y + 6.);
    ui_frame(&mut ui, &mut st, &at(tx, ty, MOUSE_LEFT));
    ui_frame(&mut ui, &mut st, &at(tx - 15., ty + 10., MOUSE_LEFT));
    ui_frame(&mut ui, &mut st, &at(tx - 15., ty + 10., 0));
    assert!((st.win.x - 5.).abs() < 1e-3 && (st.win.y - 30.).abs() < 1e-3, "{:?}", st.win);

    /* Ein Bild zeichnen: im Fenster dessen Hintergrund, links darüber die Löschfarbe. */
    let target = gpu.texture(512, 512, Format::Rgba8Unorm, texture_usage::RENDER_TARGET | texture_usage::COPY_SRC).unwrap();
    let readback = gpu.buffer(2048 * 512, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    ui_frame(&mut ui, &mut st, &none);
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&target, None, Some([0., 0., 0., 1.])).unwrap();
        ui.batch().end(&mut p).unwrap();
    }
    c.copy_texture_to_buffer(&target, &readback, 0, 2048);
    c.submit().unwrap();
    let px = readback.read(0, 2048 * 512).unwrap();
    let at_px = |x: usize, y: usize| u32::from_le_bytes(px[y * 2048 + x * 4..y * 2048 + x * 4 + 4].try_into().unwrap());
    assert_eq!(at_px(2, 2), 0xFF000000, "außerhalb des Fensters");
    assert_ne!(at_px(100, 120), 0xFF000000, "im Fenster");
    println!("gpu: ui.basic – Button, Checkbox, Slider, Textfeld, Liste, Fenster ziehen, want_mouse/keyboard; Bild gezeichnet");
}

/// Oberfläche eines NHAL-Fensters: grün löschen, zurücklesen, zeigen.
fn surface(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    let Some(w) = ctx.windows() else {
        println!("gpu: Oberfläche übersprungen – window.basic nicht aktiv");
        return;
    };
    let win = match w.create("NHAL – Oberfläche", 32, 16, window_flags::HIDDEN) {
        Ok(win) => win,
        Err(e) => {
            println!("gpu: Oberfläche übersprungen – kein Fenster ({})", e.reason);
            return;
        }
    };
    win.set_text_input_rect(4, 2, 1, 12).unwrap(); /* Kandidatenfenster der Eingabemethode */
    let mut surf = match gpu.surface(&win) {
        Ok(s) => s,
        Err(e) => {
            println!("gpu: Oberfläche übersprungen – {}", e.reason);
            return;
        }
    };
    surf.configure(32, 16, true).unwrap();
    let fmt = surf.format().unwrap();
    assert!(fmt == Format::Bgra8Unorm || fmt == Format::Rgba8Unorm, "{fmt:?}");
    let readback = gpu.buffer(256 * 16, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let Some(frame) = surf.acquire().unwrap() else {
        println!("gpu: Oberfläche hat gerade keine Textur frei – übersprungen");
        return;
    };
    let mut c = gpu.commands().unwrap();
    drop(c.render_pass(frame.texture(), None, Some([0., 1., 0., 1.])).unwrap());
    c.copy_texture_to_buffer(frame.texture(), &readback, 0, 256);
    c.submit().unwrap();
    frame.present().unwrap();
    let px = readback.read(16, 4).unwrap();
    assert_eq!((px[1], px[3]), (255, 255), "grün und deckend: {px:?}");
    assert_eq!((px[0], px[2]), (0, 0));
    println!("gpu: Oberfläche ({fmt:?}) eines NHAL-Fensters – löschen, zurücklesen, zeigen");
}

/* Render-Shader wie in tests/features/gfx_test.c. */
const R_MSL: &str = "#include <metal_stdlib>\nusing namespace metal;\nstruct VIn { float2 p [[attribute(0)]]; };\nstruct VOut { float4 pos [[position]]; };\nvertex VOut vs(VIn in [[stage_in]]) { VOut o; o.pos = float4(in.p, 0.0, 1.0); return o; }\nfragment float4 fs(constant float4& color [[buffer(0)]]) { return color; }\nstruct TOut { float4 pos [[position]]; float2 uv; };\nvertex TOut tvs(uint i [[vertex_id]]) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    TOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); o.uv = float2(x, y); return o;\n}\nfragment float4 tfs(TOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(1)]]) {\n    return tex.sample(smp, in.uv);\n}\n";
const R_WGSL: &str = "struct Params { color: vec4<f32> };\n@group(0) @binding(0) var<uniform> params: Params;\n@vertex fn vs(@location(0) p: vec2<f32>) -> @builtin(position) vec4<f32> { return vec4<f32>(p, 0.0, 1.0); }\n@fragment fn fs() -> @location(0) vec4<f32> { return params.color; }\nstruct TOut { @builtin(position) pos: vec4<f32>, @location(0) uv: vec2<f32> };\n@vertex fn tvs(@builtin(vertex_index) i: u32) -> TOut {\n    let x = f32((i << 1u) & 2u); let y = f32(i & 2u);\n    var o: TOut; o.pos = vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); o.uv = vec2<f32>(x, y); return o;\n}\n@group(0) @binding(0) var tex: texture_2d<f32>;\n@group(0) @binding(1) var smp: sampler;\n@fragment fn tfs(v: TOut) -> @location(0) vec4<f32> { return textureSample(tex, smp, v.uv); }\n";
const R_HLSL: &str = "cbuffer Params : register(b0) { float4 color; };\nTexture2D tex : register(t0);\nSamplerState smp : register(s1);\nfloat4 vs(float2 p : TEXCOORD0) : SV_Position { return float4(p, 0.0, 1.0); }\nfloat4 fs() : SV_Target { return color; }\nstruct TOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\nTOut tvs(uint i : SV_VertexID) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    TOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); o.uv = float2(x, y); return o;\n}\nfloat4 tfs(TOut v) : SV_Target { return tex.Sample(smp, v.uv); }\n";
const R_GLSL: &str = "#ifdef NHAL_ENTRY_vs\nlayout(location = 0) in vec2 p;\nvoid vs() { gl_Position = vec4(p, 0.0, 1.0); }\n#endif\n#ifdef NHAL_ENTRY_fs\nlayout(set = 0, binding = 0) uniform Params { vec4 color; };\nlayout(location = 0) out vec4 o;\nvoid fs() { o = color; }\n#endif\n#ifdef NHAL_ENTRY_tvs\nlayout(location = 0) out vec2 uv;\nvoid tvs() {\n    float x = float((gl_VertexIndex << 1) & 2); float y = float(gl_VertexIndex & 2);\n    gl_Position = vec4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0); uv = vec2(x, y);\n}\n#endif\n#ifdef NHAL_ENTRY_tfs\nlayout(location = 0) in vec2 uv;\nlayout(set = 0, binding = 0) uniform texture2D tex;\nlayout(set = 0, binding = 1) uniform sampler smp;\nlayout(location = 0) out vec4 o;\nvoid tfs() { o = texture(sampler2D(tex, smp), uv); }\n#endif\n";

/// Render-Pipelines: Rechteck aus Vertex- und Index-Puffer mit Uniform-Farbe und Backface-Culling;
/// Vollbild-Dreieck, das eine Textur mit nächstem Texel abtastet.
fn render(gpu: &nhal::Gpu<'_>) {
    const ROW: usize = 256;
    let src = ShaderSource {
        msl: Some(R_MSL.into()),
        wgsl: Some(R_WGSL.into()),
        hlsl: Some(R_HLSL.into()),
        glsl: Some(R_GLSL.into()),
        spirv: None,
    };
    let shader = gpu.shader(&src).unwrap();
    let quad: Vec<u8> = [-1f32, -1., 0., -1., 0., 1., -1., 1.].iter().flat_map(|v| v.to_le_bytes()).collect();
    let idx: Vec<u8> = [0u16, 1, 2, 0, 2, 3].iter().flat_map(|v| v.to_le_bytes()).collect();
    let vb = gpu.buffer(quad.len() as u64, buffer_usage::VERTEX, Some(&quad)).unwrap();
    let ib = gpu.buffer(idx.len() as u64, buffer_usage::INDEX, Some(&idx)).unwrap();
    let ub = gpu.buffer(512, buffer_usage::UNIFORM | buffer_usage::COPY_DST, None).unwrap();
    let red: Vec<u8> = [1f32, 0., 0., 1.].iter().flat_map(|v| v.to_le_bytes()).collect();
    ub.write(256, &red).unwrap();
    let attrs = [VertexAttribute { format: VertexFormat::Float32x2, offset: 0, location: 0 }];
    let layout = [VertexLayout { stride: 8, per_instance: false, attributes: &attrs }];
    let pipe = gpu
        .render_pipeline(
            &shader,
            &RenderPipelineDesc {
                vertex_buffers: &layout,
                bindings: &[(0, BindingKind::UniformBuffer)],
                cull: Cull::Back,
                ..Default::default()
            },
        )
        .unwrap();
    let target = gpu.texture(64, 64, Format::Rgba8Unorm, texture_usage::RENDER_TARGET | texture_usage::COPY_SRC).unwrap();
    let rb = gpu.buffer((ROW * 64) as u64, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&target, None, Some([0., 0., 1., 1.])).unwrap();
        p.set_pipeline(&pipe);
        p.set_vertex_buffer(0, &vb, 0);
        p.set_index_buffer(&ib, false, 0);
        p.set_buffer(0, &ub, 256, 16);
        p.draw_indexed(6, 1, 0, 0, 0);
    }
    c.copy_texture_to_buffer(&target, &rb, 0, ROW as u32);
    c.submit().unwrap();
    let px = rb.read(0, (ROW * 64) as u64).unwrap();
    let at = |x: usize, y: usize| &px[y * ROW + x * 4..y * ROW + x * 4 + 4];
    assert_eq!(at(8, 32), [255, 0, 0, 255], "links rot");
    assert_eq!(at(56, 32), [0, 0, 255, 255], "rechts blau");
    assert_eq!(at(63, 63), [0, 0, 255, 255]);

    /* Tiefe: dasselbe Rechteck zweimal (erst rot, dann mit Null-Uniform); LESS lässt Rot stehen. */
    let dpipe = gpu
        .render_pipeline(
            &shader,
            &RenderPipelineDesc {
                vertex_buffers: &layout,
                bindings: &[(0, BindingKind::UniformBuffer)],
                depth_format: Some(Format::Depth32Float),
                ..Default::default()
            },
        )
        .unwrap();
    let depth = gpu.texture(64, 64, Format::Depth32Float, texture_usage::RENDER_TARGET).unwrap();
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass_with_depth(&target, None, Some([0., 0., 1., 1.]), &depth, Some(1.0)).unwrap();
        p.set_pipeline(&dpipe);
        p.set_vertex_buffer(0, &vb, 0);
        p.set_index_buffer(&ib, false, 0);
        p.set_buffer(0, &ub, 256, 16);
        p.draw_indexed(6, 1, 0, 0, 0);
        p.set_buffer(0, &ub, 0, 16);
        p.draw_indexed(6, 1, 0, 0, 0);
    }
    c.copy_texture_to_buffer(&target, &rb, 0, ROW as u32);
    c.submit().unwrap();
    let px = rb.read(0, (ROW * 64) as u64).unwrap();
    assert_eq!(&px[32 * ROW + 32..32 * ROW + 36], [255, 0, 0, 255], "Tiefentest");

    /* MSAA: 4 Samples, in eine normale Textur aufgelöst. */
    let mpipe = gpu
        .render_pipeline(
            &shader,
            &RenderPipelineDesc {
                vertex_buffers: &layout,
                bindings: &[(0, BindingKind::UniformBuffer)],
                sample_count: 4,
                ..Default::default()
            },
        )
        .unwrap();
    let msaa = gpu.texture_ex(64, 64, Format::Rgba8Unorm, texture_usage::RENDER_TARGET, 4).unwrap();
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&msaa, Some(&target), Some([0., 1., 0., 1.])).unwrap();
        p.set_pipeline(&mpipe);
        p.set_vertex_buffer(0, &vb, 0);
        p.set_index_buffer(&ib, false, 0);
        p.set_buffer(0, &ub, 256, 16);
        p.draw_indexed(6, 1, 0, 0, 0);
    }
    c.copy_texture_to_buffer(&target, &rb, 0, ROW as u32);
    c.submit().unwrap();
    let px = rb.read(0, (ROW * 64) as u64).unwrap();
    assert_eq!(&px[32 * ROW + 32..32 * ROW + 36], [255, 0, 0, 255], "MSAA links");
    assert_eq!(&px[32 * ROW + 224..32 * ROW + 228], [0, 255, 0, 255], "MSAA rechts");

    let checker: Vec<u8> = (0..16)
        .flat_map(|i| {
            let (x, y) = (i % 4, i / 4);
            [(x * 60) as u8, (y * 60) as u8, if (x + y) & 1 == 1 { 255 } else { 0 }, 255]
        })
        .collect();
    let tex = gpu.texture(4, 4, Format::Rgba8Unorm, texture_usage::SAMPLED | texture_usage::COPY_DST).unwrap();
    tex.write(&checker, 16).unwrap();
    let smp = gpu.sampler(false, false).unwrap();
    let tpipe = gpu
        .render_pipeline(
            &shader,
            &RenderPipelineDesc {
                vertex_entry: "tvs",
                fragment_entry: "tfs",
                bindings: &[(0, BindingKind::SampledTexture), (1, BindingKind::Sampler)],
                ..Default::default()
            },
        )
        .unwrap();
    let small = gpu.texture(4, 4, Format::Rgba8Unorm, texture_usage::RENDER_TARGET | texture_usage::COPY_SRC).unwrap();
    /* Fehlende Bindung: submit meldet den Fehler. */
    let mut bad = gpu.commands().unwrap();
    {
        let mut p = bad.render_pass(&small, None, Some([0.; 4])).unwrap();
        p.set_pipeline(&tpipe);
        p.set_texture(0, &tex);
        p.draw(3, 1, 0, 0);
    }
    assert_eq!(bad.submit().unwrap_err().code, nhal::Code::InvalidArgument);
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&small, None, Some([0.; 4])).unwrap();
        p.set_pipeline(&tpipe);
        p.set_texture(0, &tex);
        p.set_sampler(1, &smp);
        p.draw(3, 1, 0, 0);
    }
    c.copy_texture_to_buffer(&small, &rb, 0, ROW as u32);
    c.submit().unwrap();
    let px = rb.read(0, (ROW * 4) as u64).unwrap();
    for y in 0..4 {
        assert_eq!(&px[y * ROW..y * ROW + 16], &checker[y * 16..y * 16 + 16], "Zeile {y}");
    }
    println!("gpu: Render-Pipelines – Vertex/Index-Puffer, Uniform, Culling, Tiefe, MSAA, Textur mit Sampler, fehlende Bindung gemeldet");
}

/* Compute mit Gruppe, Slot-Bindung und Push-Konstanten wie in tests/features/gfx2_test.c. */
const G_MSL: &str = "#include <metal_stdlib>\nusing namespace metal;\nstruct C { float4 color; };\nstruct Tint { float4 color; };\nstruct M { float mul; float p0; float p1; float p2; };\nstruct VOut { float4 pos [[position]]; };\nvertex VOut tri(uint i [[vertex_id]]) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    VOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0); return o;\n}\nstruct FOut { float4 c0 [[color(0)]]; float4 c1 [[color(1)]]; };\nfragment FOut mrt(constant C& c [[buffer(30)]], constant Tint& t [[buffer(0)]]) {\n    FOut o; o.c0 = c.color; o.c1 = t.color; return o;\n}\nconstant float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };\nvertex VOut rect(uint i [[vertex_id]]) { VOut o; o.pos = float4(kPos[i], 0.5, 1.0); return o; }\nfragment float4 solid(constant C& c [[buffer(30)]]) { return c.color; }\nkernel void scale(device const float* addv [[buffer(0)]], device float* data [[buffer(1)]],\n                  constant M& m [[buffer(30)]], uint id [[thread_position_in_grid]]) {\n    data[id] = data[id] * m.mul + addv[id];\n}\n";
const G_WGSL: &str = "struct M { mul: f32, p0: f32, p1: f32, p2: f32 };\n@group(0) @binding(0) var<storage, read> addv: array<f32>;\n@group(1) @binding(1) var<storage, read_write> data: array<f32>;\n@group(3) @binding(0) var<uniform> m: M;\n@compute @workgroup_size(64) fn scale(@builtin(global_invocation_id) id: vec3<u32>) {\n    if (id.x < arrayLength(&data)) { data[id.x] = data[id.x] * m.mul + addv[id.x]; }\n}\n";
const G_HLSL: &str = "StructuredBuffer<float> addv : register(t0, space0);\nRWStructuredBuffer<float> data : register(u1, space1);\ncbuffer M : register(b0, space3) { float mul; float p0; float p1; float p2; };\n[numthreads(NHAL_WORKGROUP_SIZE)] void scale(uint3 id : SV_DispatchThreadID) {\n    uint n, stride; data.GetDimensions(n, stride);\n    if (id.x < n) data[id.x] = data[id.x] * mul + addv[id.x];\n}\n";
const G_GLSL: &str = "layout(set = 0, binding = 0) readonly buffer A { float addv[]; };\nlayout(set = 1, binding = 1) buffer D { float data[]; };\nlayout(push_constant) uniform M { float mul; float p0; float p1; float p2; } m;\nvoid scale() { uint i = gl_GlobalInvocationID.x; if (i < data.length()) data[i] = data[i] * m.mul + addv[i]; }\n";

fn f32s(v: &[f32]) -> Vec<u8> {
    v.iter().flat_map(|x| x.to_le_bytes()).collect()
}

/// Gruppen (Layout in der Pipeline, Gruppe 1 im Pass), Push-Konstanten, Fence, Mip-Stufen, Views, write_level.
fn groups_fences_mips(gpu: &nhal::Gpu<'_>) {
    const N: usize = 256;
    let shader = gpu
        .shader(&ShaderSource { msl: Some(G_MSL.into()), wgsl: Some(G_WGSL.into()), hlsl: Some(G_HLSL.into()), glsl: Some(G_GLSL.into()), spirv: None })
        .unwrap();
    let data_layout = gpu.group_layout(&[(1, BindingKind::StorageBuffer, 4)]).unwrap();
    let pipe = gpu
        .compute_pipeline_with_groups(&shader, "scale", &[(0, BindingKind::ReadStorageBuffer)], [None, Some(&data_layout), None], 16, [64, 1, 1])
        .unwrap();
    drop(data_layout); /* Pipeline und Gruppe halten das Layout selbst */
    let data_v: Vec<f32> = (0..N).map(|i| i as f32).collect();
    let add_v: Vec<f32> = (0..N).map(|i| 0.5 * i as f32).collect();
    let data = gpu.buffer_f32(&data_v, buffer_usage::STORAGE | buffer_usage::COPY_SRC).unwrap();
    let add = gpu.buffer_f32(&add_v, buffer_usage::STORAGE).unwrap();
    let layout2 = gpu.group_layout(&[(1, BindingKind::StorageBuffer, 4)]).unwrap();
    let group = gpu.group(&layout2, &[GroupEntry::Buffer { slot: 1, buffer: &data, offset: 0, size: 0 }]).unwrap();
    assert!(gpu.group(&layout2, &[]).is_err()); /* Eintrag fehlt */
    let mut fence = gpu.fence().unwrap();
    assert!(fence.status().is_err()); /* nie abgeschickt */
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.compute_pass().unwrap();
        p.set_constants(&f32s(&[3.0, 0., 0., 0.]));
        p.set_pipeline(&pipe);
        p.set_buffer(0, &add, 0, 0);
        p.set_group(1, &group);
        p.dispatch((N / 64) as u32, 1, 1);
    }
    c.signal_fence(&fence);
    c.submit().unwrap();
    assert!(fence.wait(u64::MAX).unwrap() && fence.status().unwrap());
    let out = data.read_f32().unwrap();
    assert!(out.iter().enumerate().all(|(i, &v)| v == 3.5 * i as f32), "{:?}", &out[..4]);
    fence.reset();
    assert!(fence.status().is_err());

    /* Mip-Stufen: Spalten abwechselnd rot und blau; Stufe 1 ist der Mittelwert. */
    let tex = gpu
        .texture_with(&TextureDesc {
            width: 8,
            height: 8,
            usage: texture_usage::SAMPLED | texture_usage::RENDER_TARGET | texture_usage::COPY_SRC | texture_usage::COPY_DST,
            mip_levels: 4,
            ..Default::default()
        })
        .unwrap();
    let px: Vec<u32> = (0..64).map(|i| if i % 2 == 0 { RED } else { BLUE }).collect();
    tex.write_rgba(&px).unwrap();
    let mip1 = tex.view(&ViewDesc { base_mip: 1, mip_count: 1, layer_count: 1, ..Default::default() }).unwrap();
    let mip3 = tex.view(&ViewDesc { base_mip: 3, mip_count: 1, layer_count: 1, ..Default::default() }).unwrap();
    assert_eq!((mip1.width(), mip3.width()), (4, 1));
    let rb1 = gpu.buffer(256 * 4, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let rb3 = gpu.buffer(256, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let mut c = gpu.commands().unwrap();
    c.generate_mipmaps(&tex);
    c.copy_texture_to_buffer(&mip1, &rb1, 0, 256);
    c.submit().unwrap();
    let m1 = rb1.read(0, 16).unwrap();
    let near = |v: u8, w: u8| (v as i32 - w as i32).abs() <= 2;
    assert!(near(m1[0], 128) && m1[1] == 0 && near(m1[2], 128) && m1[3] == 255, "Stufe 1: {:?}", &m1[..4]);
    /* write_level wirkt vor der nächsten Liste. */
    tex.write_level(3, 0, &GREEN.to_le_bytes(), 4).unwrap();
    let mut c = gpu.commands().unwrap();
    c.copy_texture_to_buffer(&mip3, &rb3, 0, 256);
    c.submit().unwrap();
    assert_eq!(rb3.read(0, 4).unwrap(), GREEN.to_le_bytes());
    assert!(tex.write_level(4, 0, &[0; 4], 4).is_err()); /* Stufe gibt es nicht */
    println!("gpu: Gruppen, Push-Konstanten, Fence, Mip-Stufen erzeugt, Views, write_level");
}

/* Render-Shader aus tests/features/gfx2_test.c (tri/mrt, rect/solid). */
const A_MSL: &str = "#include <metal_stdlib>\nusing namespace metal;\nstruct C { float4 color; };\nstruct Tint { float4 color; };\nstruct M { float mul; float p0; float p1; float p2; };\nstruct VOut { float4 pos [[position]]; };\nvertex VOut tri(uint i [[vertex_id]]) {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    VOut o; o.pos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0); return o;\n}\nstruct FOut { float4 c0 [[color(0)]]; float4 c1 [[color(1)]]; };\nfragment FOut mrt(constant C& c [[buffer(30)]], constant Tint& t [[buffer(0)]]) {\n    FOut o; o.c0 = c.color; o.c1 = t.color; return o;\n}\nconstant float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };\nvertex VOut rect(uint i [[vertex_id]]) { VOut o; o.pos = float4(kPos[i], 0.5, 1.0); return o; }\nfragment float4 solid(constant C& c [[buffer(30)]]) { return c.color; }\nkernel void scale(device const float* addv [[buffer(0)]], device float* data [[buffer(1)]],\n                  constant M& m [[buffer(30)]], uint id [[thread_position_in_grid]]) {\n    data[id] = data[id] * m.mul + addv[id];\n}\n";
const A_WGSL: &str = "struct C { color: vec4<f32> };\nstruct Tint { color: vec4<f32> };\n@group(3) @binding(0) var<uniform> c: C;\n@group(0) @binding(0) var<uniform> tint: Tint;\n@vertex fn tri(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {\n    let x = f32((i << 1u) & 2u); let y = f32(i & 2u);\n    return vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n}\nstruct FOut { @location(0) c0: vec4<f32>, @location(1) c1: vec4<f32> };\n@fragment fn mrt() -> FOut { var o: FOut; o.c0 = c.color; o.c1 = tint.color; return o; }\n@vertex fn rect(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {\n    var p = array<vec2<f32>, 4>(vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),\n                                vec2<f32>(-1.0, 1.0));\n    return vec4<f32>(p[i], 0.5, 1.0);\n}\n@fragment fn solid() -> @location(0) vec4<f32> { return c.color; }\n";
const A_HLSL: &str = "cbuffer C : register(b0, space3) { float4 color; };\ncbuffer Tint : register(b0, space0) { float4 tint; };\nfloat4 tri(uint i : SV_VertexID) : SV_Position {\n    float x = float((i << 1) & 2); float y = float(i & 2);\n    return float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n}\nstruct FOut { float4 c0 : SV_Target0; float4 c1 : SV_Target1; };\nFOut mrt() { FOut o; o.c0 = color; o.c1 = tint; return o; }\nstatic const float2 kPos[4] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, 1) };\nfloat4 rect(uint i : SV_VertexID) : SV_Position { return float4(kPos[i], 0.5, 1.0); }\nfloat4 solid() : SV_Target { return color; }\n";
const A_GLSL: &str = "layout(push_constant) uniform C { vec4 color; } c;\n#ifdef NHAL_ENTRY_tri\nvoid tri() {\n    float x = float((gl_VertexIndex << 1) & 2); float y = float(gl_VertexIndex & 2);\n    gl_Position = vec4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n}\n#endif\n#ifdef NHAL_ENTRY_mrt\nlayout(set = 0, binding = 0) uniform Tint { vec4 color; } tint;\nlayout(location = 0) out vec4 c0;\nlayout(location = 1) out vec4 c1;\nvoid mrt() { c0 = c.color; c1 = tint.color; }\n#endif\n#ifdef NHAL_ENTRY_rect\nconst vec2 kPos[4] = vec2[](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));\nvoid rect() { gl_Position = vec4(kPos[gl_VertexIndex], 0.5, 1.0); }\n#endif\n#ifdef NHAL_ENTRY_solid\nlayout(location = 0) out vec4 o;\nvoid solid() { o = c.color; }\n#endif\n";

/// MRT mit Schreibmaske und additivem Blending, MSAA mit Resolve, Tiefe LESS_EQUAL, Scissor,
/// Occlusion- und Zeitstempel-Abfragen, Indirect-Draws, Drehsinn im Uhrzeigersinn, Gruppen-Pool,
/// Stencil, gemappter Puffer, Vergleichs-Sampler.
fn advanced(gpu: &nhal::Gpu<'_>) {
    const ROW: usize = 256;
    let info = gpu.info();
    let sh = gpu
        .shader(&ShaderSource { msl: Some(A_MSL.into()), wgsl: Some(A_WGSL.into()), hlsl: Some(A_HLSL.into()), glsl: Some(A_GLSL.into()), spirv: None })
        .unwrap();
    let tint_layout = gpu.group_layout(&[(0, BindingKind::UniformBuffer, 2)]).unwrap();
    let mut tint_v = vec![0f32; 64];
    tint_v[1] = 0.5;
    tint_v[3] = 1.0;
    let tint = gpu.buffer_f32(&tint_v, buffer_usage::UNIFORM).unwrap();
    let args_v: [u32; 12] = [3, 1, 0, 0, 6, 1, 0, 0, 0, 4, 1, 1];
    let args_b: Vec<u8> = args_v.iter().flat_map(|v| v.to_le_bytes()).collect();
    let args = gpu.buffer(48, buffer_usage::INDIRECT, Some(&args_b)).unwrap();
    let idx_b: Vec<u8> = [0u16, 3, 2, 0, 2, 1].iter().flat_map(|v| v.to_le_bytes()).collect();
    let index = gpu.buffer(12, buffer_usage::INDEX, Some(&idx_b)).unwrap();
    let qbuf = gpu.buffer(512, buffer_usage::QUERY_RESOLVE | buffer_usage::COPY_SRC, None).unwrap();
    let rb0 = gpu.buffer((ROW * 64) as u64, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let rb1 = gpu.buffer((ROW * 64) as u64, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let rbi = gpu.buffer((ROW * 16) as u64, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let rt = texture_usage::RENDER_TARGET;
    let ms0 = gpu.texture_ex(64, 64, Format::Rgba8Unorm, rt, 4).unwrap();
    let ms1 = gpu.texture_ex(64, 64, Format::Rgba8Unorm, rt, 4).unwrap();
    let msd = gpu.texture_ex(64, 64, Format::Depth32Float, rt, 4).unwrap();
    let res0 = gpu.texture(64, 64, Format::Rgba8Unorm, rt | texture_usage::COPY_SRC).unwrap();
    let res1 = gpu.texture(64, 64, Format::Rgba8Unorm, rt | texture_usage::COPY_SRC).unwrap();
    let small = gpu.texture(16, 16, Format::Rgba8Unorm, rt | texture_usage::COPY_SRC).unwrap();
    let mut pool = gpu.group_pool(4).unwrap();
    let occ = gpu.query_set(QueryKind::Occlusion, 2).unwrap();
    let ts = info.timestamp_queries.then(|| gpu.query_set(QueryKind::Timestamp, 2).unwrap());

    let mrt = gpu
        .render_pipeline(
            &sh,
            &RenderPipelineDesc {
                vertex_entry: "tri",
                fragment_entry: "mrt",
                groups: [Some(&tint_layout), None, None],
                constants_size: 16,
                colors: &[
                    ColorTarget { format: Format::Rgba8Unorm, blend: Blend::None, write_mask: 1 | 8 },
                    ColorTarget { format: Format::Rgba8Unorm, blend: Blend::Additive, write_mask: 0 },
                ],
                depth_format: Some(Format::Depth32Float),
                depth_compare: Compare::LessEqual,
                sample_count: 4,
                ..Default::default()
            },
        )
        .unwrap();
    let solid = gpu
        .render_pipeline(
            &sh,
            &RenderPipelineDesc { vertex_entry: "rect", fragment_entry: "solid", constants_size: 16, cull: Cull::Back, front_face_cw: true, ..Default::default() },
        )
        .unwrap();
    {
        let tint_group = gpu.group_in_pool(&pool, &tint_layout, &[GroupEntry::Buffer { slot: 0, buffer: &tint, offset: 0, size: 16 }]).unwrap();
        let mut c = gpu.commands().unwrap();
        {
            let colors = [
                ColorAttachment { texture: &ms0, resolve: Some(&res0), clear: Some([0., 0., 0.5, 1.]), store: false },
                ColorAttachment { texture: &ms1, resolve: Some(&res1), clear: Some([0.25, 0., 0., 1.]), store: false },
            ];
            let mut p = c
                .render_pass_ex(&RenderPassDesc {
                    colors: &colors,
                    depth: Some(DepthAttachment { texture: &msd, clear: Some(1.0), store: false, clear_stencil: None, resolve: None }),
                    occlusion: Some(&occ),
                    timestamps: ts.as_ref().map(|t| (t, 0, 1)),
                })
                .unwrap();
            p.set_pipeline(&mrt);
            p.set_constants(&f32s(&[1., 1., 1., 1.]));
            p.set_group(0, &tint_group);
            p.set_scissor(0, 0, 32, 64);
            p.begin_occlusion(0);
            p.draw_indirect(&args, 0);
            p.end_occlusion();
            p.set_scissor(0, 0, 0, 0);
            p.begin_occlusion(1);
            p.draw(3, 1, 0, 0);
            p.end_occlusion();
        }
        c.copy_texture_to_buffer(&res0, &rb0, 0, ROW as u32);
        c.copy_texture_to_buffer(&res1, &rb1, 0, ROW as u32);
        c.resolve_queries(&occ, 0, 2, &qbuf, 0);
        if let Some(t) = &ts {
            c.resolve_queries(t, 0, 2, &qbuf, 256);
        }
        c.submit().unwrap();
    }
    pool.reset(); /* Gruppe ist schon zurückgegeben – der Compiler würde sonst widersprechen */
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&small, None, Some([0., 0., 0., 0.])).unwrap();
        p.set_pipeline(&solid);
        p.set_constants(&f32s(&[0., 1., 0., 1.]));
        p.set_index_buffer(&index, false, 0);
        p.draw_indexed_indirect(&args, 16);
    }
    c.copy_texture_to_buffer(&small, &rbi, 0, ROW as u32);
    c.submit().unwrap();

    let c0 = rb0.read(0, (ROW * 64) as u64).unwrap();
    let c1 = rb1.read(0, (ROW * 64) as u64).unwrap();
    let near = |px: &[u8], want: [i32; 4]| px.iter().zip(want).all(|(&a, b)| (a as i32 - b).abs() <= 1);
    let at = |v: &[u8], x: usize, y: usize| v[y * ROW + x * 4..y * ROW + x * 4 + 4].to_vec();
    assert!(near(&at(&c0, 8, 32), [255, 0, 128, 255]), "Schreibmaske R|A: {:?}", at(&c0, 8, 32));
    assert!(near(&at(&c0, 56, 32), [0, 0, 128, 255]), "außerhalb des Scissors");
    assert!(near(&at(&c1, 8, 32), [64, 128, 0, 255]), "additiv: {:?}", at(&c1, 8, 32));
    assert!(near(&at(&c1, 56, 32), [64, 0, 0, 255]));
    let ci = rbi.read(0, (ROW * 16) as u64).unwrap();
    assert!(near(&at(&ci, 8, 8), [0, 255, 0, 255]) && near(&at(&ci, 0, 0), [0, 255, 0, 255]), "Indirect, indexiert, im Uhrzeigersinn");
    let q = qbuf.read(0, 512).unwrap();
    let u64_at = |o: usize| u64::from_le_bytes(q[o..o + 8].try_into().unwrap());
    assert!(u64_at(0) > 0 && u64_at(8) == 0, "Occlusion {} {}", u64_at(0), u64_at(8));
    let ts_text = if ts.is_some() {
        assert!(u64_at(264) >= u64_at(256));
        format!("{:.1} µs", (u64_at(264) - u64_at(256)) as f64 * info.timestamp_period / 1000.0)
    } else {
        "nicht vorhanden".to_string()
    };

    /* Stencil: linke Hälfte (Scissor) schreibt 1 (REPLACE), zweiter Draw nur dort, wo Stencil == 1. */
    let ds = gpu.texture(16, 16, Format::Depth24Stencil8, rt).unwrap();
    let face = |compare, pass_op| StencilFace { compare, fail_op: StencilOp::Keep, depth_fail_op: StencilOp::Keep, pass_op };
    let st_write = gpu
        .render_pipeline(
            &sh,
            &RenderPipelineDesc {
                vertex_entry: "tri",
                fragment_entry: "solid",
                constants_size: 16,
                depth_format: Some(Format::Depth24Stencil8),
                depth_compare: Compare::Always,
                stencil: Some(StencilState { front: face(Compare::Always, StencilOp::Replace), back: face(Compare::Always, StencilOp::Replace), read_mask: 0, write_mask: 0 }),
                ..Default::default()
            },
        )
        .unwrap();
    let st_test = gpu
        .render_pipeline(
            &sh,
            &RenderPipelineDesc {
                vertex_entry: "tri",
                fragment_entry: "solid",
                constants_size: 16,
                depth_format: Some(Format::Depth24Stencil8),
                depth_compare: Compare::Always,
                depth_write: false,
                stencil: Some(StencilState { front: face(Compare::Equal, StencilOp::Keep), back: face(Compare::Equal, StencilOp::Keep), read_mask: 0, write_mask: 0 }),
                ..Default::default()
            },
        )
        .unwrap();
    let mut c = gpu.commands().unwrap();
    {
        let colors = [ColorAttachment { texture: &small, resolve: None, clear: Some([0., 0., 0., 1.]), store: true }];
        let mut p = c
            .render_pass_ex(&RenderPassDesc {
                colors: &colors,
                depth: Some(DepthAttachment { texture: &ds, clear: Some(1.0), store: true, clear_stencil: Some(0), resolve: None }),
                ..Default::default()
            })
            .unwrap();
        p.set_pipeline(&st_write);
        p.set_stencil_reference(1);
        p.set_scissor(0, 0, 8, 16);
        p.set_constants(&f32s(&[1., 0., 0., 1.]));
        p.draw(3, 1, 0, 0);
        p.set_scissor(0, 0, 16, 16);
        p.set_pipeline(&st_test);
        p.set_constants(&f32s(&[0., 0., 1., 1.]));
        p.draw(3, 1, 0, 0);
    }
    c.copy_texture_to_buffer(&small, &rbi, 0, ROW as u32);
    c.submit().unwrap();
    let cs = rbi.read(0, (ROW * 16) as u64).unwrap();
    assert!(near(&at(&cs, 4, 8), [0, 0, 255, 255]) && near(&at(&cs, 12, 8), [0, 0, 0, 255]), "Stencil: {:?} {:?}", at(&cs, 4, 8), at(&cs, 12, 8));

    /* Gemappter Puffer, Vergleichs-Sampler. */
    let mapped = if info.persistent_mapping {
        let hb = gpu.buffer(64, buffer_usage::HOST_VISIBLE | buffer_usage::COPY_SRC, None).unwrap();
        hb.write_mapped(4, &[1, 2, 3, 4]).unwrap();
        assert_eq!(hb.read_mapped(4, 4).unwrap(), [1, 2, 3, 4]);
        assert!(hb.write_mapped(62, &[0; 4]).is_err());
        "gemappt"
    } else {
        assert!(gpu.buffer(64, buffer_usage::HOST_VISIBLE, None).is_err());
        "ohne Mapping"
    };
    assert!(rb0.write_mapped(0, &[0; 4]).is_err()); /* nicht HOST_VISIBLE */
    let _cmp = gpu.sampler_ex(&SamplerDesc { linear: true, compare: Some(Compare::LessEqual), ..Default::default() }).unwrap();
    assert!(gpu.sampler_ex(&SamplerDesc { max_anisotropy: 8, ..Default::default() }).is_err()); /* braucht linear + Mip linear */
    println!("gpu: MRT, Schreibmaske, additiv, MSAA-Resolve, Scissor, Occlusion, Zeitstempel ({ts_text}), Indirect, Drehsinn, Gruppen-Pool, Stencil, Puffer {mapped}, Vergleichs-Sampler");
}

/// gfx.allocator: Heap mit Bereichen (schreiben, kopieren, freigeben, freigeben nach Seriennummer), Ring pro Frame.
fn allocator(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    let Some(heap) = gpu.heap(ctx, 4096, buffer_usage::STORAGE | buffer_usage::COPY_DST | buffer_usage::COPY_SRC, 0) else {
        println!("gpu: gfx.allocator nicht aktiv");
        return;
    };
    let heap = heap.unwrap();
    let a = heap.alloc(256, 256).unwrap();
    let b = heap.alloc(100, 4).unwrap();
    assert!(a.offset() % 256 == 0 && (b.offset() >= a.offset() + 256 || b.offset() + 100 <= a.offset()));
    a.write(&[7u8; 256]).unwrap();
    b.write(&[9u8; 100]).unwrap();
    assert!(a.write(&[0u8; 300]).is_err());
    let rb = gpu.buffer(512, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    let mut c = gpu.commands().unwrap();
    c.copy_buffer(a.buffer(), a.offset(), &rb, 0, 256);
    c.copy_buffer(b.buffer(), b.offset(), &rb, 256, 100);
    let serial = c.submit().unwrap();
    let got = rb.read(0, 356).unwrap();
    assert!(got[..256].iter().all(|&v| v == 7) && got[256..].iter().all(|&v| v == 9));
    let st = heap.stats();
    assert!(st.blocks == 1 && st.allocations == 2 && st.used >= 356, "{st:?}");
    heap.free(a);
    heap.free_after(b, serial + 1); /* noch nicht erreicht */
    let st = heap.stats();
    assert_eq!((st.allocations, st.pending_frees), (1, 1), "{st:?}");

    let ring = gpu.ring(ctx, 1024, buffer_usage::UNIFORM | buffer_usage::COPY_DST | buffer_usage::COPY_SRC).unwrap().unwrap();
    let r1 = ring.alloc(512, 256).unwrap();
    let _r2 = ring.alloc(512, 256).unwrap();
    assert_eq!(ring.alloc(256, 256).err().map(|e| e.code), Some(nhal::Code::Busy));
    r1.write(&[1u8; 16]).unwrap();
    let mut c = gpu.commands().unwrap();
    c.copy_buffer(r1.buffer(), r1.offset(), &rb, 0, 16);
    let s2 = c.submit().unwrap();
    ring.end_frame(s2);
    gpu.wait(s2, u64::MAX).unwrap();
    assert_eq!(rb.read(0, 16).unwrap(), [1u8; 16]);
    assert!(ring.alloc(256, 256).is_ok(), "nach end_frame und Abschluss wieder frei");
    println!("gpu: gfx.allocator – Heap (Ausrichtung, schreiben, kopieren, free, free_after, Statistik), Ring pro Frame");
}

/* Shader aus tests/features/mesh_test.c und raytracing_test.c. */
const M_MSL: &str = "#include <metal_stdlib>\nusing namespace metal;\nstruct Payload { float4 color; };\nstruct VOut { float4 pos [[position]]; };\nstruct POut { float4 color; };\nusing Mesh = metal::mesh<VOut, POut, 4, 2, topology::triangle>;\nconstant float2 kPos[4] = { float2(-1, -1), float2(0, -1), float2(0, 1), float2(-1, 1) };\nconstant ushort kIdx[6] = { 0, 1, 2, 0, 2, 3 };\n[[object]] void obj(object_data Payload& payload [[payload]], mesh_grid_properties grid,\n                    constant float4& color [[buffer(0)]], uint tid [[thread_index_in_threadgroup]]) {\n    if (tid == 0) { payload.color = color; grid.set_threadgroups_per_grid(uint3(1, 1, 1)); }\n}\n[[mesh]] void msh(Mesh m, const object_data Payload& payload [[payload]],\n                  uint tid [[thread_index_in_threadgroup]]) {\n    if (tid < 4) { VOut v; v.pos = float4(kPos[tid], 0.0, 1.0); m.set_vertex(tid, v); }\n    if (tid < 6) m.set_index(tid, kIdx[tid]);\n    if (tid < 2) { POut p; p.color = payload.color; m.set_primitive(tid, p); }\n    if (tid == 0) m.set_primitive_count(2);\n}\nstruct FIn { VOut v; POut p; };\nfragment float4 frag(FIn in [[stage_in]]) { return in.p.color; }\n";
const M_HLSL: &str = "struct Payload { float4 color; };\n#ifdef NHAL_ENTRY_obj\ncbuffer U : register(b0) { float4 color; };\ngroupshared Payload payload;\n[numthreads(NHAL_WORKGROUP_SIZE)] void obj(uint t : SV_GroupIndex) {\n    if (t == 0) payload.color = color;\n    DispatchMesh(1, 1, 1, payload);\n}\n#endif\n#ifdef NHAL_ENTRY_msh\nstruct VOut { float4 pos : SV_Position; };\nstruct POut { float4 color : COLOR0; };\nstatic const float2 kPos[4] = { float2(-1, -1), float2(0, -1), float2(0, 1), float2(-1, 1) };\n[outputtopology(\"triangle\")] [numthreads(NHAL_WORKGROUP_SIZE)]\nvoid msh(uint t : SV_GroupIndex, in payload Payload p, out vertices VOut v[4], out indices uint3 tri[2],\n         out primitives POut prim[2]) {\n    SetMeshOutputCounts(4, 2);\n    if (t < 4) v[t].pos = float4(kPos[t], 0.0, 1.0);\n    if (t < 2) { tri[t] = t == 0 ? uint3(0, 1, 2) : uint3(0, 2, 3); prim[t].color = p.color; }\n}\n#endif\n#ifdef NHAL_ENTRY_frag\nfloat4 frag(float4 pos : SV_Position, float4 color : COLOR0) : SV_Target { return color; }\n#endif\n";
const M_GLSL: &str = "#ifdef NHAL_STAGE_FRAGMENT\n#extension GL_EXT_mesh_shader : require\n#endif\nstruct Payload { vec4 color; };\n#ifdef NHAL_ENTRY_obj\nlayout(set = 0, binding = 0) uniform U { vec4 color; } u;\ntaskPayloadSharedEXT Payload payload;\nvoid obj() { if (gl_LocalInvocationIndex == 0u) payload.color = u.color; EmitMeshTasksEXT(1u, 1u, 1u); }\n#endif\n#ifdef NHAL_ENTRY_msh\nlayout(max_vertices = 4, max_primitives = 2, triangles) out;\ntaskPayloadSharedEXT Payload payload;\nlayout(location = 0) perprimitiveEXT out vec4 pcolor[];\nconst vec2 kPos[4] = vec2[](vec2(-1.0, -1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(-1.0, 1.0));\nvoid msh() {\n    uint t = gl_LocalInvocationIndex;\n    SetMeshOutputsEXT(4u, 2u);\n    if (t < 4u) gl_MeshVerticesEXT[t].gl_Position = vec4(kPos[t], 0.0, 1.0);\n    if (t < 2u) {\n        gl_PrimitiveTriangleIndicesEXT[t] = t == 0u ? uvec3(0u, 1u, 2u) : uvec3(0u, 2u, 3u);\n        pcolor[t] = payload.color;\n    }\n}\n#endif\n#ifdef NHAL_ENTRY_frag\nlayout(location = 0) perprimitiveEXT in vec4 pcolor;\nlayout(location = 0) out vec4 o;\nvoid frag() { o = pcolor; }\n#endif\n";
const RT_MSL: &str = "#include <metal_stdlib>\nusing namespace metal;\nusing namespace raytracing;\nkernel void trace(instance_acceleration_structure as [[buffer(0)]], device uint* out [[buffer(1)]],\n                  uint2 id [[thread_position_in_grid]]) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id) + 0.5) / 16.0 - 1.0;\n    ray r(float3(p.x, -p.y, 1.0), float3(0.0, 0.0, -1.0), 0.0, 10.0);\n    intersector<triangle_data, instancing> isect;\n    intersection_result<triangle_data, instancing> res = isect.intersect(r, as);\n    out[id.y * 32 + id.x] = res.type == intersection_type::triangle ?\n        (res.instance_id + 1) | ((res.user_instance_id + 1) << 8) : 0;\n}\nkernel void trace_aabb(instance_acceleration_structure as [[buffer(0)]], device uint* out [[buffer(1)]],\n                       uint2 id [[thread_position_in_grid]]) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id) + 0.5) / 16.0 - 1.0;\n    ray r(float3(p.x, -p.y, 1.0), float3(0.0, 0.0, -1.0), 0.0, 10.0);\n    intersection_query<instancing> q(r, as);\n    while (q.next()) {\n        if (q.get_candidate_intersection_type() != intersection_type::bounding_box) continue;\n        float3 o = q.get_candidate_ray_origin(), d = q.get_candidate_ray_direction();\n        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n        if (disc < 0.0) continue;\n        float t = (-b - sqrt(disc)) / a;\n        if (t >= 0.0) q.commit_bounding_box_intersection(t);\n    }\n    out[id.y * 32 + id.x] = q.get_committed_intersection_type() == intersection_type::bounding_box ?\n        (q.get_committed_instance_id() + 1) | ((q.get_committed_user_instance_id() + 1) << 8) : 0;\n}\n";
const RT_HLSL: &str = "RaytracingAccelerationStructure as : register(t0);\nRWStructuredBuffer<uint> outv : register(u1);\n[numthreads(NHAL_WORKGROUP_SIZE)] void trace(uint3 id : SV_DispatchThreadID) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;\n    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;\n    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;\n    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);\n    q.Proceed();\n    uint res = 0;\n    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)\n        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);\n    outv[id.y * 32 + id.x] = res;\n}\n[numthreads(NHAL_WORKGROUP_SIZE)] void trace_aabb(uint3 id : SV_DispatchThreadID) {\n    if (id.x >= 32 || id.y >= 32) return;\n    float2 p = (float2(id.xy) + 0.5) / 16.0 - 1.0;\n    RayDesc r; r.Origin = float3(p.x, -p.y, 1.0); r.Direction = float3(0.0, 0.0, -1.0); r.TMin = 0.0; r.TMax = 10.0;\n    RayQuery<RAY_FLAG_NONE> q;\n    q.TraceRayInline(as, RAY_FLAG_NONE, 0xFF, r);\n    while (q.Proceed()) {\n        if (q.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE) continue;\n        float3 o = q.CandidateObjectRayOrigin(), d = q.CandidateObjectRayDirection();\n        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n        if (disc < 0.0) continue;\n        float t = (-b - sqrt(disc)) / a;\n        if (t >= q.RayTMin() && t <= q.CommittedRayT()) q.CommitProceduralPrimitiveHit(t);\n    }\n    uint res = 0;\n    if (q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT)\n        res = (q.CommittedInstanceIndex() + 1) | ((q.CommittedInstanceID() + 1) << 8);\n    outv[id.y * 32 + id.x] = res;\n}\n";
const RT_GLSL: &str = "#extension GL_EXT_ray_query : require\nlayout(set = 0, binding = 0) uniform accelerationStructureEXT as;\nlayout(set = 0, binding = 1) buffer O { uint outv[]; };\nvoid trace() {\n    uvec2 id = gl_GlobalInvocationID.xy;\n    if (id.x >= 32u || id.y >= 32u) return;\n    vec2 p = (vec2(id) + 0.5) / 16.0 - 1.0;\n    rayQueryEXT rq;\n    rayQueryInitializeEXT(rq, as, gl_RayFlagsOpaqueEXT, 0xFFu, vec3(p.x, -p.y, 1.0), 0.0, vec3(0.0, 0.0, -1.0), 10.0);\n    while (rayQueryProceedEXT(rq)) {}\n    uint r = 0u;\n    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionTriangleEXT)\n        r = (uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)) + 1u) |\n            ((uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true)) + 1u) << 8);\n    outv[id.y * 32u + id.x] = r;\n}\nvoid trace_aabb() {\n    uvec2 id = gl_GlobalInvocationID.xy;\n    if (id.x >= 32u || id.y >= 32u) return;\n    vec2 p = (vec2(id) + 0.5) / 16.0 - 1.0;\n    rayQueryEXT rq;\n    rayQueryInitializeEXT(rq, as, gl_RayFlagsNoneEXT, 0xFFu, vec3(p.x, -p.y, 1.0), 0.0, vec3(0.0, 0.0, -1.0), 10.0);\n    while (rayQueryProceedEXT(rq)) {\n        if (rayQueryGetIntersectionTypeEXT(rq, false) != gl_RayQueryCandidateIntersectionAABBEXT) continue;\n        vec3 o = rayQueryGetIntersectionObjectRayOriginEXT(rq, false);\n        vec3 d = rayQueryGetIntersectionObjectRayDirectionEXT(rq, false);\n        float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.09, disc = b * b - a * c;\n        if (disc < 0.0) continue;\n        float t = (-b - sqrt(disc)) / a;\n        if (t >= 0.0) rayQueryGenerateIntersectionEXT(rq, t);\n    }\n    uint r = 0u;\n    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionGeneratedEXT)\n        r = (uint(rayQueryGetIntersectionInstanceIdEXT(rq, true)) + 1u) |\n            ((uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true)) + 1u) << 8);\n    outv[id.y * 32u + id.x] = r;\n}\n";

fn feature_reason(ctx: &Context, name: &str) -> String {
    ctx.query(name).and_then(|i| i.reason).unwrap_or_else(|| "nicht verfügbar".to_string())
}

/// gfx.mesh_shader: Object → Mesh → Fragment, Rechteck aus zwei Dreiecken in der linken Hälfte.
fn mesh(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    let Some(m) = gpu.mesh(ctx) else {
        println!("gpu: keine Mesh-Shader – {}", feature_reason(ctx, "gfx.mesh_shader"));
        return;
    };
    let sh = gpu.shader(&ShaderSource { msl: Some(M_MSL.into()), hlsl: Some(M_HLSL.into()), glsl: Some(M_GLSL.into()), wgsl: None, spirv: None }).unwrap();
    let desc = MeshPipelineDesc {
        object_entry: Some("obj"),
        mesh_entry: "msh",
        fragment_entry: "frag",
        bindings: &[(0, BindingKind::UniformBuffer, nhal::stage::OBJECT)],
        cull: Cull::Back,
        mesh_threads: [6, 1, 1],
        payload_bytes: 16,
        ..Default::default()
    };
    let pipe = m.pipeline(&sh, &desc).unwrap();
    assert_eq!(m.pipeline(&sh, &MeshPipelineDesc { mesh_threads: [0, 1, 1], ..desc }).err().map(|e| e.code), Some(nhal::Code::InvalidArgument));
    let target = gpu.texture(64, 64, Format::Rgba8Unorm, texture_usage::RENDER_TARGET | texture_usage::COPY_SRC).unwrap();
    let mut green = vec![0f32; 64];
    green[1] = 1.0;
    green[3] = 1.0;
    let uniform = gpu.buffer_f32(&green, buffer_usage::UNIFORM).unwrap();
    let rb = gpu.buffer(256 * 64, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap();
    {
        let mut c = gpu.commands().unwrap();
        {
            let mut p = c.render_pass(&target, None, Some([0., 0., 0., 1.])).unwrap();
            p.set_pipeline(&pipe);
            p.set_buffer(0, &uniform, 0, 16);
            p.draw(3, 1, 0, 0); /* Mesh-Pipeline mit normalem Draw */
        }
        assert_eq!(c.submit().err().map(|e| e.code), Some(nhal::Code::InvalidArgument));
    }
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.render_pass(&target, None, Some([0., 0., 0., 1.])).unwrap();
        p.set_pipeline(&pipe);
        p.set_buffer(0, &uniform, 0, 16);
        m.draw(&mut p, 1, 1, 1);
    }
    c.copy_texture_to_buffer(&target, &rb, 0, 256);
    c.submit().unwrap();
    let px = rb.read(0, 256 * 64).unwrap();
    let at = |x: usize, y: usize| &px[y * 256 + x * 4..y * 256 + x * 4 + 4];
    assert_eq!(at(8, 32), [0, 255, 0, 255]);
    assert_eq!(at(56, 32), [0, 0, 0, 255]);
    println!("gpu: gfx.mesh_shader – Object → Mesh → Fragment, Draw ohne Mesh-Weg abgelehnt");
}

/// gfx.raytracing: zwei Instanzen eines Dreiecks, Ray Queries im Compute-Shader, eigene IDs, Refit.
fn raytracing(ctx: &Context, gpu: &nhal::Gpu<'_>) {
    let Some(r) = gpu.raytracing(ctx) else {
        println!("gpu: kein Raytracing – {}", feature_reason(ctx, "gfx.raytracing"));
        return;
    };
    let info = gpu.info();
    if info.backend == "vulkan" && info.device_name.contains("llvmpipe") {
        println!("gpu: Raytracing auf lavapipe übersprungen (Treiberfehler beim BLAS-Bau, wie im C-Test)");
        return;
    }
    const S: usize = 32;
    let mut tri = [-0.4f32, -0.4, 0.0, 0.4, -0.4, 0.0, 0.0, 0.4, 0.0];
    let verts = gpu.buffer_f32(&tri, buffer_usage::VERTEX | buffer_usage::COPY_DST).unwrap();
    let out = gpu.buffer((S * S * 4) as u64, buffer_usage::STORAGE | buffer_usage::COPY_SRC, None).unwrap();
    let geo = BlasGeometry::Triangles { vertices: &verts, vertex_offset: 0, vertex_stride: 12, vertex_count: 3, indices: None, triangle_count: 1 };
    let bad = BlasGeometry::Triangles { vertices: &out, vertex_offset: 0, vertex_stride: 12, vertex_count: 3, indices: None, triangle_count: 1 };
    assert!(r.blas(&bad, true, false).is_err(), "Usage VERTEX fehlt");
    assert!(r.tlas(70000, false).is_err());
    let blas = r.blas(&geo, true, true).unwrap();
    let tlas = r.tlas(4, true).unwrap();
    let sh = gpu.shader(&ShaderSource { msl: Some(RT_MSL.into()), hlsl: Some(RT_HLSL.into()), glsl: Some(RT_GLSL.into()), wgsl: None, spirv: None }).unwrap();
    let pipe = gpu.compute_pipeline(&sh, "trace", &[(0, BindingKind::AccelerationStructure), (1, BindingKind::StorageBuffer)], 0, [8, 8, 1]).unwrap();
    let place = |x: f32| {
        let mut t = Instance::IDENTITY;
        t[3] = x;
        t
    };
    let hit = |index: u32, id: u32| (index + 1) | ((id + 1) << 8);
    let at = |v: &[u32], x: usize, y: usize| v[y * S + x];

    /* TLAS vor der BLAS: Fehler beim Submit. */
    {
        let mut c = gpu.commands().unwrap();
        r.build_tlas(&mut c, &tlas, &[Instance { blas: &blas, transform: place(-0.5), mask: 0 }]);
        assert!(c.submit().is_err());
    }
    let mut c = gpu.commands().unwrap();
    r.build_blas(&mut c, &blas);
    r.build_tlas(&mut c, &tlas, &[Instance { blas: &blas, transform: place(-0.5), mask: 0 }, Instance { blas: &blas, transform: place(0.5), mask: 0 }]);
    let v = trace(&r, c, &pipe, &tlas, &out);
    assert!(at(&v, 8, 19) == hit(0, 0) && at(&v, 23, 19) == hit(1, 1) && at(&v, 0, 0) == 0, "{} {}", at(&v, 8, 19), at(&v, 23, 19));
    let left = v.iter().filter(|&&x| x == hit(0, 0)).count();
    let right = v.iter().filter(|&&x| x == hit(1, 1)).count();
    assert!(left > 0 && left == right);
    let ids = [7u32, 9];
    let mut c = gpu.commands().unwrap();
    r.build_tlas_ex(&mut c, &tlas, &[Instance { blas: &blas, transform: place(-0.5), mask: 0 }, Instance { blas: &blas, transform: place(0.5), mask: 0 }], Some(&ids), false).unwrap();
    let v = trace(&r, c, &pipe, &tlas, &out);
    assert!(at(&v, 8, 19) == hit(0, 7) && at(&v, 23, 19) == hit(1, 9), "eigene IDs");
    let swapped = [Instance { blas: &blas, transform: place(0.5), mask: 0 }, Instance { blas: &blas, transform: place(-0.5), mask: 0 }];
    let mut c = gpu.commands().unwrap();
    r.build_tlas_ex(&mut c, &tlas, &swapped, Some(&ids), true).unwrap();
    let v = trace(&r, c, &pipe, &tlas, &out);
    assert!(at(&v, 8, 19) == hit(1, 9) && at(&v, 23, 19) == hit(0, 7), "TLAS-Refit tauscht");
    for k in (1..9).step_by(3) {
        tri[k] += 0.6;
    }
    verts.write(0, &f32s(&tri)).unwrap();
    let mut c = gpu.commands().unwrap();
    r.refit_blas(&mut c, &blas).unwrap();
    r.build_tlas_ex(&mut c, &tlas, &swapped, Some(&ids), true).unwrap();
    let v = trace(&r, c, &pipe, &tlas, &out);
    assert!(at(&v, 8, 19) == 0 && at(&v, 8, 7) == hit(1, 9) && at(&v, 23, 7) == hit(0, 7), "BLAS-Refit verschiebt");
    println!("gpu: gfx.raytracing – BLAS, TLAS, Ray Queries (links {left}, rechts {right} Pixel), eigene IDs, TLAS- und BLAS-Refit");
}

/// Schießt Strahlen in die TLAS (32×32) und liest das Bild zurück.
fn trace<'r>(r: &nhal::GpuRaytracing<'_>, mut c: nhal::Commands<'r>, pipe: &'r nhal::Pipeline<'_>, tlas: &'r nhal::Accel<'_>, out: &'r nhal::Buffer<'_>) -> Vec<u32> {
    {
        let mut p = c.compute_pass().unwrap();
        p.set_pipeline(pipe);
        r.set_tlas(&mut p, 0, tlas);
        p.set_buffer(1, out, 0, 0);
        p.dispatch(4, 4, 1);
    }
    c.submit().unwrap();
    out.read(0, 32 * 32 * 4).unwrap().chunks(4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).collect()
}

/// Slang-Ausgaben aus `./nhal shader --files-out` (tests/features/slang/files) über `ShaderSource::from_files`.
fn slang_files(gpu: &nhal::Gpu<'_>) {
    let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/features/slang/files");
    assert!(ShaderSource::from_files(&dir, "fehlt").is_err());
    let sh = gpu.shader(&ShaderSource::from_files(&dir, "scale").unwrap()).unwrap();
    let dl = gpu.group_layout(&[(1, BindingKind::StorageBuffer, 4)]).unwrap();
    let pipe = gpu.compute_pipeline_with_groups(&sh, "scale", &[(0, BindingKind::ReadStorageBuffer)], [None, Some(&dl), None], 16, [64, 1, 1]).unwrap();
    const N: usize = 256;
    let data = gpu.buffer_f32(&(0..N).map(|i| i as f32).collect::<Vec<_>>(), buffer_usage::STORAGE | buffer_usage::COPY_SRC).unwrap();
    let add = gpu.buffer_f32(&(0..N).map(|i| 0.5 * i as f32).collect::<Vec<_>>(), buffer_usage::STORAGE).unwrap();
    let g = gpu.group(&dl, &[GroupEntry::Buffer { slot: 1, buffer: &data, offset: 0, size: 0 }]).unwrap();
    let rs = gpu.shader(&ShaderSource::from_files(&dir, "render").unwrap()).unwrap();
    let tl = gpu.group_layout(&[(0, BindingKind::UniformBuffer, 2)]).unwrap();
    let mut tv = vec![0f32; 64];
    tv[1] = 0.5;
    tv[3] = 1.0;
    let tint = gpu.buffer_f32(&tv, buffer_usage::UNIFORM).unwrap();
    let tg = gpu.group(&tl, &[GroupEntry::Buffer { slot: 0, buffer: &tint, offset: 0, size: 16 }]).unwrap();
    let rgba = ColorTarget { format: Format::Rgba8Unorm, blend: Blend::None, write_mask: 0 };
    let mrt = gpu
        .render_pipeline(&rs, &RenderPipelineDesc { vertex_entry: "tri", fragment_entry: "mrt", groups: [Some(&tl), None, None], constants_size: 16, colors: &[rgba, rgba], ..Default::default() })
        .unwrap();
    let rt = texture_usage::RENDER_TARGET | texture_usage::COPY_SRC;
    let (t0, t1) = (gpu.texture(16, 16, Format::Rgba8Unorm, rt).unwrap(), gpu.texture(16, 16, Format::Rgba8Unorm, rt).unwrap());
    let (b0, b1) = (
        gpu.buffer(256 * 16, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap(),
        gpu.buffer(256 * 16, buffer_usage::COPY_DST | buffer_usage::COPY_SRC, None).unwrap(),
    );
    let mut c = gpu.commands().unwrap();
    {
        let mut p = c.compute_pass().unwrap();
        p.set_pipeline(&pipe);
        p.set_constants(&f32s(&[3.0, 0., 0., 0.]));
        p.set_buffer(0, &add, 0, 0);
        p.set_group(1, &g);
        p.dispatch((N / 64) as u32, 1, 1);
    }
    {
        let colors = [
            ColorAttachment { texture: &t0, resolve: None, clear: Some([0., 0., 0., 1.]), store: true },
            ColorAttachment { texture: &t1, resolve: None, clear: Some([0., 0., 0., 1.]), store: true },
        ];
        let mut p = c.render_pass_ex(&RenderPassDesc { colors: &colors, ..Default::default() }).unwrap();
        p.set_pipeline(&mrt);
        p.set_constants(&f32s(&[1., 1., 1., 1.]));
        p.set_group(0, &tg);
        p.draw(3, 1, 0, 0);
    }
    c.copy_texture_to_buffer(&t0, &b0, 0, 256);
    c.copy_texture_to_buffer(&t1, &b1, 0, 256);
    c.submit().unwrap();
    let out = data.read_f32().unwrap();
    assert!(out.iter().enumerate().all(|(i, &v)| v == 3.5 * i as f32), "{:?}", &out[..4]);
    let px = |b: &nhal::Buffer<'_>| b.read(0, 256 * 16).unwrap()[8 * 256 + 32..8 * 256 + 36].to_vec();
    assert_eq!(px(&b0), [255, 255, 255, 255]);
    let p1 = px(&b1);
    assert!(p1[0] == 0 && (p1[1] as i32 - 128).abs() <= 1 && p1[2] == 0 && p1[3] == 255, "{p1:?}");
    println!("gpu: Slang-Dateien (ShaderSource::from_files) – Compute und Render mit zwei Farbzielen richtig");
}
