# Fahrplan

| Phase | Inhalt | Ergebnis |
|---|---|---|
| **0 – Fundament** ✅ | Lizenz, CMake, Katalog-Schema, `nhalgen`, `./nhal` (Plattform- und Feature-Auswahl), Kern, `time.monotonic`, Tests, CI, Guard | baubares Gerüst, erstes Feature auf macOS/Linux/Windows/Web |
| **1 – System** ✅ | `fs.file`, `fs.async_read`, `mem.pool`, `mem.frame`, `thread.scheduler`; Xernel mit xlibc: echte Toolchain, Allocator, Tests in QEMU | ein Werkzeug ohne Fenster läuft nur mit NHAL (`examples/files_minimal`) |
| **2 – Spiele-Pfad** ✅ (macOS, Linux) | `gfx.device` v2 (Metal ✅, WebGPU ✅, Vulkan ✅), `gfx.mesh_shader` (Metal ✅, Vulkan ✅, D3D12 ✅), `gfx.raytracing` (Metal ✅, Vulkan – lavapipe-Fehler, siehe backends/linux), `window.basic` (Cocoa ✅, Web ✅, X11 ✅, Wayland ✅), `input.state` ✅, `input.actions` ✅, `input.gamepad` ✅, `audio.output` ✅, `net.socket_udp` ✅, `sys.shell` ✅ | ein kleines Spiel läuft auf macOS und Linux (`examples/game_input` läuft auf macOS, Linux und im Web) |
| **3 – Windows** ✅ | `gfx.device` (D3D12 ✅, auf WARP geprüft), `gfx.mesh_shader` (D3D12 ✅, SM 6.5 über DXC), `gfx2d.batch` ✅, `gfx.allocator` ✅, `window.basic` (Win32 ✅), `input.gamepad` (XInput), `audio.output` (WASAPI), `net.*` (Winsock ✅), `ipc.local_socket` (Named Pipes ✅), `thread.basic` ✅, `sys.*` ✅. Alle Tests in der CI (`windows-latest`) grün; Audio und Gamepad dort nur ohne Gerät geprüft. `fs.async_*` nutzt feste I/O-Threads, IOCP ist zurückgestellt. `gfx.raytracing` (D3D12 ✅, DXR 1.1 Ray Queries auf WARP geprüft) | alle drei Desktop-Plattformen |
| **3b – Web** ✅ | `fs.*` (virtuelles FS), `gfx.device` (WebGPU), `audio.output` (Web Audio), `input.gamepad`; Tests in headless Chrome (`--browser`) | Spiele-Pfad im Browser |
| **4 – Xernel** ✅ (System) | `time.monotonic`, `sys.info`, `fs.file`, `fs.async_read`, `fs.async_write`, `thread.basic`, `thread.scheduler`, `sys.crash_report`, `ipc.local_socket` (Bytestrom auf Endpunkten und Call/Reply), `net.socket_tcp` (Client und Server über IPv4), `net.socket_udp`, `net.resolve` (DNS über getaddrinfo), `sys.shell` (Nutzerdaten unter `/data`) – alle in QEMU geprüft (Xernel 0.31–0.50) | alle System-Features auf Xernel |
| **5 – v0.1** (erster Tag `0.00.01`) | Doku, Beispiele, Plattform-Matrix vollständig ✅; Tag `0.00.01` gesetzt. Die volle v0.1 folgt mit den restlichen Xernel-Features | erste öffentliche Version |
| **später** | ✅ externe Backends (Katalog-Overlay), ✅ Konsolen-Vorlage (`templates/console_overlay`), `net.*` (✅ `net.socket_tcp`, ✅ `net.resolve` (getaddrinfo), ✅ `net.websocket` (eigener Client über TCP mit wss:// über die TLS-Bibliothek des Systems – SecureTransport, OpenSSL 3, SChannel –, im Web der Browser), ✅ `net.tls` (TLS-Client für beliebige Verbindungen über dieselbe Schicht; TLS 1.3 unter Windows über SCH_CREDENTIALS, unter Linux über OpenSSL; macOS bleibt mit SecureTransport bei TLS 1.2; ✅ Server mit listen/accept, Zertifikat und Schlüssel als PEM – RSA, EC P-256/P-384 –, Handshake nicht blockierend wie beim Client; in Rust `Tls::listen`/`TlsListener`, in C# `Tls.Listen`/`TlsListener`)), `compute.tensor_*` (✅ `compute.tensor_basic`: float32 auf der CPU, überall inkl. Xernel; ✅ `compute.tensor_gpu`: dieselben Rechenarten als Compute-Shader über `gfx.device`; ✅ matmul in Blöcken bzw. 8×8-Kacheln im Gruppenspeicher, Summenreihenfolge unverändert; ✅ sub, div, sigmoid, tanh, gelu, layer_norm, max_last, transpose auf beiden), ✅ statische Bindung (`nhal/nhal_static.h`: `NHAL_STATIC_<FEATURE>` ohne Suche zur Laufzeit), Bindings (✅ Rust und C# für Kern, `time.monotonic`, `sys.info`, `fs.file`, `fs.async_read`, `fs.nworld`, `fs.async_write`, `compute.tensor_basic`, `net.tls`, `net.resolve`, `net.socket_tcp`, `net.socket_udp`, `net.websocket`, `ipc.local_socket`, `proc.spawn`, `sys.crash_report`, `thread.scheduler`, `window.basic`, `input.state`, `input.gamepad`, `input.actions`, `audio.output`, `audio.mixer`, `audio.decode`, `sys.shell`, `text.truetype`, `gfx.device` (vollständig, Oberflächen aus NHAL-Fenstern), `compute.tensor_gpu`, `gfx2d.batch` (mit Texturen und Render-Pass), `ui.basic`, `gfx.allocator` (Heap und Ring), `gfx.mesh_shader`, `gfx.raytracing` (BLAS, TLAS, eigene IDs, Refit), in der CI auf macOS, Linux und Windows, siehe `bindings/`; nicht verpackt: `mem.*` und `thread.basic`, für die Rust und C# eigene Mittel haben) | |

## Als Nächstes (vereinbarte Reihenfolge)

1. ✅ **`gfx.device` v2:** Gruppen mit Layouts (zusätzlich zu Slots),
   Seriennummern für Frames in Flight, MRT, MSAA mit resolve, Scissor,
   Indirect-Draws und -Dispatches, Occlusion- und Zeitstempel-Abfragen,
   Push-Konstanten, Tiefenvergleich, Blend-Arten, Schreibmasken, Drehsinn.
   ✅ Erweiterungen (auf allen vier Backends, Test `gfx3`): Mip-Stufen,
   Array-Layer und Cubemaps; Views (Ausschnitt, Dimension, sRGB-/UNORM-
   Gegenstück) als Bindung, Render-Ziel und Kopierquelle; DEPTH16,
   DEPTH24_STENCIL8, Stencil-Test, Depth-Bias, Tiefentexturen mit
   Vergleichs-Sampler; Oberflächen mit sRGB und mitgeführter Tiefe; Fences,
   Gruppen-Pools, manuelle Barrieren im Compute-Pass.
   ✅ Mip-Stufen erzeugen (`commands_generate_mipmaps`, gemeinsam über Views
   und einen Render-Pass je Stufe). ✅ Anisotrope Filterung
   (`sampler_desc.max_anisotropy`, bis 16, auf allen vier Backends). ✅ MSAA-
   Resolve von Tiefe und Stencil (`depth_resolve`, Modi Sample 0/Min/Max,
   `depth_resolve_support()`): Metal und Vulkan im Pass, D3D12 Tiefe über
   `ResolveSubresourceRegion`; im Web abgelehnt (WebGPU kann es nicht).
   ✅ `gfx.raytracing`: BLAS/TLAS und Ray Queries auf Metal; im Web
   abgelehnt (WebGPU kennt kein Raytracing). ✅ Refit von BLAS und TLAS
   (`allow_update`, `commands_refit_blas`, `build_tlas_ex` mit `refit`) und
   eigene Instanz-IDs (`instance_ids`, 24 Bit) auf Metal, Vulkan und D3D12.
   ✅ AABB-Geometrie mit eigener Intersection im Shader (prozedurale
   Kandidaten in der Ray Query, z. B. Kugeln).
2. ✅ **Audio:** AudioWorklet statt ScriptProcessorNode im Web (ohne
   SharedArrayBuffer); `audio.mixer` (Stimmen, Busse, Biquad-Filter,
   Steuerung ohne Sperren) und `audio.decode` (WAV, FLAC bitgenau, MP3
   Layer III mit Gapless, Ogg Vorbis; eigene Decoder ohne libm, gegen ffmpeg
   geprüft). ✅ Streaming langer Dateien: `audio.decode` dekodiert als Strom
   Block für Block (`stream_open/read/seek`, dieselben Samples wie
   `decode()`), `audio.mixer` spielt Strom-Stimmen aus nachgereichten
   Puffern lückenlos (`stream_play/queue/played`). ✅ Hall je Bus
   (`bus_set_reverb`: Kammfilter und Allpässe, Speicher vom Steuer-Thread).
3. ✅ **Dateien:** `fs.async_write` (ein Schreib-Thread, Reihenfolge wie
   eingereicht, CREATE/TRUNCATE/APPEND/SYNC), `fs.async_read` v2 mit Handles
   (`wait`, `result`) und festgelegten I/O-Threads (`io_threads()`), im Web
   `url:`/`http(s)://` über fetch mit HTTP-Range. ✅ `cancel()` für noch
   nicht ausgeführte Aufträge (im Web bricht es auch ein laufendes fetch
   ab). ✅ `fs.nworld` – Container mit sortiertem Index und CRC-32C (Kopf,
   Index, jeder Teil), eine Schicht über `fs.async_read` (Lesen, im Web auch
   von URLs) und `fs.file` (Schreiben); prüft alle Werte, mit Fuzzing getestet.
4. ✅ **2D und UI:** `gfx2d.batch` – Sprites (Drehung, Drehpunkt),
   Rechtecke, Tilemaps mit Culling, Text mit eingebauter 5×8-Schrift (ASCII,
   Umlaute, ß, °, €) und eigenen Bitmap-Schriften, freie Dreiecke mit Textur
   und Clip-Rechteck als Gerät für Immediate-Mode-UIs; plattformunabhängig auf
   `gfx.device`. `examples/game_input` zeigt damit ein HUD.
   ✅ `ui.basic`: eigenes Immediate-Mode-Toolkit auf `gfx2d.batch` (Fenster
   zum Ziehen, Text, Button, Checkbox, Radio, Slider, Textfeld mit UTF-8,
   Fortschritt, Trennlinie, `same_line`, Auswahlliste, Scrollen von Fenstern
   und Listen mit dem Mausrad, Baumknoten, auswählbare Zeilen, Tabellen mit
   Kopfzeile und festen oder verteilten Spalten); Eingaben reicht die App pro
   Frame herein. ✅ `text.truetype`: TrueType- und OpenType-Schriften (glyf,
   auch zusammengesetzte Glyphen; CFF mit Type-2-Charstrings, auch
   CID-Schriften; cmap 4/12; Kerning aus GPOS bzw. 'kern') mit eigener
   Rasterung mit Kantenglättung und Atlas für `gfx2d.batch`; `ui.basic`
   übernimmt sie mit `set_font`. Gegen fontTools geprüft (Grenzen, Flächen,
   Kerning). ✅ Shaping über GSUB (`shape()`: Ligaturen, Kontext-Regeln,
   Mehrfach-Ersetzungen, Lookup-Flags mit GDEF; bei 218 Schriften Glyph für
   Glyph wie HarfBuzz, sofern die Schrift kein `morx` hat und keine
   Normalisierung nötig ist). ✅ CFF2 und Variationen (`axes()`,
   `set_variation()`: fvar, avar, blend/vsindex über den ItemVariationStore,
   HVAR-Breiten; bei SFIndia an neun Achsenpunkten Glyph für Glyph wie
   fontTools, auch mit zusätzlichem avar). ✅ `gvar` für TrueType-Umrisse
   (Punktlisten, Interpolation, Phantom-Breiten, Teil-Versatz; SFNS mit vier
   Achsen, New York und STIX Two Glyph für Glyph wie fontTools) und
   zusammengesetzte Glyphen mit Punkt-Anbindung. ✅ Unicode-Normalisierung vor
   GSUB (zerlegen, Marks ordnen, zusammensetzen; Tabellen aus
   `tools/unicode_data.py`), unsichtbare Zeichen fallen weg, `cmap`-Wahl wie
   HarfBuzz mit Symbol-Spiegelung; bei 369 Systemschriften und 41 Texten
   Glyph für Glyph wie HarfBuzz, außer Schriften mit `morx` und zwei
   Windows-Schriften auf der GDEF-Sperrliste von HarfBuzz. ✅ Formen für
   Verbindungsschriften (Arabisch, Syrisch, N'Ko, Mongolisch, Mandäisch,
   Adlam …: Joining_Type aus ICU, Zustandsmaschine und Feature-Stufen wie
   HarfBuzz; bei 22 Schriften und 42 Texten Glyph für Glyph gleich). ✅
   Indische Schriften (Devanagari, Bengali, Gurmukhi, Gujarati, Oriya, Tamil,
   Telugu, Kannada, Malayalam; Silben, Basis, Reph, linke Matras, Masken und
   Feature-Stufen wie HarfBuzz, altes und neues Schema, Dotted Circle,
   Vokal-Einschränkungen) und Graphem-Cluster wie HarfBuzz; bei 39 Schriften
   und 123 Texten Glyph für Glyph und Cluster für Cluster gleich. ✅ Arabische Ersatzformen ohne
   GSUB-Formen (Präsentationsformen der cmap, Lam-Alef und weitere
   Ligaturen wie HarfBuzz; hilft auch den macOS-Schriften, die nur `morx`
   haben) und Mark-Klassen ohne GDEF aus Unicode; bei 15 Schriften
   (ohne `morx`) Glyph für Glyph und Cluster für Cluster gleich. ✅
   MCM-Umordnung (Hamza & Co. an den Anfang der Mark-Folge) und Cluster
   beim Entfernen unsichtbarer Zeichen wie HarfBuzz; Arabisch & Co. bei 22
   Schriften Glyph für Glyph und Cluster für Cluster gleich. ✅ Khmer
   (Silben, Coeng + Ro vor der Basis, linke und geteilte Vokalzeichen,
   Robat, Masken und Feature-Stufen, Dotted Circle wie HarfBuzz 15) und
   Joiner beim Abgleich wie HarfBuzz (ZWJ im Kontext immer übersprungen,
   sonst je nach Feature; CGJ nur, wo er keine Umordnung verhindert); bei
   2 Khmer-Schriften mit 702 Texten und 7368 Kategorienfolgen sowie bei
   Latein, Arabisch und Devanagari (rund 53 000 Zeilen) Glyph für Glyph und
   Cluster für Cluster gleich, außer den Schriften auf der GDEF-Sperrliste.
   ✅ Myanmar (Schriften mit `mym2`: Silben, Kinzi hinter die Basis,
   Medial Ra und linke Vokalzeichen davor, Positionen und Feature-Stufen
   wie HarfBuzz 15, Dotted Circle ohne Glyphenklasse); bei 2 Schriften mit
   626 Texten und 22 278 Kategorienfolgen Glyph für Glyph und Cluster für
   Cluster gleich (die macOS-Schriften mit `morx` ausgenommen). ✅ USE
   (Universal Shaping Engine für Balinesisch, Javanisch, Tibetisch,
   Mongolisch, N'Ko, Adlam, Chakma und rund 90 weitere Schriften: Kategorien
   aus Unicode, Silben, rphf/pref-Erkennung, Umordnung, Formen nach Silben
   oder wie Arabisch, Dotted Circle wie HarfBuzz 15) und Richtungs-Features
   (ltra/ltrm, rtla); bei 46 Noto-Schriften mit 21 600 Texten bis auf 65
   gleich (Zeichen, deren Kategorie nur in Microsofts Zusatzliste steht,
   und Vokal-Einschränkungen außerhalb der indischen Schriften), bei
   rund 61 000 Kategorienfolgen Glyph für Glyph und Cluster für Cluster
   gleich.
5. ✅ **System:** `sys.info` (OS, Architektur, CPU, Kerne, RAM), ✅ `sys.process`
   (belegter Arbeitsspeicher des eigenen Prozesses; macOS, Linux, Windows),
   `sys.crash_report` (Signal-Handler auf eigenem Stack, Stack-Abzug,
   Kette zu früheren Handlern, `previous()` beim nächsten Start; Web über
   Fehlerereignisse und localStorage), `thread.basic` (Threads mit Namen,
   Mutex, Bedingung mit Zeitlimit), `ipc.local_socket` (Unix-Domain-Sockets,
   nicht blockierend, `wait`) und `gfx.allocator` (Heap mit verzögertem
   Freigeben, Ring pro Frame) über `gfx.device`. Auf macOS, Linux
   und Windows bzw. im Web, wo es geht. ✅ Minidumps unter Windows
   (MiniDumpWriteDump neben dem Bericht). ✅ Core-Dumps steuern (`set_core_dump`, `core_dump_info`: RLIMIT_CORE,
   core_pattern bzw. kern.corefile; unter Windows der Minidump).

Damit ist die vereinbarte Reihenfolge abgearbeitet. Linux ist seither
nachgezogen (Vulkan, X11, ALSA, evdev; siehe `backends/linux/README.md`). Windows
ist ebenfalls fertig und läuft in der CI grün (siehe
`backends/windows/README.md`). Xernel hat alle System-Features (Phase 4) und die Netz-Grundlagen (TCP-Client
und -Server, UDP, DNS; nur IPv4).

## Produktcode ohne Plattform

Grundsatz: Das Produkt spricht nur mit NHAL, nie mit Betriebssystem oder
Hardware. Kein POSIX-, Win32-, Metal- oder Web-Sonderpfad im Produktcode.

- ✅ **Hauptschleife:** `window.basic` `run(frame, done, user)` taktet überall
  gleich (im Web über den Browser, sonst eigene Schleife). `examples/game_input`
  kommt damit ohne `emscripten_*`, `usleep` und `Sleep` aus.
- ✅ **Oberfläche für ein Fenster:** `nhal_gfx_window_surface()`
  (`nhal/features/gfx/window_surface.h`) statt `window.native()` plus
  `surface_create` mit NSView, HWND oder Canvas-Selektor.
- ✅ **Tastencodes:** `nhal_key_event.native` ist als reine Diagnose
  gekennzeichnet; Programme werten `key` aus.
- **Shader (entschieden 2026-12-09): Slang als Eingabe, übersetzt zur Bauzeit.**
  Das Produkt schreibt `.slang`; `./nhal shader` erzeugt mit `slangc` MSL,
  HLSL, SPIR-V und WGSL samt Einstiegspunkten und Workgroup-Größen aus der
  Reflexion, als C-Header oder Einzeldateien (siehe docs/shaders.md).
  Fassungen pro API von Hand bleiben möglich.
  ✅ Probelauf: Compute, Render mit zwei Farbzielen, Mesh-Shader und Ray
  Queries aus Slang liefern auf Metal dieselben Ergebnisse wie die
  handgeschriebenen Shader (Test `slang`). ✅ Metal übersetzt MSL mit
  `NHAL_ENTRY_`-Abschnitten je Einstiegspunkt (nötig für Mesh-Shader aus Slang).
  ✅ `include/nhal/shader/nhal.slangh` (Bindungen, Push-Konstanten), ✅
  `./nhal shader`. ✅ CI-Job `shaders`: feste Slang-Version mit Prüfsumme,
  Header neu erzeugen und vergleichen. ✅ Rust `ShaderSource::from_files`, C#
  `ShaderSource.FromFiles` für die Ausgaben von `--files-out`. ✅ Bindungslisten
  (Gruppe, Slot, Art, Dimension) und Konstanten-Größe aus der Reflexion im
  Header; der Test `slang` baut seine Pipelines damit.
- **Grenzen für Deferred-Renderer (2026-12, `gfx.device` v2 direkt geändert):**
  ✅ bis zu 8 Farbziele (`NHAL_GFX_MAX_COLOR_TARGETS`), dazu die Bytes aller
  Ziele je Pixel nach der WebGPU-Regel (`info().max_color_bytes_per_sample`;
  Apple ab A11 64, WebGPU so viel der Adapter hat). ✅ Slots 0..31: Puffer
  0..25, Sampler 0..15, Texturen 0..31; Metal-Vertexpuffer liegen jetzt auf
  `[[buffer(26 + i)]]`. ✅ Formate R16_FLOAT, RG16_FLOAT, RGBA16_UNORM (im Web
  nur mit `texture-formats-tier1`) und `format_support()` je Format. ✅ Test
  `gfx_limits` (Slang): G-Buffer mit fünf Zielen, Lighting mit 12 Texturen,
  12 Samplern und Ausgabe auf Slot 20.
  ✅ `gfx.buffer_address`: GPU-Adressen von Puffern für Zeiger in Shadern
  (Metal ab macOS 13 mit `pass_use` über `useResource`, Vulkan mit
  bufferDeviceAddress; D3D12 und Web abgelehnt). ✅ `gfx.atomics64`: Min/Max
  auf uint64 (Metal ab Apple8, Vulkan, D3D12 ab SM 6.6 über DXC; Web
  abgelehnt), in Slang über `nhal_atomic_max_u64`/`nhal_atomic_min_u64`.
  ✅ `// nhal: targets msl spirv` beschränkt `./nhal shader` auf Ziele.
  ✅ Test `gfx_address`: Zeiger aus einer Tabelle (wie vertexAddr/indexAddr)
  und 64-Bit-Min/Max; Rust und C# angebunden.
  ✅ HDR an der Oberfläche: `nhal_gfx_surface_config` hat jetzt `struct_size`
  und `color_space` (SRGB oder EXTENDED_LINEAR: RGBA16_FLOAT, linear, 1.0 =
  SDR-Weiß); `surface_color_spaces()` und `surface_headroom()`. Metal über EDR
  (Headroom vom Bildschirm), D3D12 über scRGB, Vulkan mit
  VK_EXT_swapchain_colorspace, wo der Treiber es anbietet; Web abgelehnt
  (WebGPU-Canvas kennt keinen linearen Farbraum). Rust `ColorSpace`,
  `Surface::supports`/`headroom`; C# `ColorSpace`, `GpuSurface.Supports`/`Headroom`.
- **SDL ersetzen (2026-12):** ✅ `window.basic` hinten angehängt:
  `set_relative_mouse` (Zeiger fangen; macOS CGAssociateMouse, Windows Raw
  Input mit ClipCursor, X11 Grab und Rücksprung, Wayland relative-pointer und
  pointer-constraints, Web Pointer Lock), `set_fullscreen`/`fullscreen`
  (randlos, Desktop-Auflösung), `raise`, `set_position` mit
  `NHAL_WINDOW_CENTERED`; Rust und C# angebunden.
- **SDL ersetzen, Gamepad (2026-12):** ✅ `input.gamepad` hinten angehängt:
  `features`, `rumble` (zwei Motoren mit Dauer; macOS Core Haptics,
  Windows XInput, Linux FF_RUMBLE, Web vibrationActuator) und
  `trigger_resistance` (DualSense unter macOS, sonst UNSUPPORTED). Der
  Linux-Test spielt über uinput selbst den Treiber und prüft Stärken und
  Dauer (in der CI auf dem Runner mit echtem /dev/uinput). Rust und C#
  angebunden.
- **SDL ersetzen, Fenster im Hintergrund (2026-12):** ✅
  `NHAL_WINDOW_NO_ACTIVATE` (Anlegen, show, raise ohne Fokusraub; macOS ohne
  Dock-Symbol, X11 über _NET_WM_USER_TIME). macOS-Vollbild jetzt sofort und
  ohne eigenen Space wie unter Windows; randlose Fenster bekommen unter macOS
  den Tastatur-Fokus (eigene NSWindow-Unterklasse).
- **Ohne native Handles (2026-12):** ✅ `NHAL_GFX_SURFACE_WINDOW` mit
  `nhal_gfx_window_ref` – Oberfläche direkt aus der NHAL-Fenster-ID, das
  native Objekt holt `gfx.device` selbst über `window.basic`. Rust
  (`Gpu::surface`) und C# (`CreateSurface`) nutzen nur noch diesen Weg;
  `gfx_window_test` malt und liest zurück.
- **Eingabemethoden, Kandidatenfenster (2026-12):** ✅ `window.basic`
  `set_text_input_rect` (hinten angehängt, `nhal_window_has_text_rect`):
  Kandidaten für Japanisch, Chinesisch, Koreanisch am Textcursor – macOS über
  `firstRectForCharacterRange` (im Test zurückgelesen), Windows über
  `ImmSetCandidateWindow` (im Test zurückgelesen), X11 `XNSpotLocation`,
  Wayland `set_cursor_rectangle`, Web über das unsichtbare Textfeld.
  ✅ `ui.basic` `text_cursor` liefert dafür den Cursor des fokussierten
  Textfelds. Rust und C# angebunden.
- **Programme starten (2026-12):** ✅ `proc.spawn` v1 – startet andere
  Programme ohne Shell (Argumente einzeln, UTF-8), mit Arbeitsordner,
  Änderungen an der Umgebung und Leitungen für Ein- und Ausgabe (nicht
  blockierend, mit `wait` auf Ausgabe und Ende) oder Ausgabe an eine Datei.
  Das Programm läuft mit seinen Kindern in einer Gruppe: `terminate` trifft
  alle, `close` und `nhal_shutdown` beenden sie, außer mit `KEEP_RUNNING`.
  macOS/Linux über `posix_spawn` mit eigener Prozessgruppe, Windows über
  `CreateProcessW` im Job-Objekt (endet dort auch beim Absturz der App).
  Web abgelehnt, Xernel seit dem Block „System-Lücken“ ohne Leitungen. `proc_test`
  prüft mit einem eigenen Hilfsprogramm Argumente, Umgebung, Leitungen,
  Exit-Codes, Enkel und Fehlerwege. Rust und C# angebunden.
- **Fensterzustand und Tastennamen (2026-12):** ✅ `window.basic`
  `set_state`/`state` (hinten angehängt, `nhal_window_has_state`): normal,
  maximiert, minimiert – auch aus dem maximierten Zustand zurück; bei einem
  versteckten Fenster gilt der Wunsch ab `show(true)` (Start maximiert ohne
  Flackern). macOS zoom/miniaturize, Windows ShowWindow bzw.
  SetWindowPlacement, X11 über EWMH, Wayland über xdg_toplevel bzw. libdecor,
  Web nur normal. ✅ `key_name` (`nhal_window_has_key_name`): Beschriftung
  einer Taste im aktuellen Layout für Menüs zum Belegen von Tasten (deutsch:
  `NHAL_KEY_Y` → "Z"), sonst feste englische Namen – macOS UCKeyTranslate,
  Windows ToUnicodeEx, X11/Wayland xkbcommon, Web
  `navigator.keyboard.getLayoutMap`. Rust und C# angebunden (dazu die
  Zwischenablage).
- **Mikrofon (2026-12):** ✅ `audio.input` v1 – Geräte auflisten, Standard- oder
  bestimmtes Gerät öffnen, aufnehmen und Samples ohne Blockieren aus einem
  Ringpuffer abholen (Standard 48 kHz Mono), Berechtigung abfragen und
  anfragen; ohne Erlaubnis nimmt `start` nie still auf. macOS AudioQueue und
  AVCaptureDevice, Windows WASAPI, Linux ALSA, Web getUserMedia mit
  AudioWorklet, Xernel geplant (braucht einen Audio-Treiber). Im Browser mit
  künstlichem Mikrofon und unter Linux mit einem Ton aus einer Datei geprüft.
  Noch kein Echo- oder Rauschfilter. Rust und C# angebunden.
- **Speicher auf macOS (2026-12):** ✅ Alle Metal- und Fensterfunktionen haben
  einen eigenen Autorelease-Pool; Apps ohne Pool auf dem Hauptthread verloren
  vorher je Bild Befehlspuffer und Encoder. `mac_pool_test` misst das.
- **System-Lücken (2026-12):** ✅ `fs.file` hinten angehängt
  (`nhal_fs_file_has_ext`): Ordner festschreiben (`sync_dir`), Rechte lesen
  und setzen, symbolische Links anlegen, lesen, erkennen, Dateisperren
  (macOS/Linux flock beratend, Windows LockFileEx verbindlich; Xernel und
  Web lehnen Rechte, Links bzw. Sperren mit Grund ab). ✅ `net.poll` v1:
  auf viele TCP- und UDP-Sockets zugleich warten, von einem anderen Thread
  aufweckbar (poll bzw. WSAPoll mit eigener Weckleitung). ✅ `sys.random` v1:
  sichere Zufallsbytes und gleichverteilte Zahlen (arc4random, getrandom,
  BCryptGenRandom, crypto.getRandomValues). ✅ `time.calendar` v1: Datum und
  Uhrzeit in UTC und Ortszeit mit Versatz, Umrechnung aus Feldern.
  ✅ `sys.stop_request` v1: Bitten ums Beenden (SIGTERM, SIGINT, SIGHUP;
  Windows Strg+C, Konsole schließen, Abmelden, Herunterfahren) als Bits
  abholen oder darauf warten. ✅ `sys.library` v1: Bibliotheken zur Laufzeit
  laden (dlopen, LoadLibraryExW). ✅ `net.http` v1: HTTP/1.1-Client mit
  https://, chunked, Weiterleitungen auf Wunsch, Inhalt Stück für Stück mit
  Gegendruck; Web über fetch. ✅ `proc.spawn` hinten angehängt
  (`nhal_proc_has_pty`): Pseudo-Terminal mit Größe und `resize`
  (posix_openpt, Windows ConPTY ab 1809). ✅ `proc.spawn` auf Xernel über
  `xernel_spawnv` (ohne Leitungen). ✅ Xernel-Toolchain auch für AArch64;
  alle Testprogramme laufen dort in QEMU.

## Offene Designfragen

- ✅ **Wayland, zweite Stufe:** eigenes Backend (xdg-shell, xkbcommon,
  xdg-decoration, HiDPI), ✅ Datei-Drops (wl_data_device, text/uri-list) und
  Touch (wl_touch), ✅ Eingabemethoden über text-input-v3 (fertiger Text und
  Komposition), ✅ Stift über tablet-v2 (Druck, Neigung, Radierer, Tasten;
  dazu Mausereignisse wie auf dem Mac), ✅ Rahmen auf GNOME über libdecor
  (zur Laufzeit geladen, nur wenn der Compositor keine Rahmen zeichnet; in
  der CI unter weston erzwungen geprüft). ✅ Datei-Drops auch unter X11
  (XDND, in der CI mit dem Test als Quellprogramm geprüft).
- ✅ **Statische Bindung, zweite Stufe:** entschieden für LTO statt fester
  Symbolnamen in allen Backends. Gemessen (clang -O2, macOS): ohne LTO bleibt
  ein indirekter Sprung über die Tabelle, mit LTO wird
  `NHAL_STATIC_TIME_MONOTONIC->now_ns()` vollständig eingebettet (direkter
  `clock_gettime`-Aufruf). Schalter: `./nhal build --lto` bzw. `NHAL_LTO=ON`.
- ✅ **Mehrere Versionen gleichzeitig:** Ein Backend bietet neben der aktuellen
  Tabelle ältere an (Katalog `older = N`, Symbol `nhal_older_<feature>`),
  `nhal_init` akzeptiert sie im Manifest und `nhal_get` liefert jede davon;
  `nhal_feature_impl` bleibt unverändert (siehe docs/catalog.md).
