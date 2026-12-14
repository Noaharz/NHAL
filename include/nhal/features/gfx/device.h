/*
 * gfx.device, Version 2: GPU-Gerät, Ressourcen, Pipelines, Befehlslisten.
 *
 * Ein Gerät pro Kontext. Das Modell folgt den modernen APIs (Metal, WebGPU,
 * Vulkan, D3D12): Ressourcen und Pipelines werden vorab angelegt, Arbeit wird
 * in Befehlslisten aufgezeichnet und mit commands_submit() an die GPU gegeben.
 *
 * Neu in Version 2: Bindungsgruppen mit Layouts, Push-Konstanten, Fortschritt
 * über Seriennummern (Frames in Flight), mehrere Farbziele (MRT), MSAA,
 * Scissor, Indirect-Draws und -Dispatches, Occlusion- und Zeitstempel-Abfragen,
 * mehr Pipeline-Zustand (Tiefenvergleich, Blend-Arten, Schreibmasken,
 * Drehsinn der Vorderseite).
 *
 * Bereitschaft:
 *   Auf manchen Plattformen kommt das Gerät asynchron (Web). Nach nhal_init()
 *   pro Frame poll() rufen und ready() prüfen: NHAL_OK = bereit,
 *   NHAL_ERR_BUSY = noch nicht, alles andere = kein Gerät (mit Grund).
 *   Vor der Bereitschaft liefern alle create-Funktionen NHAL_ERR_BUSY.
 *
 * Shader:
 *   Ein Shader-Modul trägt Quelltexte für mehrere Sprachen (MSL, WGSL, GLSL).
 *   Das Backend nimmt seine; fehlt sie, kommt NHAL_ERR_UNSUPPORTED mit Grund.
 *   info().shader_language sagt, welche Sprache das Backend braucht.
 *   GLSL (Vulkan) ist ein Modul mit mehreren Einstiegspunkten wie MSL/WGSL:
 *   ohne #version; NHAL stellt "#version 460" und je Stufe
 *   "#define NHAL_STAGE_VERTEX" (FRAGMENT, COMPUTE) voran und hängt
 *   "void main() { <entry>(); }" an, außerdem "#define NHAL_ENTRY_<entry>".
 *   Ein- und Ausgaben einer Stufe bzw. eines Einstiegspunkts stehen in
 *   #ifdef NHAL_STAGE_… / NHAL_ENTRY_…. Compute: local_size setzt NHAL aus
 *   workgroup_size.
 *   Fehler fallen erst beim Anlegen der Pipeline auf (glslang).
 *   Statt GLSL geht auch fertiges SPIR-V (spirv, Einstiegspunkte nach Namen).
 *   MSL (Metal): Enthält der Quelltext "NHAL_ENTRY_", übersetzt NHAL ihn je
 *   Einstiegspunkt mit "#define NHAL_ENTRY_<entry> 1" (wie bei GLSL/HLSL),
 *   sonst einmal als ganze Bibliothek.
 *   HLSL (D3D12, Shader-Modell 5.1) ist ebenfalls ein Modul mit mehreren
 *   Einstiegspunkten: NHAL setzt dieselben Makros NHAL_STAGE_… und
 *   NHAL_ENTRY_<entry>, für Compute zusätzlich NHAL_WORKGROUP_SIZE für
 *   [numthreads(NHAL_WORKGROUP_SIZE)]. Vertex-Attribut location n hat die
 *   Semantik TEXCOORD<n>. Unterschied: SV_InstanceID zählt ab 0, auch mit
 *   first_instance.
 *
 * Bindungen (gleich auf allen Plattformen):
 *   Jede Ressource hat eine Slot-Nummer 0..NHAL_GFX_MAX_BINDINGS-1 (0..31),
 *   die in einer Pipeline nur einmal vorkommt – über alle Gruppen und Arten
 *   hinweg (WGSL und Vulkan verlangen das). Je Art gilt ein engerer Bereich,
 *   weil Metal getrennte, kleinere Tabellen hat:
 *     Puffer und TLAS: 0..NHAL_GFX_MAX_BUFFER_SLOTS-1 (0..25; Metal braucht
 *       26..29 für Vertex-Puffer und 30 für die Push-Konstanten)
 *     Sampler:         0..NHAL_GFX_MAX_SAMPLER_SLOTS-1 (0..15)
 *     Texturen:        0..31
 *   Wie viele Ressourcen einer Art eine Stufe höchstens nutzen darf, sagt
 *   info() (max_*_per_stage); WebGPU kann je nach Adapter weniger.
 *     WGSL: @group(G) @binding(SLOT)
 *     MSL:  [[buffer(SLOT)]], [[texture(SLOT)]], [[sampler(SLOT)]]
 *     GLSL: layout(set = G, binding = SLOT); Texturen als texture2D, Sampler
 *           getrennt als sampler, Storage-Texturen als image2D mit Format
 *     HLSL: register(b|t|u|s SLOT, spaceG) – b Uniform, t Lesen/Textur,
 *           u Schreiben, s Sampler; Puffer als (RW)StructuredBuffer oder
 *           (RW)ByteAddressBuffer, nicht als typisierter Buffer<…>
 *   Zwei Wege, die sich kombinieren lassen:
 *   - Slot-Bindungen (bindings in der Pipeline, pass_set_buffer/_texture/
 *     _sampler) bilden Gruppe 0. Bequem für wenige, oft wechselnde Ressourcen.
 *   - Gruppen (groups[g] in der Pipeline, pass_set_group): vorab angelegte,
 *     unveränderliche Sätze von Ressourcen. Günstig für Material- und
 *     Szenendaten. Nutzt eine Pipeline Slot-Bindungen, bleibt groups[0] leer.
 *   Gruppen sind austauschbar, wenn ihre Layouts dieselben Einträge haben.
 *   Vertex-Puffer i liegen in MSL auf [[buffer(26 + i)]] (NHAL_GFX_MSL_VERTEX_BUFFER_BASE).
 *
 * Push-Konstanten:
 *   Bis NHAL_GFX_MAX_CONSTANTS Bytes pro Draw, gesetzt mit pass_set_constants.
 *     WGSL: @group(3) @binding(0) var<uniform> c: Constants;
 *     MSL:  constant Constants& c [[buffer(30)]]
 *     GLSL: layout(push_constant) uniform Constants { … } c;  (Vulkan: echte Push-Konstanten)
 *     HLSL: cbuffer Constants : register(b0, space3) { … };
 *   Metal überträgt sie direkt (setBytes). WebGPU hat keine Push-Konstanten:
 *   NHAL schreibt sie in einen Uniform-Ring und bindet sie mit dynamischem
 *   Offset in Gruppe 3. Deshalb gilt überall: höchstens drei eigene Gruppen,
 *   WGSL-Layoutregeln für Uniforms (vec3 auf 16 Bytes ausgerichtet).
 *
 * Ausrichtung (gleich auf allen Plattformen, wegen WebGPU):
 *   Größen und Offsets bei buffer_write, buffer_read, copy_buffer: Vielfache von 4.
 *   Offset einer Uniform- oder Storage-Bindung: Vielfaches von 256.
 *   bytes_per_row bei copy_texture_to_buffer: Vielfaches von 256.
 *   Ziel-Offset bei commands_resolve_queries: Vielfaches von 256.
 *
 * Reihenfolge und Fortschritt:
 *   buffer_write und texture_write wirken vor allen danach abgeschickten
 *   Befehlslisten. Befehlslisten laufen in der Reihenfolge von submit().
 *   Jedes erfolgreiche commands_submit() bekommt eine Seriennummer (1, 2, 3 …).
 *   completed() sagt, bis zu welcher Nummer die GPU fertig ist; wait() wartet
 *   darauf. Frames in Flight: pro Frame die Nummer merken und vor dem
 *   Überschreiben der Ressourcen von Frame N-k auf dessen Nummer warten.
 *   Unterschied: Im Browser kann wait() nicht blockieren
 *   (info().blocking_wait = false); dort completed() pro Frame prüfen.
 *
 * Barrieren:
 *   NHAL setzt sie selbst: zwischen Passes und Kopien und nach jedem Dispatch.
 *   Innerhalb eines Passes darf eine Ressource nicht zugleich geschrieben und
 *   anderswo gelesen werden. Ein Compute-Pass mit manual_barriers lässt die
 *   Barriere nach jedem Dispatch weg; dann stehen sie dort, wo pass_barrier()
 *   gerufen wird (Dispatches ohne Barriere dazwischen dürfen gleichzeitig
 *   laufen). WebGPU ordnet Dispatches immer selbst; dort ist pass_barrier()
 *   ohne Wirkung.
 *
 * Mip-Stufen, Array-Layer, Cubemaps und Views:
 *   texture_desc.mip_levels (bis 1 + log2 der größten Kante), array_layers
 *   (bis 256) und dimension (2D, 2D_ARRAY, CUBE mit 6 Layern) legen den
 *   Aufbau fest. texture_write() schreibt Stufe 0 von Layer 0,
 *   texture_write_level() eine beliebige Stufe eines Layers.
 *   commands_generate_mipmaps() füllt die übrigen Stufen aus Stufe 0.
 *   texture_view_create() zeigt auf einen Ausschnitt (Stufen, Layer), mit
 *   anderer Dimension (z. B. Cube über 6 Layer) oder als sRGB-/UNORM-
 *   Gegenstück des Formats. Eine View ist ein nhal_gfx_texture und geht überall,
 *   wo eine Textur geht: als Bindung, als Render- oder Tiefenziel (dann genau
 *   eine Stufe und ein Layer) und als Quelle von copy_texture_to_buffer (dann
 *   ebenso). Views mit texture_destroy() freigeben, bevor die Textur geht.
 *   Im Shader passt der Typ zur Dimension der Bindung (binding.dimension):
 *     WGSL texture_2d / texture_2d_array / texture_cube, MSL texture2d /
 *     texture2d_array / texturecube, GLSL texture2D / texture2DArray /
 *     textureCube, HLSL Texture2D / Texture2DArray / TextureCube.
 *
 * Tiefe und Stencil:
 *   Formate DEPTH16_UNORM, DEPTH32_FLOAT und DEPTH24_STENCIL8 (mindestens 24
 *   Bit Tiefe und 8 Bit Stencil; Metal nimmt 32 Bit Tiefe). Stencil-Test und
 *   Depth-Bias stehen in der Render-Pipeline, der Referenzwert kommt aus
 *   pass_set_stencil_reference(). Tiefentexturen mit Usage SAMPLED lassen sich
 *   als DEPTH_TEXTURE binden und mit einem Vergleichs-Sampler
 *   (sampler_desc.compare_enable, Bindung COMPARISON_SAMPLER) lesen, etwa für
 *   Schattenkarten:
 *     WGSL texture_depth_2d + sampler_comparison, MSL depth2d<float> +
 *     sampler, GLSL texture2D + samplerShadow, HLSL Texture2D +
 *     SamplerComparisonState.
 *
 * Fences:
 *   Ein Fence wird mit commands_signal_fence() an eine Befehlsliste gehängt
 *   und gilt als erreicht, sobald die GPU diese Liste fertig hat
 *   (fence_status, fence_wait). fence_reset() macht ihn wieder unerreicht.
 *   Fences und Seriennummern messen dasselbe; Fences lassen sich nur bequemer
 *   weiterreichen.
 *
 * Gruppen-Pools:
 *   Gruppen mit group_desc.pool gehören dem Pool: group_pool_reset() gibt alle
 *   auf einmal frei (etwa pro Frame), group_destroy() ignoriert sie. Ein Pool
 *   fasst höchstens max_groups Gruppen. Freigaben warten wie sonst, bis die GPU
 *   die Gruppen nicht mehr braucht.
 *
 * Oberflächen aus NHAL-Fenstern:
 *   NHAL_GFX_SURFACE_WINDOW mit nhal_gfx_window_ref { windows, window } legt
 *   die Oberfläche für ein Fenster aus window.basic an; das native Objekt holt
 *   NHAL selbst (überall gleicher App-Code). Unbekanntes Fenster:
 *   NHAL_ERR_NOT_FOUND. Die übrigen Arten (NSVIEW, HWND, ...) bleiben für
 *   Fenster, die nicht von NHAL stammen.
 *
 * Oberflächen mit Tiefe, sRGB und HDR:
 *   surface_configure_ex() legt zusätzlich fest, ob die Oberfläche sRGB ist
 *   (surface_format() meldet dann *_SRGB) und welches Tiefenformat NHAL
 *   passend zur Größe mitführt (surface_depth(); bei jeder Größenänderung neu).
 *   config.struct_size muss gesetzt sein (sizeof).
 *
 *   color_space wählt den Farbraum der Ausgabe:
 *     SRGB             Standard: 8 Bit je Kanal, Werte 0..1.
 *     EXTENDED_LINEAR  HDR wie EDR (macOS) bzw. scRGB (Windows): Farbtextur
 *                      RGBA16_FLOAT, linear, Primärfarben wie sRGB; 1.0 ist
 *                      SDR-Weiß, größere Werte sind heller, negative Werte
 *                      erweitern den Farbraum. Nicht zusammen mit srgb.
 *   surface_color_spaces() sagt mit Bits (1u << NHAL_GFX_COLOR_SPACE_*),
 *   was diese Oberfläche kann; wird ein fehlender Farbraum verlangt, liefert
 *   surface_configure_ex() NHAL_ERR_UNSUPPORTED und lässt alles, wie es war.
 *   surface_headroom() meldet, wie hell es gerade geht: größter Wert, den
 *   der Bildschirm noch heller zeigt (1.0 = nur SDR), 0 = unbekannt. Der
 *   Wert ändert sich mit Helligkeit und Bildschirm; pro Frame abfragen.
 *   surface_potential_headroom() meldet, wie hell der Bildschirm höchstens
 *   kann (1.0 = kein HDR-Bildschirm, 0 = unbekannt). Auf macOS steigt der
 *   aktuelle Wert erst, wenn HDR-Inhalt gezeigt wird; ob sich eine
 *   HDR-Oberfläche lohnt, entscheidet man daher mit diesem Wert (neu, hinten
 *   angehängt; siehe nhal_gfx_has_potential_headroom).
 *   Plattformen: macOS (CAMetalLayer mit EDR, Headroom vom Bildschirm),
 *   Windows (D3D12, scRGB über DXGI; Headroom 0), Vulkan, wo der Treiber
 *   VK_EXT_swapchain_colorspace mit EXTENDED_SRGB_LINEAR anbietet (Headroom
 *   0). Web: nur SRGB – eine WebGPU-Canvas mit Float-Format liest Werte als
 *   sRGB-kodiert, einen linearen Farbraum gibt es dort nicht.
 *
 * Speicher (Unterschied wird beschrieben, nicht versteckt):
 *   info().unified_memory: CPU und GPU teilen sich den Speicher (Apple Silicon).
 *   info().persistent_mapping: Puffer mit NHAL_GFX_BUFFER_HOST_VISIBLE sind
 *   dauerhaft über buffer_mapped() erreichbar. Wo das fehlt (Web), lehnt
 *   buffer_create HOST_VISIBLE mit NHAL_ERR_UNSUPPORTED ab.
 *   Wer auf einen HOST_VISIBLE-Puffer schreibt, während die GPU ihn noch
 *   liest, bekommt ein Datenrennen – genau dafür gibt es completed()/wait().
 *
 * MSAA:
 *   sample_count 1 oder 4 (überall vorhanden). Eine MSAA-Textur ist nur
 *   Render-Ziel; das Ergebnis landet über resolve in einer normalen Textur
 *   gleicher Größe und gleichen Formats. Pipeline und Pass brauchen dieselbe
 *   Zahl.
 *   Tiefe und Stencil (neu): render_pass_desc.depth_resolve bekommt am Ende
 *   des Passes die aufgelöste MSAA-Tiefe (gleiches Format, sample_count 1,
 *   RENDER_TARGET). Je Ebene ein Modus: SAMPLE0 (Sample 0), MIN, MAX; NONE =
 *   diese Ebene nicht auflösen (sie bleibt dann unbestimmt). Was geht, sagt
 *   depth_resolve_support(): Metal und Vulkan im Pass, D3D12 danach über
 *   ResolveSubresourceRegion (nur MIN/MAX, Tiefe), im Web nichts (WebGPU
 *   kennt keinen Tiefen-Resolve) – dann lehnt render_pass_begin ab.
 *
 * Abfragen:
 *   OCCLUSION: zählt Samples, die Tiefen- und Scissor-Test bestehen, zwischen
 *   pass_begin_occlusion und pass_end_occlusion. 0 heißt unsichtbar; über
 *   den genauen Wert sonst nichts verlassen (WebGPU garantiert nur "nicht 0").
 *   Ein Render-Pass mit occlusion setzt die Werte des Sets zurück; vor dem
 *   nächsten Pass mit demselben Set auflösen.
 *   TIMESTAMP: GPU-Zeit am Anfang und Ende eines Passes, nur wenn
 *   info().timestamp_queries. Rohwerte in Ticks, mal info().timestamp_period
 *   ergibt Nanosekunden. Browser runden sie aus Sicherheitsgründen.
 *   commands_resolve_queries schreibt je Abfrage einen uint64 in einen Puffer
 *   mit Usage QUERY_RESOLVE.
 *
 * Indirect:
 *   Argumente liegen in einem Puffer mit Usage INDIRECT (Offset Vielfaches von 4):
 *     draw:          uint32 vertex_count, instance_count, first_vertex, first_instance
 *     draw_indexed:  uint32 index_count, instance_count, first_index; int32 base_vertex;
 *                    uint32 first_instance
 *     dispatch:      uint32 x, y, z
 *   first_instance muss 0 sein, außer info().indirect_first_instance.
 *
 * Asynchrone Ergebnisse:
 *   buffer_read() meldet sich nur aus poll(), im Thread des Aufrufers.
 *   Fehler, die erst auf der GPU auffallen (Web-Validierung, abgebrochene
 *   Befehlslisten), sammelt take_error().
 *   Metal übersetzt Shader sofort: Fehler kommen aus shader_create bzw. den
 *   Pipeline-Funktionen. WebGPU übersetzt asynchron: shader_create gelingt,
 *   die Meldung des Browsers kommt später über take_error().
 *
 * Plattformabhängig:
 *   - Web: R32/RG32/RGBA32_FLOAT lassen sich nicht filtern (kein linearer
 *     Sampler). Eine Canvas wird präsentiert, sobald die Seite in die
 *     Ereignisschleife zurückkehrt; surface_present() gibt nur die Textur ab.
 *   - macOS: NSVIEW- und WINDOW-Oberflächen nur im Hauptthread anlegen.
 *
 * Fehler beim Aufzeichnen:
 *   pass_*- und commands_copy_*-Funktionen geben nichts zurück. Den ersten
 *   Fehler merkt sich die Befehlsliste; commands_submit() liefert ihn und
 *   verwirft dann die ganze Liste.
 *
 * Threads: alle Funktionen gehören in einen Thread.
 */
#ifndef NHAL_FEATURES_GFX_DEVICE_H
#define NHAL_FEATURES_GFX_DEVICE_H

#include "nhal/nhal_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NHAL_GFX_MAX_BINDINGS 32u        /* Slots 0..31, siehe Bindungen */
#define NHAL_GFX_MAX_BUFFER_SLOTS 26u    /* Puffer und TLAS: Slots 0..25 */
#define NHAL_GFX_MAX_SAMPLER_SLOTS 16u   /* Sampler: Slots 0..15 */
#define NHAL_GFX_MAX_GROUPS 3u          /* eigene Gruppen 0..2 */
#define NHAL_GFX_CONSTANTS_GROUP 3u     /* WGSL-Gruppe der Push-Konstanten */
#define NHAL_GFX_MAX_CONSTANTS 128u     /* Bytes */
#define NHAL_GFX_MAX_COLOR_TARGETS 8u /* info().max_color_targets kann weniger sein */
#define NHAL_GFX_MAX_VERTEX_BUFFERS 4u
#define NHAL_GFX_MAX_VERTEX_ATTRIBUTES 8u
#define NHAL_GFX_MAX_QUERIES 4096u
#define NHAL_GFX_MAX_FENCES 8u          /* je Befehlsliste */
#define NHAL_GFX_MSL_VERTEX_BUFFER_BASE 26u
#define NHAL_GFX_MSL_CONSTANTS_BUFFER 30u
#define NHAL_GFX_WAIT_FOREVER UINT64_MAX

typedef struct nhal_gfx_buffer nhal_gfx_buffer;
typedef struct nhal_gfx_texture nhal_gfx_texture;
typedef struct nhal_gfx_sampler nhal_gfx_sampler;
typedef struct nhal_gfx_shader nhal_gfx_shader;
typedef struct nhal_gfx_group_layout nhal_gfx_group_layout;
typedef struct nhal_gfx_group nhal_gfx_group;
typedef struct nhal_gfx_pipeline nhal_gfx_pipeline; /* Render oder Compute */
typedef struct nhal_gfx_query_set nhal_gfx_query_set;
typedef struct nhal_gfx_commands nhal_gfx_commands;
typedef struct nhal_gfx_pass nhal_gfx_pass;
typedef struct nhal_gfx_surface nhal_gfx_surface;
typedef struct nhal_gfx_fence nhal_gfx_fence;
typedef struct nhal_gfx_group_pool nhal_gfx_group_pool;

typedef enum nhal_gfx_shader_language {
    NHAL_GFX_SHADER_MSL = 1,
    NHAL_GFX_SHADER_WGSL = 2,
    NHAL_GFX_SHADER_GLSL = 3, /* Vulkan-GLSL, siehe oben */
    NHAL_GFX_SHADER_HLSL = 4  /* D3D12, Shader-Modell 5.1, siehe oben */
} nhal_gfx_shader_language;

typedef struct nhal_gfx_info {
    const char* backend; /* "metal", "webgpu", "vulkan", "d3d12" */
    char device_name[128];
    nhal_gfx_shader_language shader_language;
    bool unified_memory;
    bool persistent_mapping;
    bool blocking_wait;           /* wait() kann blockieren */
    bool timestamp_queries;       /* NHAL_GFX_QUERY_TIMESTAMP vorhanden */
    bool indirect_first_instance; /* first_instance != 0 in Indirect-Draws */
    double timestamp_period;      /* Nanosekunden pro Zeitstempel-Tick */
    uint32_t max_texture_size;    /* Kantenlänge 2D */
    uint64_t max_buffer_size;
    /* Grenzen dieses Geräts (höchstens die NHAL_GFX_MAX_*-Werte) */
    uint32_t max_color_targets;              /* Farbziele je Pass */
    uint32_t max_color_bytes_per_sample;     /* Summe der Bytes aller Farbziele je Pixel */
    uint32_t max_sampled_textures_per_stage; /* abgetastete Texturen je Shader-Stufe */
    uint32_t max_samplers_per_stage;
    uint32_t max_storage_buffers_per_stage;
    uint32_t max_uniform_buffers_per_stage;
} nhal_gfx_info;

/* ── Formate ───────────────────────────────────────────────────────────── */

typedef enum nhal_gfx_format {
    NHAL_GFX_FORMAT_NONE = 0,
    NHAL_GFX_FORMAT_R8_UNORM,
    NHAL_GFX_FORMAT_RGBA8_UNORM,
    NHAL_GFX_FORMAT_RGBA8_SRGB,
    NHAL_GFX_FORMAT_BGRA8_UNORM,
    NHAL_GFX_FORMAT_BGRA8_SRGB,
    NHAL_GFX_FORMAT_R32_FLOAT,
    NHAL_GFX_FORMAT_RG32_FLOAT,
    NHAL_GFX_FORMAT_RGBA16_FLOAT,
    NHAL_GFX_FORMAT_RGBA32_FLOAT,
    NHAL_GFX_FORMAT_DEPTH32_FLOAT,
    NHAL_GFX_FORMAT_DEPTH16_UNORM,
    NHAL_GFX_FORMAT_DEPTH24_STENCIL8, /* mindestens 24 Bit Tiefe + 8 Bit Stencil */
    NHAL_GFX_FORMAT_R16_FLOAT,
    NHAL_GFX_FORMAT_RG16_FLOAT,
    NHAL_GFX_FORMAT_RGBA16_UNORM /* WebGPU nur mit Adapter-Feature; format_support() fragen */
} nhal_gfx_format;

/* Bits von format_support(): wofür ein Format auf diesem Gerät taugt. */
enum {
    NHAL_GFX_FORMAT_SUPPORT_SAMPLED = 1u << 0,       /* im Shader lesen bzw. abtasten */
    NHAL_GFX_FORMAT_SUPPORT_FILTER = 1u << 1,        /* linear filtern */
    NHAL_GFX_FORMAT_SUPPORT_RENDER_TARGET = 1u << 2, /* Farb- bzw. Tiefenziel */
    NHAL_GFX_FORMAT_SUPPORT_BLEND = 1u << 3,         /* Mischen als Farbziel */
    NHAL_GFX_FORMAT_SUPPORT_STORAGE = 1u << 4        /* Storage-Textur (schreiben) */
};

typedef enum nhal_gfx_vertex_format {
    NHAL_GFX_VERTEX_FLOAT32 = 1,
    NHAL_GFX_VERTEX_FLOAT32X2,
    NHAL_GFX_VERTEX_FLOAT32X3,
    NHAL_GFX_VERTEX_FLOAT32X4,
    NHAL_GFX_VERTEX_UNORM8X4,
    NHAL_GFX_VERTEX_UINT32
} nhal_gfx_vertex_format;

/* ── Puffer ────────────────────────────────────────────────────────────── */

enum {
    NHAL_GFX_BUFFER_VERTEX = 1u << 0,
    NHAL_GFX_BUFFER_INDEX = 1u << 1,
    NHAL_GFX_BUFFER_UNIFORM = 1u << 2,
    NHAL_GFX_BUFFER_STORAGE = 1u << 3,
    NHAL_GFX_BUFFER_COPY_SRC = 1u << 4,
    NHAL_GFX_BUFFER_COPY_DST = 1u << 5,
    NHAL_GFX_BUFFER_HOST_VISIBLE = 1u << 6, /* nur mit info().persistent_mapping */
    NHAL_GFX_BUFFER_INDIRECT = 1u << 7,
    NHAL_GFX_BUFFER_QUERY_RESOLVE = 1u << 8
};

typedef struct nhal_gfx_buffer_desc {
    uint64_t size; /* Vielfaches von 4 */
    uint32_t usage; /* NHAL_GFX_BUFFER_* */
} nhal_gfx_buffer_desc;

/* status: Ergebnis; dst ist bei NHAL_OK gefüllt. */
typedef void (*nhal_gfx_read_fn)(void* user, nhal_status status);

/* ── Texturen und Sampler ──────────────────────────────────────────────── */

enum {
    NHAL_GFX_TEXTURE_SAMPLED = 1u << 0,
    NHAL_GFX_TEXTURE_STORAGE = 1u << 1,
    NHAL_GFX_TEXTURE_RENDER_TARGET = 1u << 2,
    NHAL_GFX_TEXTURE_COPY_SRC = 1u << 3,
    NHAL_GFX_TEXTURE_COPY_DST = 1u << 4
};

/* DEFAULT: bei Texturen 2D; bei Views und Bindungen wie die Textur bzw. 2D. */
typedef enum nhal_gfx_dimension {
    NHAL_GFX_DIM_DEFAULT = 0,
    NHAL_GFX_DIM_2D,
    NHAL_GFX_DIM_2D_ARRAY,
    NHAL_GFX_DIM_CUBE /* 6 Layer: +X, −X, +Y, −Y, +Z, −Z */
} nhal_gfx_dimension;

#define NHAL_GFX_MAX_ARRAY_LAYERS 256u

typedef struct nhal_gfx_texture_desc {
    uint32_t width, height;
    nhal_gfx_format format;
    uint32_t usage;        /* NHAL_GFX_TEXTURE_* */
    uint32_t sample_count; /* 0 oder 1 = ohne MSAA; 4 = MSAA (nur RENDER_TARGET) */
    uint32_t mip_levels;   /* 0 oder 1 = eine Stufe */
    uint32_t array_layers; /* 0 oder 1 = ein Layer; CUBE: 0 oder 6 */
    nhal_gfx_dimension dimension; /* DEFAULT = 2D; 2D_ARRAY; CUBE (quadratisch) */
} nhal_gfx_texture_desc;

/* Ausschnitt einer Textur; 0 bei den Anzahlen = bis zum Ende. */
typedef struct nhal_gfx_view_desc {
    nhal_gfx_format format; /* NONE = wie die Textur; sonst nur das sRGB-/UNORM-Gegenstück */
    nhal_gfx_dimension dimension; /* DEFAULT: wie die Textur, bei genau einem Layer 2D */
    uint32_t base_mip, mip_count;
    uint32_t base_layer, layer_count;
} nhal_gfx_view_desc;

typedef enum nhal_gfx_filter { NHAL_GFX_FILTER_NEAREST = 0, NHAL_GFX_FILTER_LINEAR = 1 } nhal_gfx_filter;
typedef enum nhal_gfx_address { NHAL_GFX_ADDRESS_CLAMP = 0, NHAL_GFX_ADDRESS_REPEAT = 1 } nhal_gfx_address;
/* NONE: nur die erste Stufe (der View); NEAREST/LINEAR: zwischen den Stufen. */
typedef enum nhal_gfx_mip_filter {
    NHAL_GFX_MIP_NONE = 0,
    NHAL_GFX_MIP_NEAREST,
    NHAL_GFX_MIP_LINEAR
} nhal_gfx_mip_filter;

/* Vergleich für Tiefe, Stencil und Vergleichs-Sampler; LESS ist der Standard (0). */
typedef enum nhal_gfx_compare {
    NHAL_GFX_COMPARE_LESS = 0,
    NHAL_GFX_COMPARE_LESS_EQUAL,
    NHAL_GFX_COMPARE_GREATER,
    NHAL_GFX_COMPARE_GREATER_EQUAL,
    NHAL_GFX_COMPARE_EQUAL,
    NHAL_GFX_COMPARE_NOT_EQUAL,
    NHAL_GFX_COMPARE_ALWAYS,
    NHAL_GFX_COMPARE_NEVER
} nhal_gfx_compare;

typedef struct nhal_gfx_sampler_desc {
    nhal_gfx_filter filter;
    nhal_gfx_address address;
    nhal_gfx_mip_filter mip_filter;
    bool compare_enable;     /* Vergleichs-Sampler (Bindung COMPARISON_SAMPLER) */
    nhal_gfx_compare compare; /* nur mit compare_enable: Ergebnis = Referenz <compare> Tiefe */
    /* Anisotrope Filterung (neu, hinten angehängt; 0 und 1 = aus): höchstens so
     * viele Proben entlang der langen Achse, 2–16 (mehr wird auf 16 begrenzt).
     * Verlangt filter LINEAR und mip_filter LINEAR, sonst INVALID_ARGUMENT.
     * Geräte ohne Anisotropie (bei Vulkan optional) filtern dann isotrop. */
    uint32_t max_anisotropy;
} nhal_gfx_sampler_desc;

/* ── Shader und Bindungen ──────────────────────────────────────────────── */

typedef struct nhal_gfx_shader_desc {
    const char* msl; /* NULL, wenn nicht vorhanden */
    const char* wgsl;
    const char* hlsl;   /* D3D12 */
    const void* spirv;  /* Vulkan: fertiges SPIR-V statt GLSL */
    size_t spirv_size;  /* Bytes */
    const char* glsl;   /* Vulkan */
} nhal_gfx_shader_desc;

typedef enum nhal_gfx_binding_kind {
    NHAL_GFX_BIND_UNIFORM_BUFFER = 1,
    NHAL_GFX_BIND_STORAGE_BUFFER,      /* lesen und schreiben */
    NHAL_GFX_BIND_READ_STORAGE_BUFFER, /* nur lesen */
    NHAL_GFX_BIND_SAMPLED_TEXTURE,     /* float, 2D */
    NHAL_GFX_BIND_STORAGE_TEXTURE,     /* nur schreiben, 2D */
    NHAL_GFX_BIND_SAMPLER,
    NHAL_GFX_BIND_ACCELERATION_STRUCTURE, /* TLAS, nur Slot-Bindung und nur mit gfx.raytracing */
    NHAL_GFX_BIND_DEPTH_TEXTURE,          /* Tiefentextur mit Usage SAMPLED (nur Vertex/Fragment/Compute) */
    NHAL_GFX_BIND_COMPARISON_SAMPLER      /* Sampler mit compare_enable */
} nhal_gfx_binding_kind;

enum {
    NHAL_GFX_STAGE_VERTEX = 1u << 0,
    NHAL_GFX_STAGE_FRAGMENT = 1u << 1,
    NHAL_GFX_STAGE_COMPUTE = 1u << 2,
    NHAL_GFX_STAGE_OBJECT = 1u << 3, /* nur mit gfx.mesh_shader */
    NHAL_GFX_STAGE_MESH = 1u << 4    /* nur mit gfx.mesh_shader */
};

typedef struct nhal_gfx_binding_desc {
    uint32_t slot;
    nhal_gfx_binding_kind kind;
    uint32_t stages;              /* NHAL_GFX_STAGE_* */
    nhal_gfx_format storage_format; /* nur STORAGE_TEXTURE */
    nhal_gfx_dimension dimension;   /* SAMPLED_/DEPTH_TEXTURE: DEFAULT = 2D, 2D_ARRAY, CUBE */
} nhal_gfx_binding_desc;

typedef struct nhal_gfx_group_layout_desc {
    uint32_t binding_count;
    const nhal_gfx_binding_desc* bindings;
} nhal_gfx_group_layout_desc;

/* Ein Eintrag pro Bindung des Layouts; je nach Art buffer, texture oder sampler. */
typedef struct nhal_gfx_group_entry {
    uint32_t slot;
    nhal_gfx_buffer* buffer;
    uint64_t offset; /* Puffer: Vielfaches von 256 */
    uint64_t size;   /* Puffer: 0 = bis zum Ende */
    nhal_gfx_texture* texture;
    nhal_gfx_sampler* sampler;
} nhal_gfx_group_entry;

typedef struct nhal_gfx_group_desc {
    const nhal_gfx_group_layout* layout;
    uint32_t entry_count;
    const nhal_gfx_group_entry* entries;
    nhal_gfx_group_pool* pool; /* NULL = einzeln freigeben */
} nhal_gfx_group_desc;

typedef struct nhal_gfx_group_pool_desc {
    uint32_t max_groups;
} nhal_gfx_group_pool_desc;

/* ── Pipelines ─────────────────────────────────────────────────────────── */

typedef struct nhal_gfx_vertex_attribute {
    nhal_gfx_vertex_format format;
    uint32_t offset;
    uint32_t location; /* WGSL @location(n), MSL [[attribute(n)]] */
} nhal_gfx_vertex_attribute;

typedef struct nhal_gfx_vertex_buffer_layout {
    uint32_t stride;
    bool per_instance;
    uint32_t attribute_count;
    nhal_gfx_vertex_attribute attributes[NHAL_GFX_MAX_VERTEX_ATTRIBUTES];
} nhal_gfx_vertex_buffer_layout;

typedef enum nhal_gfx_topology {
    NHAL_GFX_TRIANGLES = 0,
    NHAL_GFX_TRIANGLE_STRIP,
    NHAL_GFX_LINES,
    NHAL_GFX_POINTS
} nhal_gfx_topology;

typedef enum nhal_gfx_cull { NHAL_GFX_CULL_NONE = 0, NHAL_GFX_CULL_BACK, NHAL_GFX_CULL_FRONT } nhal_gfx_cull;
typedef enum nhal_gfx_front_face { NHAL_GFX_FRONT_CCW = 0, NHAL_GFX_FRONT_CW } nhal_gfx_front_face;

typedef enum nhal_gfx_blend {
    NHAL_GFX_BLEND_NONE = 0,
    NHAL_GFX_BLEND_ALPHA,         /* src·a + dst·(1−a) */
    NHAL_GFX_BLEND_PREMULTIPLIED, /* src + dst·(1−a) */
    NHAL_GFX_BLEND_ADDITIVE,      /* src·a + dst */
    NHAL_GFX_BLEND_MULTIPLY,      /* src·dst */
    NHAL_GFX_BLEND_ADD            /* src + dst (Farbe und Alpha), z. B. Licht aufsummieren */
} nhal_gfx_blend;

enum {
    NHAL_GFX_WRITE_R = 1u << 0,
    NHAL_GFX_WRITE_G = 1u << 1,
    NHAL_GFX_WRITE_B = 1u << 2,
    NHAL_GFX_WRITE_A = 1u << 3,
    NHAL_GFX_WRITE_ALL = 0xFu
};

typedef struct nhal_gfx_color_target {
    nhal_gfx_format format;
    nhal_gfx_blend blend;
    uint32_t write_mask; /* NHAL_GFX_WRITE_*; 0 = alle Kanäle */
} nhal_gfx_color_target;

typedef enum nhal_gfx_stencil_op {
    NHAL_GFX_STENCIL_KEEP = 0,
    NHAL_GFX_STENCIL_ZERO,
    NHAL_GFX_STENCIL_REPLACE,
    NHAL_GFX_STENCIL_INVERT,
    NHAL_GFX_STENCIL_INCREMENT_CLAMP,
    NHAL_GFX_STENCIL_DECREMENT_CLAMP,
    NHAL_GFX_STENCIL_INCREMENT_WRAP,
    NHAL_GFX_STENCIL_DECREMENT_WRAP
} nhal_gfx_stencil_op;

/* Stencil einer Seite. compare explizit setzen (0 wäre LESS). */
typedef struct nhal_gfx_stencil_face {
    nhal_gfx_compare compare;
    nhal_gfx_stencil_op fail_op;       /* Stencil-Test fällt durch */
    nhal_gfx_stencil_op depth_fail_op; /* Stencil besteht, Tiefe nicht */
    nhal_gfx_stencil_op pass_op;       /* beide bestehen */
} nhal_gfx_stencil_face;

typedef struct nhal_gfx_render_pipeline_desc {
    const nhal_gfx_shader* shader;
    const char* vertex_entry;
    const char* fragment_entry;
    uint32_t vertex_buffer_count;
    const nhal_gfx_vertex_buffer_layout* vertex_buffers;
    uint32_t binding_count; /* Slot-Bindungen (Gruppe 0) */
    const nhal_gfx_binding_desc* bindings;
    const nhal_gfx_group_layout* groups[NHAL_GFX_MAX_GROUPS]; /* NULL = Gruppe ungenutzt */
    uint32_t constants_size; /* Push-Konstanten in Bytes, Vielfaches von 4, 0 = keine */
    uint32_t color_count;
    nhal_gfx_color_target colors[NHAL_GFX_MAX_COLOR_TARGETS];
    nhal_gfx_format depth_format; /* NONE oder ein Tiefenformat */
    bool depth_test;
    bool depth_write;
    nhal_gfx_compare depth_compare; /* nur mit depth_test */
    nhal_gfx_topology topology;
    nhal_gfx_cull cull;
    nhal_gfx_front_face front_face; /* Standard: gegen den Uhrzeigersinn */
    uint32_t sample_count;          /* 0 oder 1, 4 = MSAA */
    /* Stencil (nur mit DEPTH24_STENCIL8). Masken: 0 = 0xFF. */
    bool stencil_test;
    nhal_gfx_stencil_face stencil_front, stencil_back;
    uint32_t stencil_read_mask, stencil_write_mask;
    /* Depth-Bias (nur Dreiecke): konstant in kleinsten Tiefenschritten, dazu
     * slope × Steigung, begrenzt auf clamp (0 = ohne Grenze). */
    int32_t depth_bias;
    float depth_bias_slope;
    float depth_bias_clamp;
} nhal_gfx_render_pipeline_desc;

typedef struct nhal_gfx_compute_pipeline_desc {
    const nhal_gfx_shader* shader;
    const char* entry;
    uint32_t binding_count;
    const nhal_gfx_binding_desc* bindings;
    const nhal_gfx_group_layout* groups[NHAL_GFX_MAX_GROUPS];
    uint32_t constants_size;
    /* Muss zu @workgroup_size im WGSL passen; MSL bekommt sie beim Dispatch. */
    uint32_t workgroup_size[3];
} nhal_gfx_compute_pipeline_desc;

/* ── Abfragen ──────────────────────────────────────────────────────────── */

typedef enum nhal_gfx_query_type { NHAL_GFX_QUERY_OCCLUSION = 1, NHAL_GFX_QUERY_TIMESTAMP } nhal_gfx_query_type;

typedef struct nhal_gfx_query_set_desc {
    nhal_gfx_query_type type;
    uint32_t count; /* 1..NHAL_GFX_MAX_QUERIES */
} nhal_gfx_query_set_desc;

/* Zeitstempel am Anfang und Ende eines Passes; set = NULL: keine. */
typedef struct nhal_gfx_pass_timestamps {
    nhal_gfx_query_set* set;
    uint32_t begin_index;
    uint32_t end_index;
} nhal_gfx_pass_timestamps;

/* ── Passes ────────────────────────────────────────────────────────────── */

typedef enum nhal_gfx_load { NHAL_GFX_LOAD_CLEAR = 0, NHAL_GFX_LOAD_KEEP = 1 } nhal_gfx_load;
typedef enum nhal_gfx_store { NHAL_GFX_STORE_KEEP = 0, NHAL_GFX_STORE_DISCARD = 1 } nhal_gfx_store;

typedef enum nhal_gfx_resolve_mode {
    NHAL_GFX_RESOLVE_NONE = 0,
    NHAL_GFX_RESOLVE_SAMPLE0 = 1,
    NHAL_GFX_RESOLVE_MIN = 2,
    NHAL_GFX_RESOLVE_MAX = 3
} nhal_gfx_resolve_mode;

/* Bits von depth_resolve_support(). */
#define NHAL_GFX_DEPTH_RESOLVE(mode) (1u << (mode))         /* Tiefe mit diesem Modus */
#define NHAL_GFX_STENCIL_RESOLVE(mode) (1u << (4u + (mode))) /* Stencil mit diesem Modus */
#define NHAL_GFX_RESOLVE_INDEPENDENT (1u << 8) /* Tiefe und Stencil mit verschiedenen Modi bzw. nur eins */

typedef struct nhal_gfx_color_attachment {
    nhal_gfx_texture* texture; /* Render-Target oder Textur aus surface_acquire */
    nhal_gfx_texture* resolve; /* nur bei MSAA: Ziel des Auflösens, sonst NULL */
    nhal_gfx_load load;
    nhal_gfx_store store; /* DISCARD lohnt bei MSAA mit resolve */
    float clear_color[4];
} nhal_gfx_color_attachment;

typedef struct nhal_gfx_render_pass_desc {
    uint32_t color_count;
    nhal_gfx_color_attachment colors[NHAL_GFX_MAX_COLOR_TARGETS];
    nhal_gfx_texture* depth; /* NULL = ohne Tiefe */
    nhal_gfx_load depth_load;
    nhal_gfx_store depth_store;
    float clear_depth;
    nhal_gfx_query_set* occlusion; /* OCCLUSION-Set für pass_begin_occlusion, sonst NULL */
    nhal_gfx_pass_timestamps timestamps;
    /* Nur mit DEPTH24_STENCIL8. */
    nhal_gfx_load stencil_load;
    nhal_gfx_store stencil_store;
    uint32_t clear_stencil;
    /* Neu: MSAA-Tiefe/-Stencil auflösen (siehe MSAA oben). */
    nhal_gfx_texture* depth_resolve;
    nhal_gfx_resolve_mode depth_resolve_mode;
    nhal_gfx_resolve_mode stencil_resolve_mode; /* nur DEPTH24_STENCIL8 */
} nhal_gfx_render_pass_desc;

typedef struct nhal_gfx_compute_pass_desc {
    nhal_gfx_pass_timestamps timestamps;
    bool manual_barriers; /* keine Barriere nach jedem Dispatch, sondern pass_barrier() */
} nhal_gfx_compute_pass_desc;

typedef enum nhal_gfx_index_format { NHAL_GFX_INDEX_UINT16 = 0, NHAL_GFX_INDEX_UINT32 = 1 } nhal_gfx_index_format;

/* ── Oberflächen (Fenster, Canvas) ─────────────────────────────────────── */

typedef enum nhal_gfx_surface_kind {
    NHAL_GFX_SURFACE_METAL_LAYER = 1, /* handle: CAMetalLayer* */
    NHAL_GFX_SURFACE_NSVIEW,          /* handle: NSView*; NHAL hängt einen CAMetalLayer an */
    NHAL_GFX_SURFACE_CANVAS,          /* handle: const char* CSS-Selektor, z. B. "#canvas" */
    NHAL_GFX_SURFACE_XLIB,            /* handle: const nhal_gfx_xlib* */
    NHAL_GFX_SURFACE_HWND,            /* handle: HWND (Windows) */
    NHAL_GFX_SURFACE_WAYLAND,         /* handle: const nhal_gfx_wayland* */
    NHAL_GFX_SURFACE_WINDOW           /* handle: const nhal_gfx_window_ref* – NHAL-Fenster, überall gleich */
} nhal_gfx_surface_kind;

struct nhal_window_basic_v1; /* window/basic.h; hier nur als Zeiger gebraucht */

/* Oberfläche für ein Fenster aus window.basic: Tabelle und Fenster-ID genügen,
 * das native Objekt (NSView, HWND, X11, Wayland, Canvas) holt NHAL selbst.
 * So kommt die App ohne plattformabhängigen Code aus. Die Oberfläche gilt,
 * solange das Fenster lebt; vor destroy() des Fensters surface_destroy(). */
typedef struct nhal_gfx_window_ref {
    const struct nhal_window_basic_v1* windows; /* nhal_get_window_basic_v1(ctx) */
    uint32_t window;                            /* ID aus create() */
} nhal_gfx_window_ref;

/* Wayland: wl_display* und wl_surface* (gleiches Layout wie nhal_window_wayland). */
typedef struct nhal_gfx_wayland {
    void* display;
    void* surface;
} nhal_gfx_wayland;

/* X11: Display* und Window (gleiches Layout wie nhal_window_xlib). */
typedef struct nhal_gfx_xlib {
    void* display;
    unsigned long window;
} nhal_gfx_xlib;

typedef struct nhal_gfx_surface_desc {
    nhal_gfx_surface_kind kind;
    void* handle;
} nhal_gfx_surface_desc;

typedef enum nhal_gfx_color_space {
    NHAL_GFX_COLOR_SPACE_SRGB = 0,
    NHAL_GFX_COLOR_SPACE_EXTENDED_LINEAR = 1 /* HDR: RGBA16_FLOAT, linear, 1.0 = SDR-Weiß */
} nhal_gfx_color_space;

typedef struct nhal_gfx_surface_config {
    uint32_t struct_size;   /* sizeof(nhal_gfx_surface_config) */
    uint32_t width, height; /* Pixel */
    bool vsync;             /* Web: immer */
    bool srgb;              /* Farbtextur als *_SRGB (Schreiben rechnet linear → sRGB) */
    nhal_gfx_format depth_format; /* NONE oder ein Tiefenformat: surface_depth() */
    nhal_gfx_color_space color_space; /* SRGB (Standard) oder EXTENDED_LINEAR (HDR) */
} nhal_gfx_surface_config;

/* ── Funktionstabelle ──────────────────────────────────────────────────── */

typedef struct nhal_gfx_device_v2 {
    uint32_t struct_size;

    nhal_status (*ready)(void);
    void (*poll)(void);
    void (*info)(nhal_gfx_info* out);
    /* Kopiert die älteste asynchrone Fehlermeldung nach buf; false = keine. */
    bool (*take_error)(char* buf, size_t capacity);

    /* initial: NULL (Puffer ist genullt) oder genau desc->size Bytes. */
    nhal_status (*buffer_create)(const nhal_gfx_buffer_desc* desc, const void* initial, nhal_gfx_buffer** out);
    void (*buffer_destroy)(nhal_gfx_buffer* buffer);
    nhal_status (*buffer_write)(nhal_gfx_buffer* buffer, uint64_t offset, const void* data, uint64_t size);
    /* Liest nach Abschluss aller bisher abgeschickten Arbeit; Meldung in poll(). */
    nhal_status (*buffer_read)(nhal_gfx_buffer* buffer, uint64_t offset, uint64_t size, void* dst,
                               nhal_gfx_read_fn done, void* user);
    void* (*buffer_mapped)(nhal_gfx_buffer* buffer); /* NULL ohne HOST_VISIBLE */

    nhal_status (*texture_create)(const nhal_gfx_texture_desc* desc, nhal_gfx_texture** out);
    void (*texture_destroy)(nhal_gfx_texture* texture);
    nhal_status (*texture_write)(nhal_gfx_texture* texture, const void* data, uint32_t bytes_per_row);

    nhal_status (*sampler_create)(const nhal_gfx_sampler_desc* desc, nhal_gfx_sampler** out);
    void (*sampler_destroy)(nhal_gfx_sampler* sampler);

    nhal_status (*shader_create)(const nhal_gfx_shader_desc* desc, nhal_gfx_shader** out);
    void (*shader_destroy)(nhal_gfx_shader* shader);

    nhal_status (*group_layout_create)(const nhal_gfx_group_layout_desc* desc, nhal_gfx_group_layout** out);
    /* Erst freigeben, wenn keine Pipeline und keine Gruppe es mehr braucht. */
    void (*group_layout_destroy)(nhal_gfx_group_layout* layout);
    /* Prüft Usage, Format und Ausrichtung sofort; die Gruppe hält die Ressourcen fest. */
    nhal_status (*group_create)(const nhal_gfx_group_desc* desc, nhal_gfx_group** out);
    void (*group_destroy)(nhal_gfx_group* group);

    nhal_status (*render_pipeline_create)(const nhal_gfx_render_pipeline_desc* desc, nhal_gfx_pipeline** out);
    nhal_status (*compute_pipeline_create)(const nhal_gfx_compute_pipeline_desc* desc, nhal_gfx_pipeline** out);
    void (*pipeline_destroy)(nhal_gfx_pipeline* pipeline);

    nhal_status (*query_set_create)(const nhal_gfx_query_set_desc* desc, nhal_gfx_query_set** out);
    void (*query_set_destroy)(nhal_gfx_query_set* set);

    nhal_status (*commands_begin)(nhal_gfx_commands** out);
    /* Schickt ab und gibt die Liste frei – auch im Fehlerfall. serial (darf NULL
     * sein) bekommt die Seriennummer, bei Fehler 0. */
    nhal_status (*commands_submit)(nhal_gfx_commands* commands, uint64_t* serial);
    /* Höchste Seriennummer, bis zu der alle Arbeit fertig ist. */
    uint64_t (*completed)(void);
    /* NHAL_OK = fertig; NHAL_ERR_BUSY = nach timeout_ns noch nicht (im Web
     * sofort, ohne zu blockieren); NHAL_ERR_INVALID_ARGUMENT = nie abgeschickt. */
    nhal_status (*wait)(uint64_t serial, uint64_t timeout_ns);
    void (*commands_copy_buffer)(nhal_gfx_commands* commands, nhal_gfx_buffer* src, uint64_t src_offset,
                                 nhal_gfx_buffer* dst, uint64_t dst_offset, uint64_t size);
    void (*commands_copy_texture_to_buffer)(nhal_gfx_commands* commands, nhal_gfx_texture* src, nhal_gfx_buffer* dst,
                                            uint64_t dst_offset, uint32_t bytes_per_row);
    /* Schreibt count uint64-Werte ab first; außerhalb eines Passes. */
    void (*commands_resolve_queries)(nhal_gfx_commands* commands, nhal_gfx_query_set* set, uint32_t first,
                                     uint32_t count, nhal_gfx_buffer* dst, uint64_t dst_offset);

    /* Höchstens ein offener Pass pro Befehlsliste; NULL bei Fehler (steht dann in der Liste). */
    nhal_gfx_pass* (*render_pass_begin)(nhal_gfx_commands* commands, const nhal_gfx_render_pass_desc* desc);
    /* desc darf NULL sein. */
    nhal_gfx_pass* (*compute_pass_begin)(nhal_gfx_commands* commands, const nhal_gfx_compute_pass_desc* desc);
    void (*pass_end)(nhal_gfx_pass* pass);

    void (*pass_set_pipeline)(nhal_gfx_pass* pass, nhal_gfx_pipeline* pipeline);
    /* size 0 = bis zum Ende des Puffers. */
    void (*pass_set_buffer)(nhal_gfx_pass* pass, uint32_t slot, nhal_gfx_buffer* buffer, uint64_t offset,
                            uint64_t size);
    void (*pass_set_texture)(nhal_gfx_pass* pass, uint32_t slot, nhal_gfx_texture* texture);
    void (*pass_set_sampler)(nhal_gfx_pass* pass, uint32_t slot, nhal_gfx_sampler* sampler);
    /* index 0..NHAL_GFX_MAX_GROUPS-1; bleibt über Pipeline-Wechsel gesetzt. */
    void (*pass_set_group)(nhal_gfx_pass* pass, uint32_t index, nhal_gfx_group* group);
    /* size: Vielfaches von 4, höchstens NHAL_GFX_MAX_CONSTANTS; gilt für die folgenden Draws. */
    void (*pass_set_constants)(nhal_gfx_pass* pass, const void* data, uint32_t size);
    void (*pass_set_vertex_buffer)(nhal_gfx_pass* pass, uint32_t index, nhal_gfx_buffer* buffer, uint64_t offset);
    void (*pass_set_index_buffer)(nhal_gfx_pass* pass, nhal_gfx_buffer* buffer, nhal_gfx_index_format format,
                                  uint64_t offset);
    void (*pass_set_viewport)(nhal_gfx_pass* pass, float x, float y, float width, float height);
    /* Pixel; muss im Ziel liegen. Standard: ganzes Ziel. */
    void (*pass_set_scissor)(nhal_gfx_pass* pass, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    void (*pass_draw)(nhal_gfx_pass* pass, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                      uint32_t first_instance);
    void (*pass_draw_indexed)(nhal_gfx_pass* pass, uint32_t index_count, uint32_t instance_count,
                              uint32_t first_index, int32_t base_vertex, uint32_t first_instance);
    void (*pass_draw_indirect)(nhal_gfx_pass* pass, nhal_gfx_buffer* args, uint64_t offset);
    void (*pass_draw_indexed_indirect)(nhal_gfx_pass* pass, nhal_gfx_buffer* args, uint64_t offset);
    void (*pass_dispatch)(nhal_gfx_pass* pass, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);
    void (*pass_dispatch_indirect)(nhal_gfx_pass* pass, nhal_gfx_buffer* args, uint64_t offset);
    /* Nur im Render-Pass mit occlusion; nicht verschachtelt. */
    void (*pass_begin_occlusion)(nhal_gfx_pass* pass, uint32_t index);
    void (*pass_end_occlusion)(nhal_gfx_pass* pass);

    nhal_status (*surface_create)(const nhal_gfx_surface_desc* desc, nhal_gfx_surface** out);
    void (*surface_destroy)(nhal_gfx_surface* surface);
    /* Größe in Pixeln; vsync = an den Bildschirm takten (Web: immer). */
    nhal_status (*surface_configure)(nhal_gfx_surface* surface, uint32_t width, uint32_t height, bool vsync);
    nhal_gfx_format (*surface_format)(const nhal_gfx_surface* surface);
    /* Textur gilt bis surface_present(). NHAL_ERR_BUSY = gerade keine frei, später erneut. */
    nhal_status (*surface_acquire)(nhal_gfx_surface* surface, nhal_gfx_texture** out);
    /* Nach dem submit() der Befehlsliste, die in die Textur zeichnet. */
    nhal_status (*surface_present)(nhal_gfx_surface* surface);

    /* ── Erweiterungen von Version 2 (struct_size prüfen) ── */

    /* Ausschnitt oder andere Sicht einer Textur (keine Oberflächen-Textur, kein MSAA). */
    nhal_status (*texture_view_create)(nhal_gfx_texture* texture, const nhal_gfx_view_desc* desc,
                                       nhal_gfx_texture** out);
    /* Ganze Stufe mip eines Layers; Größe der Stufe: max(1, width >> mip). */
    nhal_status (*texture_write_level)(nhal_gfx_texture* texture, uint32_t mip, uint32_t layer, const void* data,
                                       uint32_t bytes_per_row);
    void (*pass_set_stencil_reference)(nhal_gfx_pass* pass, uint32_t reference);
    /* Nur im Compute-Pass mit manual_barriers: Schreibzugriffe davor sind danach sichtbar. */
    void (*pass_barrier)(nhal_gfx_pass* pass);

    nhal_status (*fence_create)(nhal_gfx_fence** out);
    void (*fence_destroy)(nhal_gfx_fence* fence);
    /* Höchstens NHAL_GFX_MAX_FENCES je Befehlsliste; gilt ab dem submit(). */
    void (*commands_signal_fence)(nhal_gfx_commands* commands, nhal_gfx_fence* fence);
    /* NHAL_OK = erreicht, NHAL_ERR_BUSY = noch nicht, NHAL_ERR_INVALID_ARGUMENT = nie abgeschickt. */
    nhal_status (*fence_status)(const nhal_gfx_fence* fence);
    nhal_status (*fence_wait)(const nhal_gfx_fence* fence, uint64_t timeout_ns);
    void (*fence_reset)(nhal_gfx_fence* fence);

    nhal_status (*group_pool_create)(const nhal_gfx_group_pool_desc* desc, nhal_gfx_group_pool** out);
    void (*group_pool_reset)(nhal_gfx_group_pool* pool);
    void (*group_pool_destroy)(nhal_gfx_group_pool* pool);

    nhal_status (*surface_configure_ex)(nhal_gfx_surface* surface, const nhal_gfx_surface_config* config);
    /* Tiefentextur der aktuellen Größe; NULL ohne depth_format. Gilt bis zum nächsten configure. */
    nhal_gfx_texture* (*surface_depth)(nhal_gfx_surface* surface);
    /* Füllt Stufe 1.. aller Layer aus Stufe 0 (linear verkleinert); außerhalb eines Passes.
     * Farbtextur ohne MSAA mit Usage SAMPLED | RENDER_TARGET, keine View. */
    void (*commands_generate_mipmaps)(nhal_gfx_commands* commands, nhal_gfx_texture* texture);
    /* Bits NHAL_GFX_DEPTH_RESOLVE/STENCIL_RESOLVE/RESOLVE_INDEPENDENT; 0 = kein Tiefen-Resolve. Erst nach ready(). */
    uint32_t (*depth_resolve_support)(void);
    /* NHAL_GFX_FORMAT_SUPPORT_*-Bits; 0 = Format gibt es hier nicht. Erst nach ready(). */
    uint32_t (*format_support)(nhal_gfx_format format);
    /* Bits 1u << NHAL_GFX_COLOR_SPACE_*; SRGB ist immer dabei. */
    uint32_t (*surface_color_spaces)(nhal_gfx_surface* surface);
    /* Größter Wert, den der Bildschirm gerade heller zeigt (1.0 = nur SDR); 0 = unbekannt. */
    float (*surface_headroom)(nhal_gfx_surface* surface);
    /* Größter Wert, den der Bildschirm überhaupt heller zeigen kann (1.0 = kein HDR); 0 = unbekannt. */
    float (*surface_potential_headroom)(nhal_gfx_surface* surface);
} nhal_gfx_device_v2;

static inline bool nhal_gfx_has_potential_headroom(const nhal_gfx_device_v2* g) {
    return g && g->struct_size >= offsetof(nhal_gfx_device_v2, surface_potential_headroom) + sizeof g->surface_potential_headroom &&
           g->surface_potential_headroom;
}

static inline const nhal_gfx_device_v2* nhal_get_gfx_device_v2(const nhal_context* ctx) {
    return (const nhal_gfx_device_v2*)nhal_get(ctx, NHAL_FEATURE_GFX_DEVICE, 2u);
}

#ifdef __cplusplus
}
#endif

#endif /* NHAL_FEATURES_GFX_DEVICE_H */
