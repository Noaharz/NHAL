# Bindings

Dünne Hüllen um die C-Schnittstelle. Sie folgen demselben Modell wie C:
Features mit Version anfordern, Kontext starten, Funktionstabellen einmal
holen. Höchstens ein aktiver Kontext pro Prozess.

Abgedeckt sind bisher der Kern, `time.monotonic`, `sys.info`, `sys.process`
(belegter Arbeitsspeicher), `fs.file`
(Dateien und Ordner, auch Ordner festschreiben, Rechte, Links und Sperren), `fs.async_read` und `fs.async_write` (blockierend
verpackt), `fs.nworld`
(Container lesen und schreiben), `compute.tensor_basic` (float32-Tensoren,
auch die später angehängten Rechenarten – geprüft über `struct_size`),
`net.tls` (TLS-Client), `net.resolve` (Namen auflösen), `net.socket_tcp`
(TCP-Server und -Verbindungen, nicht blockierend mit `wait`),
`net.socket_udp` (Datagramme), `net.websocket` (Client, ws:// und wss://),
`net.poll` (viele Sockets zugleich, aus anderem Thread weckbar; in Rust
`add_*` als `unsafe`, weil der Socket vor dem Schließen ausgetragen werden
muss), `net.http` (HTTP/1.1-Client mit https://, chunked, Weiterleitungen),
`sys.random` (sichere Zufallszahlen; in C# `SecureRandom`), `time.calendar`
(Datum und Uhrzeit in UTC und Ortszeit), `sys.stop_request` (Bitten ums
Beenden), `sys.library` (Bibliotheken zur Laufzeit laden),
`proc.spawn` (auch mit Pseudo-Terminal und `resize`),
`ipc.local_socket` (lokale Verbindungen zwischen Prozessen), `sys.crash_report`
(Berichte schreiben und finden, Speicherabzüge), `thread.scheduler`
(Aufgaben mit Abhängigkeiten und Prioritäten; Rust-Closures bzw.
C#-`Action`, ein Panic bzw. eine Ausnahme bleibt in der Aufgabe),
`window.basic` (Fenster und alle Ereignisarten, `push_event`, `inject_key`,
`run`; ohne `native`, weil Produktcode keine OS-Handles braucht; macOS: nur im
Hauptthread, darum läuft der Rust-Test ohne Test-Harness), `input.state`,
`input.gamepad` und `input.actions` (Zustand mit Flanken, Gamepads, Aktionen
mit Standardbelegung), `audio.output` (Render-Funktion als Closure bzw.
Delegate) und `audio.mixer` (Stimmen, Busse, Filter, Hall, Ströme; Sounds und
Puffer bleiben gehalten bzw. angeheftet, solange der Mischer sie lesen kann),
`audio.decode` (WAV, FLAC, MP3 und Ogg
Vorbis zu float-PCM, auch als Strom mit `seek`), `sys.shell`
(Programm-, Ressourcen- und Nutzerdaten-Ordner, im System öffnen) und
`text.truetype` (laden, Maße, rastern, `shape`, Achsen und Variationen;
`bake` nicht, das braucht `gfx.2d`) sowie `gfx.device`:
der Compute-Weg (Gerät, Puffer, Shader, Compute-Pipelines, Befehlslisten,
Dispatch, Kopie, Zurücklesen) und der Render-Weg (Texturen, Sampler,
Render-Pipelines mit Vertex-/Index-Puffern, Slot-Bindungen, Push-Konstanten,
Tiefe, MSAA-Auflösen, Oberflächen), dazu Gruppen (Layouts zählen Verweise, damit
Pipelines und Gruppen sie am Leben halten), Fences, Mip-Stufen samt Erzeugen,
Views und `write_level`, Abfragen (Occlusion, Zeitstempel), Indirect-Draws und
-Dispatches, Gruppen-Pools (in Rust leihen Pool-Gruppen den Pool, `reset`
geht erst, wenn keine mehr lebt), Stencil, MRT mit Schreibmaske, Vergleichs-
und anisotrope Sampler, gemappte Puffer und Tiefentexturen der Oberfläche.
Damit ist die ganze Funktionstabelle von `gfx.device` verpackt. `gfx.allocator` liefert Heaps und
Ringe; ihre Bereiche (`GpuRange`) zeigen auf Blockpuffer, die dem Allokator
gehören, und lassen sich wie normale Puffer kopieren und binden. `gfx.mesh_shader`
erzeugt normale Pipelines und zeichnet mit `draw` im Render-Pass;
`gfx.raytracing` baut BLAS und TLAS (Dreiecke oder Boxen, eigene IDs, Refit)
und bindet die TLAS in Compute- oder Render-Pässe. Eine TLAS hält die BLAS
ihres letzten Baus am Leben. Beide sind optional: ohne fähige GPU fehlen sie,
und die Tests melden den Grund. Slang-Shader (siehe docs/shaders.md) laden
`ShaderSource::from_files` bzw. `ShaderSource.FromFiles` aus den Dateien von
`./nhal shader --files-out`. Eine Oberfläche entsteht direkt aus einem
NHAL-Fenster; das native Objekt dahinter bleibt in NHAL. In Rust leiht ein
`Frame` die Oberfläche, `present` verbraucht ihn – erst nach dem Abschicken. Ein Shader bekommt die Quelltexte der Sprachen,
die er anbietet; das Backend nimmt seine. Freigeben wartet die abgeschickte
Arbeit ab, damit die GPU nie freigegebenen Speicher liest. Darauf baut
`compute.tensor_gpu` auf (Tensoren im GPU-Speicher, Rechenarten werden in eine
Befehlsliste aufgezeichnet; Ziel und Quelle müssen verschiedene Tensoren sein)
und `gfx2d.batch` (Rechtecke, Sprites, Tilemaps, Text, freie Dreiecke) mit
Texturen, Render-Pass und Textur-Kopie aus `gfx.device`. In Rust bleibt der
Batch nach `end` geliehen, bis die Befehlsliste abgeschickt ist; so prüft der
Compiler die Regel „abschicken vor dem nächsten `end`“. `ui.basic` (Fenster,
Buttons, Checkboxen, Slider, Textfelder, Listen, Bäume, Tabellen) übernimmt
seinen Batch; so leben Batch und Schriften sicher so lange wie die UI. Weitere
Features kommen nach demselben Muster dazu (rohe Struktur mit gleichem
Layout + sichere Hülle).

## Rust (`bindings/rust`)

Keine Abhängigkeiten. `build.rs` baut NHAL mit CMake und linkt die statische
Bibliothek samt Plattform-Abhängigkeiten (aus `nhal_link.txt`, das CMake
schreibt). `NHAL_MANIFEST=pfad/nhal.toml` wählt die Features.

```sh
cd bindings/rust && cargo test
```

```rust
let ctx = nhal::Context::new(&[nhal::Request::required::<nhal::TimeMonotonic>()])?;
let t = ctx.clock().unwrap().now_ns();
```

## C# (`bindings/csharp`)

.NET 8, P/Invoke gegen die gemeinsame Bibliothek `nhal_shared`
(`-DNHAL_BUILD_SHARED=ON`). Fehler kommen als `NhalException` mit `Code`,
`Feature` und `Reason`.

```sh
cmake -S . -B build/shared -DNHAL_BUILD_SHARED=ON && cmake --build build/shared --target nhal_shared
cd bindings/csharp && NHAL_LIB_DIR=../../build/shared dotnet run --project Nhal.Test
```

```csharp
using var ctx = new Nhal.Context(Nhal.Request.Need("time.monotonic", 1));
var t = ctx.Clock!.NowNs;
```

## Geprüft

Beide Testprogramme laufen in der CI (Job `bindings`) auf macOS, Linux und
Windows, mit dem kleinen Manifest `bindings/nhal.toml`. Web noch nicht.
`testdata/nhal_test.ttf` ist eine winzige variable Testschrift (eine Glyphe,
Achse `wght`), mit fontTools erzeugt.
