# Shader mit Slang

NHAL nimmt Shader als Slang-Quelltext und übersetzt sie **beim Bauen** für
alle Backends. Zur Laufzeit gibt es keinen Shader-Compiler; das Programm
bekommt fertige Fassungen für Metal (MSL), D3D12 (HLSL), Vulkan (SPIR-V) und
WebGPU (WGSL).

## Werkzeug

```sh
./nhal shader --header-out gen shaders/szene.slang      # C-Header gen/nhal_shader_szene.h
./nhal shader --files-out assets shaders/szene.slang    # szene.metal/.hlsl/.spv/.wgsl
./nhal shader --targets msl,spirv shaders/szene.slang   # nur einzelne Ziele
```

`slangc` kommt aus `--slangc`, der Umgebungsvariable `NHAL_SLANGC` oder dem
`PATH` (Releases unter github.com/shader-slang/slang). Einstiegspunkte,
Stufen und Workgroup-Größen liest das Werkzeug aus der Slang-Reflexion
(`[shader("…")]`, `[numthreads]`).

Ziele, die ein Shader nicht unterstützt, fehlen in der Ausgabe. Mesh-Shader
und Raytracing gibt es zum Beispiel nicht für WebGPU. Das Backend meldet dann
beim Anlegen `NHAL_ERR_UNSUPPORTED`.

## Im Programm (C)

```c
#include "gen/nhal_shader_szene.h"

nhal_gfx_shader_desc d = nhal_shader_szene();
G->shader_create(&d, &shader);
/* Einstiegspunkte: nhal_shader_szene_entries[i].name, .stage, .threads */

/* Bindungen aus der Reflexion: group 0 = Slot-Bindungen der Pipeline,
 * 1–2 = Gruppen-Layouts; desc passt direkt in nhal_gfx_binding_desc. */
for (uint32_t i = 0; i < NHAL_SHADER_SZENE_BINDING_COUNT; ++i) {
    const nhal_shader_binding* b = &nhal_shader_szene_bindings[i];
    /* b->group, b->desc, b->name */
}
pipeline_desc.constants_size = NHAL_SHADER_SZENE_CONSTANTS_SIZE;
```

Die Stufen der Bindungen hängen vom Modul ab. Enthält es nur
Compute-Einstiegspunkte, steht dort `COMPUTE`; sonst stehen alle Render- bzw.
Mesh-Stufen des Moduls darin. Vergleichs-Sampler (`SamplerComparisonState`)
und Tiefentexturen (`NHAL_DEPTH_TEXTURE`) erkennt das Werkzeug an der
Deklaration. Bei Storage-Texturen muss das Programm `storage_format` selbst
setzen.

## In Rust und C#

Mit `--files-out` entstehen Einzeldateien, die die Bindings laden:

```rust
let shader = gpu.shader(&nhal::ShaderSource::from_files("assets", "szene")?)?;
```

```csharp
using var shader = gpu.CreateShader(ShaderSource.FromFiles("assets", "szene"));
```

Fehlende Dateien bleiben leer, zum Beispiel WGSL bei Mesh-Shadern. In einem
`build.rs` oder MSBuild-Schritt genügt der Aufruf von `./nhal shader`.

## Im Shader

```slang
#include "nhal.slangh"

struct Konstanten { float4 farbe; };
NHAL_CONSTANTS(Konstanten, k);                            // Push-Konstanten
NHAL_RESOURCE(StructuredBuffer<float>, eingabe, t, 0, 0); // Slot 0, Gruppe 0
NHAL_RESOURCE(RWStructuredBuffer<float>, daten, u, 1, 1); // Slot 1, Gruppe 1

[shader("compute")]
[numthreads(64, 1, 1)]
void haupt(uint3 id : SV_DispatchThreadID) { daten[id.x] = eingabe[id.x] * k.farbe.x; }
```

Die Registerklasse ist `b` für Uniform, `t` für Lesen, Texturen und TLAS,
`u` für Schreiben und `s` für Sampler. Slots sind über alle Gruppen und
Arten eindeutig, wie in `gfx/device.h` beschrieben: Puffer und TLAS 0..25,
Sampler 0..15, Texturen 0..31. `./nhal shader` meldet doppelte Slots.

Zeiger (`gfx.buffer_address`) übersetzt Slang nur für Metal und SPIR-V,
ohne Fehler aber falsch für HLSL und WGSL. Solche Shader beginnen deshalb
mit `// nhal: targets msl spirv`; `./nhal shader` erzeugt dann nur diese
Ziele. 64-Bit-Min/Max (`gfx.atomics64`) laufen über `nhal_atomic_max_u64`
und `nhal_atomic_min_u64` aus `nhal.slangh`, weil Slang für Metal sonst eine
Form erzeugt, die Metal nicht übersetzt.

Regeln für Shader, die überall laufen:

- Mesh-Ausgaben (`vertices`, `primitives`) nur als ganze Struktur zuweisen.
- Keine Pufferlänge per `GetDimensions`, weil Metal sie nicht kennt. Die
  Größe als Konstante übergeben.
- `[numthreads]` muss zur `workgroup_size` der Pipeline passen; der Header
  liefert sie in `nhal_shader_<name>_entries`.

Beispiele stehen in `tests/features/slang/`; der Test `slang` führt sie auf
jedem Backend aus.
