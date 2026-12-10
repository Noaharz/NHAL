# Windows-Backends

> Stand: alle Tests laufen in der CI (`windows-latest`, x86_64, MSVC) grün.
> Grafik läuft dort auf WARP (Software): Compute, Render, Texturen,
> Oberflächen, MRT, MSAA, Indirect, Occlusion, Zeitstempel, `gfx2d` und
> Mesh-Shader.
> Nicht geprüft: echte GPUs, ARM64, Audio und Gamepads mit Gerät (der
> CI-Rechner hat keins), Mehrfachmonitore mit verschiedenen DPI.

| Feature | Umsetzung |
|---|---|
| `window.basic` | Win32. Tasten nach Scancode (physische Lage), Text aus `WM_CHAR`, Per-Monitor-DPI (Größen in Punkten). Noch ohne Datei-Drops, Touch, Stift und IME-Vorschau. |
| `gfx.device` | Direct3D 12: erste Hardware-GPU, sonst WARP. HLSL (Shader-Modell 5.1) übersetzt `d3dcompiler_47.dll` zur Laufzeit. Oberflächen über DXGI-Swapchains (`FLIP_DISCARD`, BGRA8). |
| `gfx2d.batch`, `gfx.allocator` | plattformunabhängig über `gfx.device`. |
| `gfx.mesh_shader` | Amplification- und Mesh-Shader (Shader-Modell 6.5). HLSL übersetzt DXC zur Laufzeit; `dxcompiler.dll` und `dxil.dll` (Windows-SDK, `bin\<version>\x64`) müssen neben der App oder im Suchpfad liegen, sonst meldet `nhal_init` den Grund. Höchstens 128 Threads je Gruppe. |
| `gfx.raytracing` | Inline-Raytracing (DXR 1.1, Ray Queries) mit DXC (`cs_6_5`); TLAS als Root-SRV auf `t<slot>`. Auf WARP in der CI geprüft. |
| `gfx.atomics64` | Shader-Modell 6.6: `InterlockedMin`/`InterlockedMax` auf `uint64_t`. Solange das Feature läuft, übersetzt DXC alle Compute-Shader (`cs_6_6`). |
| `gfx.buffer_address` | abgelehnt: HLSL kennt keine Zeiger auf Puffer. |
| `audio.output` | WASAPI Shared Mode, ereignisgesteuert, float32; Windows rechnet Rate und Format um. |
| `input.gamepad` | XInput (bis zu vier Geräte), `xinput1_4.dll` zur Laufzeit geladen. |
| `net.socket_udp` | Winsock 2, nicht blockierend; `WSAEMSGSIZE` wird zu `truncated`. |
| `ipc.local_socket` | Named Pipes `\\.\pipe\nhal-<name>` im Modus `PIPE_NOWAIT`. |
| `thread.basic` | Win32-Threads, `SRWLOCK`, `CONDITION_VARIABLE`. |
| `sys.info`, `sys.shell`, `sys.crash_report` | `RtlGetVersion` u. a.; `%APPDATA%`, `ShellExecuteW`; `SetUnhandledExceptionFilter` mit Kette zum früheren Filter, dazu ein Minidump (`<bericht>.dmp`). |
| `fs.*`, `time.monotonic` | Win32 (`backends/windows/fs`, `backends/windows/time`). |

## HLSL-Regeln (D3D12)

- Ein Quelltext mit mehreren Einstiegspunkten. NHAL setzt `NHAL_STAGE_VERTEX`,
  `NHAL_STAGE_FRAGMENT` bzw. `NHAL_STAGE_COMPUTE` und `NHAL_ENTRY_<entry>`,
  für Compute `NHAL_WORKGROUP_SIZE` für `[numthreads(NHAL_WORKGROUP_SIZE)]`.
- Register = Slot, `space` = Gruppe: `b` Uniform, `t` Lesen bzw. Textur,
  `u` Schreiben, `s` Sampler. Push-Konstanten: `register(b0, space3)`.
- Puffer sind Root-Deskriptoren: `(RW)StructuredBuffer` oder
  `(RW)ByteAddressBuffer`, keine typisierten `Buffer<…>`.
- Vertex-Attribut `location n` hat die Semantik `TEXCOORDn`.
- Texturen mit mehreren Layern liest der Shader als `Texture2DArray`, auch
  über eine 2D-View auf einen einzelnen Layer (D3D12 kennt für `Texture2D`
  keinen Layer). Cube-Views sind `TextureCube`, Tiefentexturen `Texture2D<float>`
  mit `SamplerComparisonState`.
- Unterschied: `SV_InstanceID` zählt ab 0, auch mit `first_instance`.

## Zustände (beschrieben, nicht versteckt)

Jede Befehlsliste beginnt und endet mit allen Ressourcen in `COMMON`.
Dazwischen setzt NHAL vor jeder Nutzung den nötigen Übergang; lesende
Puffer-Nutzungen teilen sich `GENERIC_READ`. Nach jedem Dispatch und am Ende
jedes Passes steht eine UAV-Barriere. Das ist korrekt und einfach, aber nicht
die schnellste Lösung.

## Umgebung

- `NHAL_D3D12_WARP=1` erzwingt WARP (Software).
- `NHAL_D3D12_DEBUG=1` schaltet die Debug-Schicht ein (optionales
  Windows-Feature „Grafiktools“); Fehler landen in `take_error()`.
