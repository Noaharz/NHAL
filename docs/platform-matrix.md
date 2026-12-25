# Plattform-Matrix

> Generiert von tools/nhalgen – nicht von Hand ändern. Quelle: `catalog/`.

Legende: **nativ** = eigenes Backend · **emuliert** = Ersatz mit beschriebenen
Unterschieden · **geplant** = vorgesehen, Backend fehlt noch · **abgelehnt** = gibt
es dort nicht (Build/Start bricht mit Grund ab) · **extern** = Backend außerhalb
dieses Repos · *(kursiv)* = Feature ist noch ein Entwurf · – = kein Eintrag.

| Feature | Version | Status | macOS (Apple Silicon) | Windows | Linux | Xernel | Web (WebAssembly) | Konsolen |
|---|---|---|---|---|---|---|---|---|
| `audio.decode` – Audiodateien im Speicher zu float-PCM (WAV, FLAC, MP3, Ogg Vorbis) | 1 | experimental | nativ | nativ | nativ | nativ | nativ | nativ |
| `audio.input` – Aufnahme vom Mikrofon (Float-Samples, ohne Blockieren abholen) mit Geräteliste und Berechtigung | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `audio.mixer` – Stimmen, Busse und Biquad-Filter in reinem C (Steuerung ohne Sperren) | 1 | experimental | nativ | nativ | nativ | nativ | nativ | nativ |
| `audio.output` – Ausgabe auf das Standard-Audiogerät (Float-Samples per Render-Funktion) | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `compute.tensor_basic` – Rechenarten auf float32-Tensoren (CPU): matmul in Blöcken, elementweise mit Broadcast, Aktivierungen, softmax, layer_norm, Reduktionen | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `compute.tensor_gpu` – Tensor-Rechenarten wie compute.tensor_basic, aber auf der GPU (Compute-Shader über gfx.device) | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `fs.async_read` – Dateibereiche asynchron lesen – Abholen per poll() oder Handle (wait/result); im Web auch HTTP-Range | 2 | experimental | nativ | nativ | nativ | nativ | emuliert | extern |
| `fs.async_write` – Dateien asynchron schreiben – genau ein Schreib-Thread, Reihenfolge wie eingereicht | 1 | experimental | nativ | nativ | nativ | nativ | emuliert | extern |
| `fs.file` – Dateien und Ordner, synchron (öffnen, lesen, schreiben, suchen, auflisten, atomar umbenennen, Ordner festschreiben, Rechte, symbolische Links, Sperren) | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `fs.nworld` – .nworld-Container: viele Teile in einer Datei mit Index (sortierte Schlüssel) und CRC-32C – asynchron lesen über fs.async_read, schreiben über fs.file | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `gfx.allocator` – GPU-Speicher unterteilen: Heap mit Ausrichtung und verzögertem Freigeben, Ring pro Frame | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `gfx.atomics64` – Atomares Min/Max auf uint64 in Storage-Puffern | 1 | experimental | nativ | nativ | nativ | geplant | abgelehnt | extern |
| `gfx.buffer_address` – GPU-Adressen von Puffern (uint64) für Zeiger in Shadern | 1 | experimental | nativ | abgelehnt | nativ | geplant | abgelehnt | extern |
| `gfx.device` – GPU-Gerät, Ressourcen, Pipelines, Befehlslisten, Oberflächen | 2 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `gfx.mesh_shader` – Mesh- und Object-/Task-Shader | 1 | experimental | nativ | nativ | nativ | geplant | abgelehnt | extern |
| `gfx.raytracing` – Beschleunigungsstrukturen (BLAS/TLAS) und Ray Queries | 1 | experimental | nativ | nativ | nativ | geplant | abgelehnt | extern |
| `gfx2d.batch` – 2D auf gfx.device: Sprites, Rechtecke, Tilemaps, Text (eingebaute Bitmap-Schrift) und Dreiecke für Immediate-Mode-UIs | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `input.actions` – Aktionen mit Bindungen an Tasten, Maus und Gamepad, Standard-Belegung | 1 | experimental | nativ | nativ | nativ | nativ | nativ | nativ |
| `input.gamepad` – Gamepads mit einheitlicher Belegung, Zustand per poll(), Rumble und Trigger-Widerstand | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `input.state` – Zustand von Tastatur, Maus und Touch mit Flanken (pressed/released je Frame) | 1 | experimental | nativ | nativ | nativ | nativ | nativ | nativ |
| `ipc.local_socket` – Lokale Verbindungen zwischen Prozessen unter einem Namen (Bytestrom, nicht blockierend, mit wait) | 1 | experimental | nativ | nativ | nativ | nativ | abgelehnt | extern |
| `mem.frame` – Linearer Frame-Allocator mit Marken und Reset | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `mem.pool` – Pool-Allocator für Objekte fester Größe | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `net.http` – HTTP/1.1-Client (http:// und https://), nicht blockierend, Inhalt Stück für Stück, Weiterleitungen auf Wunsch | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `net.poll` – Auf viele TCP- und UDP-Sockets gleichzeitig warten, von außen weckbar | 1 | experimental | nativ | nativ | nativ | geplant | abgelehnt | extern |
| `net.resolve` – Rechnernamen in Adressen auflösen (DNS, hosts-Datei), blockierend | 1 | experimental | nativ | nativ | nativ | nativ | abgelehnt | extern |
| `net.socket_tcp` – TCP-Verbindungen, nicht blockierend | 1 | experimental | nativ | nativ | nativ | nativ | abgelehnt | extern |
| `net.socket_udp` – UDP-Sockets, nicht blockierend | 1 | experimental | nativ | nativ | nativ | nativ | abgelehnt | extern |
| `net.tls` – TLS-Client und -Server über TCP (TLS 1.2/1.3), nicht blockierend, beim Client Kette und Rechnername immer geprüft | 1 | experimental | nativ | nativ | nativ | geplant | abgelehnt | extern |
| `net.websocket` – WebSocket-Client (RFC 6455), nicht blockierend, ganze Nachrichten | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `proc.spawn` – Andere Programme starten und beaufsichtigen (Argumente ohne Shell, Leitungen oder Pseudo-Terminal, Warten, Beenden der ganzen Gruppe) | 1 | experimental | nativ | nativ | nativ | nativ | abgelehnt | extern |
| `sys.crash_report` – Absturzberichte (Grund, Adresse, Stack) schreiben und beim nächsten Start finden | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `sys.info` – Betriebssystem, Architektur, CPU, Kerne, Arbeitsspeicher, Seiten- und Cache-Größe | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `sys.library` – Bibliotheken zur Laufzeit laden und Symbole holen (Plugins, optionale Systembibliotheken) | 1 | experimental | nativ | nativ | nativ | abgelehnt | abgelehnt | extern |
| `sys.process` – Kennzahlen des eigenen Prozesses (belegter Arbeitsspeicher) | 1 | experimental | nativ | nativ | nativ | abgelehnt | abgelehnt | extern |
| `sys.random` – Kryptografisch sichere Zufallsbytes und gleichverteilte Zahlen vom Betriebssystem | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `sys.shell` – Programm-, Ressourcen- und Nutzerdaten-Ordner; URLs und Dateien im System öffnen | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `sys.stop_request` – Aufforderungen des Systems zum Beenden (SIGTERM, Strg+C, Abmelden, Herunterfahren) abfangen und geordnet stoppen | 1 | experimental | nativ | nativ | nativ | geplant | abgelehnt | extern |
| `text.truetype` – TrueType- und OpenType-Schriften (glyf und CFF, variabel über gvar bzw. CFF2) lesen und mit Kantenglättung rastern (CPU), Shaping über GSUB mit Unicode-Normalisierung, arabischen, indischen, Khmer-, Myanmar- und USE-Formen, Atlas für gfx2d.batch | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `thread.basic` – Eigene Threads mit Namen, Mutex, Bedingungsvariable mit Zeitlimit, Schlafen | 1 | experimental | nativ | nativ | nativ | nativ | abgelehnt | extern |
| `thread.scheduler` – Task-Scheduler mit Abhängigkeiten und Prioritäten | 1 | experimental | nativ | nativ | nativ | nativ | emuliert | extern |
| `time.calendar` – Uhrzeit und Datum: Unix-Zeit in Nanosekunden, Zerlegen in UTC und Ortszeit, Zurückrechnen | 1 | experimental | nativ | nativ | nativ | nativ | nativ | extern |
| `time.monotonic` – Monotone Uhr mit Nanosekunden-Werten | 1 | stable | nativ | nativ | nativ | nativ | nativ | extern |
| `ui.basic` – Kleines Immediate-Mode-Toolkit auf gfx2d.batch: Fenster, Text, Buttons, Checkboxen, Radio, Slider, Textfelder, Fortschritt, Listen, Bäume, Tabellen | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |
| `window.basic` – Fenster und Ereignisse: Tastatur, Maus, Text/IME, Drops, Touch, Stift, Fokus, Größe | 1 | experimental | nativ | nativ | nativ | geplant | nativ | extern |

## Anmerkungen

- `audio.decode` auf Konsolen: plattformunabhängig, läuft überall mit
- `audio.input` auf macOS (Apple Silicon): AudioQueue (rechnet Rate und Kanäle um), Berechtigung über AVCaptureDevice
- `audio.input` auf Windows: WASAPI Shared Mode, ereignisgesteuert; Berechtigung aus den Datenschutz-Einstellungen
- `audio.input` auf Linux: ALSA (Gerät default, meist PipeWire/PulseAudio dahinter) auf einem eigenen Thread; kein Erlaubnissystem
- `audio.input` auf Xernel: der Treiber snd von Xernel kann nur abspielen; braucht einen Aufnahme-Strom und eine C-Schnittstelle in xlibc
- `audio.input` auf Web (WebAssembly): getUserMedia mit AudioWorklet (ohne SharedArrayBuffer); nur in sicheren Kontexten
- `audio.mixer` auf Konsolen: plattformunabhängig, läuft überall mit
- `audio.output` auf macOS (Apple Silicon): CoreAudio (Default-Output-Unit), render() auf dem Echtzeit-Thread
- `audio.output` auf Windows: WASAPI Shared Mode, ereignisgesteuert, float32 mit Umrechnung durch Windows; Periode des Geräts (meist 10 ms)
- `audio.output` auf Linux: ALSA (Gerät default, meist PipeWire/PulseAudio dahinter), render() auf einem eigenen Thread
- `audio.output` auf Xernel: Xernel hat den Treiber snd (virtio-sound, S16 Stereo, Dienst "snd"), aber nur ein Rust-Protokoll in xstd; NHAL wartet auf eine C-Schnittstelle in xlibc
- `audio.output` auf Web (WebAssembly): Web Audio (AudioWorklet, ohne SharedArrayBuffer), render() im Hauptthread mit zwei Blöcken Vorlauf; startet erst nach einer Nutzeraktion
- `compute.tensor_gpu` auf macOS (Apple Silicon): plattformunabhängig über gfx.device (Metal)
- `compute.tensor_gpu` auf Windows: plattformunabhängig über gfx.device (D3D12)
- `compute.tensor_gpu` auf Linux: plattformunabhängig über gfx.device (Vulkan)
- `compute.tensor_gpu` auf Xernel: braucht zuerst gfx.device auf Xernel
- `compute.tensor_gpu` auf Web (WebAssembly): plattformunabhängig über gfx.device (WebGPU)
- `compute.tensor_gpu` auf Konsolen: über das externe gfx.device-Backend
- `fs.async_read` auf macOS (Apple Silicon): genau zwei Lese-Threads, pread
- `fs.async_read` auf Windows: genau zwei Lese-Threads, ReadFile mit Offset
- `fs.async_read` auf Linux: genau zwei Lese-Threads, pread
- `fs.async_read` auf Xernel: I/O-Threads über pthreads und pread aus xlibc (ab Xernel 0.36.0)
- `fs.async_read` auf Web (WebAssembly): ohne pthreads wird in poll()/wait() gelesen, synchron aus dem virtuellen Dateisystem; URLs per fetch mit HTTP-Range
- `fs.async_write` auf macOS (Apple Silicon): ein Schreib-Thread, pwrite/write, fsync bei SYNC
- `fs.async_write` auf Windows: ein Schreib-Thread, WriteFile mit Offset, FlushFileBuffers bei SYNC
- `fs.async_write` auf Linux: ein Schreib-Thread, pwrite/write, fsync bei SYNC
- `fs.async_write` auf Xernel: Schreib-Thread über pthreads und pwrite aus xlibc (ab Xernel 0.36.0); SYNC ruft fsync
- `fs.async_write` auf Web (WebAssembly): ohne pthreads wird in poll()/wait() geschrieben, ins virtuelle Dateisystem (nicht dauerhaft)
- `fs.file` auf macOS (Apple Silicon): Sperren beratend über flock
- `fs.file` auf Windows: Win32 mit UTF-16-Pfaden; Sperren verbindlich (LockFileEx); Rechte nur als Schreibschutz; symbolische Links brauchen Entwicklermodus oder Admin
- `fs.file` auf Linux: Sperren beratend über flock
- `fs.file` auf Xernel: POSIX-Dateien aus xlibc (ab Xernel 0.33.0): /data dauerhaft auf Platte (ab 0.41, jede Änderung sofort festgeschrieben), sonst flüchtige Ramdisk; Dateien höchstens 1 MiB, höchstens 32 offene Dateien; rename, Rechte, Links und Sperren UNSUPPORTED
- `fs.file` auf Web (WebAssembly): virtuelles Dateisystem von Emscripten im Speicher, nicht die Platte des Rechners; Sperren UNSUPPORTED
- `fs.nworld` auf macOS (Apple Silicon): plattformunabhängig über die Tabellen von fs.async_read und fs.file
- `fs.nworld` auf Windows: plattformunabhängig über die Tabellen von fs.async_read und fs.file
- `fs.nworld` auf Linux: plattformunabhängig über die Tabellen von fs.async_read und fs.file
- `fs.nworld` auf Xernel: plattformunabhängig über die Tabellen von fs.async_read und fs.file
- `fs.nworld` auf Web (WebAssembly): liest auch von URLs (fs.async_read mit HTTP-Range); geschrieben wird ins virtuelle Dateisystem
- `gfx.allocator` auf macOS (Apple Silicon): plattformunabhängig über gfx.device (Metal)
- `gfx.allocator` auf Windows: plattformunabhängig über gfx.device (D3D12)
- `gfx.allocator` auf Linux: plattformunabhängig über gfx.device (Vulkan)
- `gfx.allocator` auf Xernel: braucht zuerst gfx.device auf Xernel
- `gfx.allocator` auf Web (WebAssembly): plattformunabhängig über gfx.device (WebGPU)
- `gfx.allocator` auf Konsolen: über das externe gfx.device-Backend
- `gfx.atomics64` auf macOS (Apple Silicon): Metal ab GPU-Familie Apple8 (M2, A15), atomic_min/max_explicit auf atomic_ulong; nhal_init meldet UNAVAILABLE auf älteren GPUs
- `gfx.atomics64` auf Windows: D3D12 Shader-Modell 6.6; Compute-Shader übersetzt dann DXC (cs_6_6), dxcompiler.dll und dxil.dll neben der App
- `gfx.atomics64` auf Linux: Vulkan shaderBufferInt64Atomics und shaderInt64; nhal_init meldet UNAVAILABLE ohne sie
- `gfx.atomics64` auf Xernel: braucht zuerst gfx.device auf Xernel
- `gfx.atomics64` auf Web (WebAssembly): WGSL kennt keine 64-Bit-Atomics
- `gfx.buffer_address` auf macOS (Apple Silicon): Metal MTLBuffer.gpuAddress (macOS 13); pass_use über useResource
- `gfx.buffer_address` auf Windows: HLSL kennt keine Zeiger auf Puffer
- `gfx.buffer_address` auf Linux: Vulkan bufferDeviceAddress und shaderInt64; nhal_init meldet UNAVAILABLE ohne sie
- `gfx.buffer_address` auf Xernel: braucht zuerst gfx.device auf Xernel
- `gfx.buffer_address` auf Web (WebAssembly): WGSL kennt keine Zeiger auf Puffer
- `gfx.device` auf macOS (Apple Silicon): Metal; Shader in MSL; Unified Memory, HOST_VISIBLE-Puffer dauerhaft gemappt; wait() blockiert (MTLSharedEvent)
- `gfx.device` auf Windows: Direct3D 12 (GPU, sonst WARP); HLSL mit Shader-Modell 5.1 über d3dcompiler_47 zur Laufzeit. SV_InstanceID zählt ab 0, auch mit first_instance
- `gfx.device` auf Linux: Vulkan 1.3 mit VK_KHR_push_descriptor; Shader in GLSL (glslang zur Laufzeit) oder SPIR-V; Oberflächen über Xlib oder Wayland
- `gfx.device` auf Xernel: der Treiber gpu von Xernel ist virtio-gpu 2D (Bildspeicher und Flush, keine Shader, kein 3D); gfx.device braucht eine 3D-fähige GPU-Schnittstelle
- `gfx.device` auf Web (WebAssembly): WebGPU; Shader in WGSL; Gerät kommt asynchron (ready()), kein dauerhaftes Mapping, wait() blockiert nicht, Push-Konstanten über Uniform-Ring
- `gfx.mesh_shader` auf macOS (Apple Silicon): Metal 3 (Object- und Mesh-Funktionen); nhal_init meldet UNAVAILABLE ohne passende GPU
- `gfx.mesh_shader` auf Windows: D3D12 Amplification-/Mesh-Shader (Shader-Modell 6.5); HLSL über DXC: dxcompiler.dll und dxil.dll müssen neben der App liegen. Höchstens 128 Threads je Gruppe
- `gfx.mesh_shader` auf Linux: Vulkan VK_EXT_mesh_shader (Task- und Mesh-Shader in GLSL); nhal_init meldet UNAVAILABLE ohne passende GPU
- `gfx.mesh_shader` auf Xernel: braucht zuerst gfx.device auf Xernel
- `gfx.mesh_shader` auf Web (WebAssembly): WebGPU kennt keine Mesh-Shader
- `gfx.raytracing` auf macOS (Apple Silicon): Metal (MTLAccelerationStructure, Ray Queries in MSL); nhal_init meldet UNAVAILABLE ohne passende GPU
- `gfx.raytracing` auf Windows: D3D12 Inline-Raytracing (DXR 1.1, Ray Queries); Shader mit TLAS übersetzt DXC (cs_6_5), dxcompiler.dll und dxil.dll neben der App; nhal_init meldet UNAVAILABLE ohne RaytracingTier 1.1
- `gfx.raytracing` auf Linux: Vulkan VK_KHR_acceleration_structure und VK_KHR_ray_query; nhal_init meldet UNAVAILABLE ohne passende GPU. Noch nicht auf echter GPU geprüft: lavapipe stürzt beim BLAS-Bau ab (Treiberfehler, auch ohne NHAL)
- `gfx.raytracing` auf Xernel: braucht zuerst gfx.device auf Xernel
- `gfx.raytracing` auf Web (WebAssembly): WebGPU kennt kein Raytracing
- `gfx2d.batch` auf macOS (Apple Silicon): plattformunabhängig über gfx.device (Metal)
- `gfx2d.batch` auf Windows: plattformunabhängig über gfx.device (D3D12)
- `gfx2d.batch` auf Linux: plattformunabhängig über gfx.device (Vulkan)
- `gfx2d.batch` auf Xernel: braucht zuerst gfx.device auf Xernel
- `gfx2d.batch` auf Web (WebAssembly): plattformunabhängig über gfx.device (WebGPU)
- `gfx2d.batch` auf Konsolen: über das externe gfx.device-Backend
- `input.actions` auf Konsolen: plattformunabhängig, läuft überall mit
- `input.gamepad` auf macOS (Apple Silicon): GameController-Framework; auch ohne Fokus
- `input.gamepad` auf Windows: XInput (bis zu vier Geräte, xinput1_4.dll zur Laufzeit geladen)
- `input.gamepad` auf Linux: evdev (/dev/input/event*, Gamepad-Belegung des Kernels); braucht Leserechte (Gruppe input)
- `input.gamepad` auf Xernel: braucht einen HID-Treiber in Xernel
- `input.gamepad` auf Web (WebAssembly): Gamepad API; Browser melden ein Pad erst nach dem ersten Tastendruck darauf
- `input.state` auf Konsolen: plattformunabhängig, läuft überall mit
- `ipc.local_socket` auf macOS (Apple Silicon): Unix-Domain-Socket in $TMPDIR, Rechte 0600
- `ipc.local_socket` auf Windows: Named Pipes (nhal-<name> unter \\.\pipe\) im Modus PIPE_NOWAIT; wait() prüft im Millisekundentakt
- `ipc.local_socket` auf Linux: Unix-Domain-Socket in $XDG_RUNTIME_DIR (sonst /tmp), Rechte 0600
- `ipc.local_socket` auf Xernel: Endpunkt, Call/Reply und Namensdienst (nhal.<name>); Empfangs-Thread beim Server, wait() beim Client im Millisekundentakt
- `ipc.local_socket` auf Web (WebAssembly): Ein Browser kann keine lokalen Sockets öffnen
- `net.http` auf macOS (Apple Silicon): eigener Client über TCP; https:// über SecureTransport
- `net.http` auf Windows: eigener Client über Winsock; https:// über SChannel
- `net.http` auf Linux: eigener Client über TCP; https:// über OpenSSL 3, zur Laufzeit geladen
- `net.http` auf Xernel: wie net.websocket: connect und send warten in xlibc noch, die gemeinsame Socket-Schicht ist für Xernel noch nicht angepasst; https:// braucht zusätzlich net.tls
- `net.http` auf Web (WebAssembly): fetch() des Browsers (CORS, Weiterleitungen immer, ca_file ohne Wirkung); wait() blockiert nicht
- `net.poll` auf macOS (Apple Silicon): poll() mit einer Pipe zum Wecken
- `net.poll` auf Windows: WSAPoll mit einem UDP-Socket auf 127.0.0.1 zum Wecken; vor Windows 10 2004 meldet WSAPoll gescheiterte Verbindungsaufbauten nicht
- `net.poll` auf Linux: poll() mit einer Pipe zum Wecken
- `net.poll` auf Xernel: xlibc hat poll (ab 0.50), aber die Xernel-Sockets von NHAL lesen für wait() vor und müssten erst auf poll umgestellt werden; außerdem warten mehr als vier gleichzeitige Socket-Aufrufe eines Prozesses in Xernel aufeinander
- `net.poll` auf Web (WebAssembly): Browser erlauben keine TCP- oder UDP-Sockets
- `net.resolve` auf macOS (Apple Silicon): getaddrinfo
- `net.resolve` auf Windows: getaddrinfo aus Winsock 2
- `net.resolve` auf Linux: getaddrinfo
- `net.resolve` auf Xernel: getaddrinfo von xlibc (ab Xernel 0.49): DNS über UDP (A-Records) an den Server aus DHCP; nur IPv4, keine hosts-Datei
- `net.resolve` auf Web (WebAssembly): Ein Browser löst Namen nur beim Verbinden selbst auf (fetch, WebSocket)
- `net.socket_tcp` auf Windows: Winsock 2, nicht blockierend; SO_EXCLUSIVEADDRUSE statt SO_REUSEADDR, damit ein belegter Port BUSY meldet
- `net.socket_tcp` auf Xernel: Sockets von xlibc (Netz-Server): Clients ab Xernel 0.42, listen/accept ab 0.49, shutdown ab 0.50; nur IPv4; connect wartet, wait liest bzw. nimmt mit Frist vor
- `net.socket_tcp` auf Web (WebAssembly): Browser erlauben keine rohen TCP-Verbindungen (WebSocket wäre ein eigenes Feature)
- `net.socket_udp` auf Windows: Winsock 2, nicht blockierend; WSAEMSGSIZE wird zu truncated, ICMP-Rücksetzer abgeschaltet (SIO_UDP_CONNRESET)
- `net.socket_udp` auf Xernel: UDP-Sockets von xlibc (Netz-Server, ab Xernel 0.49): nur IPv4, Datagramme bis 1472 Bytes; wait liest mit Frist vor (kein poll)
- `net.socket_udp` auf Web (WebAssembly): Browser erlauben keine UDP-Sockets (WebTransport wäre ein eigenes Feature)
- `net.tls` auf macOS (Apple Silicon): SecureTransport (TLS 1.2)
- `net.tls` auf Windows: SChannel; TLS 1.3 über SCH_CREDENTIALS ab Windows 11 bzw. Server 2022, sonst TLS 1.2
- `net.tls` auf Linux: OpenSSL 3, zur Laufzeit geladen (libssl.so.3)
- `net.tls` auf Xernel: wartet auf Xernel: braucht eine sichere Zufallsquelle und eine TLS-Bibliothek in Xernel
- `net.tls` auf Web (WebAssembly): Browser erlauben keine rohen TCP-Verbindungen; wss:// über net.websocket
- `net.websocket` auf macOS (Apple Silicon): eigener Client über TCP; wss:// über SecureTransport
- `net.websocket` auf Windows: eigener Client über Winsock; wss:// über SChannel
- `net.websocket` auf Linux: eigener Client über TCP; wss:// über OpenSSL 3, zur Laufzeit geladen
- `net.websocket` auf Xernel: poll und O_NONBLOCK für recv gibt es inzwischen in xlibc, aber connect und send warten noch; die gemeinsame Socket-Schicht von NHAL ist für Xernel noch nicht angepasst
- `net.websocket` auf Web (WebAssembly): WebSocket des Browsers (ws:// und wss://); wait blockiert nicht
- `proc.spawn` auf macOS (Apple Silicon): posix_spawn in eigener Prozessgruppe, SIGTERM/SIGKILL an die Gruppe; Pseudo-Terminal über posix_openpt mit fork/exec in eigener Sitzung
- `proc.spawn` auf Windows: CreateProcessW im Job-Objekt (endet auch beim Absturz der App), Leitungen über Lese-Threads; Pseudo-Terminal über ConPTY (ab Windows 10 1809)
- `proc.spawn` auf Linux: posix_spawn in eigener Prozessgruppe, SIGTERM/SIGKILL an die Gruppe; Pseudo-Terminal über posix_openpt mit fork/exec in eigener Sitzung
- `proc.spawn` auf Xernel: xernel_spawnv/xernel_wait/xernel_kill: nur Boot-Images, Argumente und Umgebung, Warten und Beenden (sofort, nur das Programm selbst); Leitungen, Ausgabe in Dateien, cwd, KEEP_RUNNING und PTY UNSUPPORTED (keine Pipes, kein dup, kein Arbeitsordner, keine Terminals)
- `proc.spawn` auf Web (WebAssembly): Ein Browser startet keine Programme
- `sys.crash_report` auf macOS (Apple Silicon): Signal-Handler auf eigenem Stack, backtrace(); Core-Dumps über RLIMIT_CORE, Ort aus kern.corefile
- `sys.crash_report` auf Windows: SetUnhandledExceptionFilter mit Kette zum früheren Filter; Stack als Modul + Versatz, dazu ein Minidump (dbghelp.dll), abschaltbar mit set_core_dump
- `sys.crash_report` auf Linux: Signal-Handler auf eigenem Stack; Stack nur mit glibc (backtrace); Core-Dumps über RLIMIT_CORE und PR_SET_DUMPABLE, Ort aus core_pattern
- `sys.crash_report` auf Xernel: Systemdienst crashd (ab Xernel 0.35.0): Berichte in /var/crash/<app>-<pid>.txt mit Art, Adresse, ip, Code und Vektor, ohne Stack-Abzug; Ramdisk, überleben keinen Neustart
- `sys.crash_report` auf Web (WebAssembly): window error/unhandledrejection; Bericht im virtuellen FS und im localStorage (für previous nach dem Neuladen)
- `sys.info` auf macOS (Apple Silicon): sysctl
- `sys.info` auf Windows: RtlGetVersion, GetNativeSystemInfo, GlobalMemoryStatusEx, GetLogicalProcessorInformationEx
- `sys.info` auf Linux: uname, sysconf, /proc/cpuinfo; physische Kerne bleiben 0
- `sys.info` auf Xernel: uname und sysconf aus xlibc (ab Xernel 0.32.0); logical_cores = CPUs, auf denen Xernel plant (heute 1), physische Kerne und Cache-Zeile unbekannt (0)
- `sys.info` auf Web (WebAssembly): navigator (hardwareConcurrency, deviceMemory geschätzt, userAgent)
- `sys.library` auf macOS (Apple Silicon): dlopen(RTLD_NOW | RTLD_LOCAL), dlsym, dlclose
- `sys.library` auf Windows: LoadLibraryExW (mit Ordner auch Abhängigkeiten neben der DLL), GetProcAddress, FreeLibrary
- `sys.library` auf Linux: dlopen(RTLD_NOW | RTLD_LOCAL), dlsym, dlclose
- `sys.library` auf Xernel: Xernel startet nur statisch gelinkte Programme und hat keinen Lader für Bibliotheken
- `sys.library` auf Web (WebAssembly): WebAssembly-Programme sind statisch gelinkt; Nachladen ginge nur mit einem eigenen Build-Modus von Emscripten (MAIN_MODULE/SIDE_MODULE)
- `sys.process` auf macOS (Apple Silicon): task_info TASK_VM_INFO, phys_footprint
- `sys.process` auf Windows: GetProcessMemoryInfo, WorkingSetSize (Arbeitssatz)
- `sys.process` auf Linux: /proc/self/statm, RSS
- `sys.process` auf Xernel: xlibc meldet den Speicher eines Prozesses noch nicht
- `sys.process` auf Web (WebAssembly): Der Browser verrät den Speicher eines Tabs nicht
- `sys.random` auf macOS (Apple Silicon): arc4random_buf (vom Kernel gespeist)
- `sys.random` auf Windows: BCryptGenRandom mit der Systemquelle
- `sys.random` auf Linux: getrandom(), auf Kerneln vor 3.17 /dev/urandom
- `sys.random` auf Xernel: braucht eine Zufallsquelle in Xernel (RDRAND/RNDR oder virtio-rng) und eine Schnittstelle in xlibc
- `sys.random` auf Web (WebAssembly): crypto.getRandomValues über getentropy von Emscripten
- `sys.shell` auf macOS (Apple Silicon): NSBundle, Application Support, NSWorkspace
- `sys.shell` auf Windows: GetModuleFileNameW, %APPDATA%, ShellExecuteW
- `sys.shell` auf Linux: /proc/self/exe, $XDG_DATA_HOME (sonst ~/.local/share), xdg-open
- `sys.shell` auf Xernel: Programm- und Ressourcenordner "/" (Boot-Image), Nutzerdaten unter $XERNEL_DATA_DIR (/data, dauerhaft ab Xernel 0.41); open gibt es nicht
- `sys.shell` auf Web (WebAssembly): Ordner im virtuellen FS (flüchtig); open() nur für URLs, neuer Tab
- `sys.stop_request` auf macOS (Apple Silicon): SIGTERM, SIGINT, SIGHUP über sigaction und eine Selbst-Pipe
- `sys.stop_request` auf Windows: Strg+C und Konsolenfenster über SetConsoleCtrlHandler, Abmelden und Herunterfahren über ein unsichtbares Fenster; kein TERMINATE/HANGUP; Windows lässt bei CLOSE/LOGOFF/SHUTDOWN nur wenige Sekunden
- `sys.stop_request` auf Linux: SIGTERM, SIGINT, SIGHUP über sigaction und eine Selbst-Pipe
- `sys.stop_request` auf Xernel: Xernel beendet Prozesse sofort (KILL wirkt wie SIGKILL); braucht zustellbare Signale oder eine Stopp-Nachricht
- `sys.stop_request` auf Web (WebAssembly): Eine Seite endet ohne Frist zum Aufräumen; Schließen eines Tabs lässt sich nicht aufhalten
- `thread.basic` auf macOS (Apple Silicon): pthreads; Zeitlimit relativ (pthread_cond_timedwait_relative_np)
- `thread.basic` auf Windows: Win32-Threads, SRWLOCK, CONDITION_VARIABLE; Namen über SetThreadDescription
- `thread.basic` auf Linux: pthreads; Zeitlimit über CLOCK_MONOTONIC
- `thread.basic` auf Xernel: pthreads aus xlibc (ab Xernel 0.36.0): höchstens 16 Threads je Prozess, alle auf einer CPU; Thread-Namen gibt es nicht; Zeitlimits mindestens so lang wie verlangt, bis zu einem Timer-Tick (16 ms) länger
- `thread.basic` auf Web (WebAssembly): ohne pthreads gibt es keine Threads (Worker bräuchten SharedArrayBuffer und COOP/COEP)
- `thread.scheduler` auf macOS (Apple Silicon): Worker-Threads: Kerne - 1
- `thread.scheduler` auf Windows: Worker-Threads: Kerne - 1
- `thread.scheduler` auf Linux: Worker-Threads: Kerne - 1
- `thread.scheduler` auf Xernel: pthreads aus xlibc (ab Xernel 0.36.0); eine CPU, Aufgaben laufen also verzahnt, nicht parallel
- `thread.scheduler` auf Web (WebAssembly): ohne pthreads laufen Aufgaben sofort im aufrufenden Thread
- `time.calendar` auf macOS (Apple Silicon): clock_gettime(CLOCK_REALTIME), Zone über localtime_r
- `time.calendar` auf Windows: GetSystemTimePreciseAsFileTime (100 ns), Zone über SystemTimeToTzSpecificLocalTimeEx
- `time.calendar` auf Linux: clock_gettime(CLOCK_REALTIME), Zone über localtime_r
- `time.calendar` auf Xernel: clock_gettime(CLOCK_REALTIME) aus xlibc (ab Xernel 0.45); keine Zeitzonen, Ortszeit = UTC
- `time.calendar` auf Web (WebAssembly): Date.now() (1 ms) und die Zone des Browsers über Emscripten
- `time.monotonic` auf macOS (Apple Silicon): CLOCK_UPTIME_RAW, pausiert im Ruhezustand
- `time.monotonic` auf Windows: QueryPerformanceCounter; Verhalten im Ruhezustand noch nicht verifiziert
- `time.monotonic` auf Linux: CLOCK_MONOTONIC, pausiert im Ruhezustand
- `time.monotonic` auf Xernel: clock_gettime(CLOCK_MONOTONIC) aus xlibc (SYS_CLOCK_NS, ab Xernel 0.31.0); Xernel kennt keinen Ruhezustand, die Uhr läuft durch; x86_64 und AArch64
- `time.monotonic` auf Web (WebAssembly): performance.now(); der Browser vergröbert die Auflösung, NHAL misst sie beim Start
- `ui.basic` auf macOS (Apple Silicon): plattformunabhängig über gfx2d.batch
- `ui.basic` auf Windows: plattformunabhängig über gfx2d.batch
- `ui.basic` auf Linux: plattformunabhängig über gfx2d.batch
- `ui.basic` auf Xernel: braucht zuerst gfx.device auf Xernel
- `ui.basic` auf Web (WebAssembly): plattformunabhängig über gfx2d.batch
- `ui.basic` auf Konsolen: über das externe gfx.device-Backend
- `window.basic` auf macOS (Apple Silicon): Cocoa (NSWindow/NSView, NSTextInputClient); nur im Hauptthread; kein Touch (Trackpad = Maus)
- `window.basic` auf Windows: Win32; Tasten nach Scancode, Text aus WM_CHAR, Per-Monitor-DPI; Datei-Drops (WM_DROPFILES), Eingabemethoden (TEXT_EDITING aus WM_IME_COMPOSITION), Touch und Stift über WM_POINTER (Stift dazu als Maus)
- `window.basic` auf Linux: Wayland (xdg-shell, xkbcommon; Drops, Touch, Stift, text-input-v3, Rahmen über libdecor, falls installiert) oder X11/Xlib (Drops über XDND), Wahl beim Start (WAYLAND_DISPLAY, NHAL_WINDOW_BACKEND)
- `window.basic` auf Xernel: braucht einen Fenster-Server in Xernel
- `window.basic` auf Web (WebAssembly): Canvas und DOM-Ereignisse (Pointer Events, IME über ein verstecktes Textfeld); kein QUIT, wait_events blockiert nicht

## Plattformen

- **Xernel**: Eigenständiges Betriebssystem (Mikrokernel, x86_64 und AArch64) mit eigener C-Bibliothek xlibc. Gebaut wird gegen den Xernel-Workspace in XERNEL_ROOT, die Architektur wählt XERNEL_ARCH (x86_64 oder aarch64).
- **Web (WebAssembly)**: Gebaut mit Emscripten. Im Browser gibt es keinen direkten Zugriff auf Dateisystem oder Sockets des Betriebssystems; fs.* läuft über das virtuelle Dateisystem bzw. HTTP.
- **Konsolen**: Konsolen-SDKs stehen unter NDA. Backends liegen in privaten Repos lizenzierter Entwickler; hier gibt es nur die Schnittstelle.
