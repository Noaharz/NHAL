# Linux-Backends

| Feature | Umsetzung |
|---|---|
| `window.basic` | Wayland (xdg-shell, xkbcommon, Rahmen über xdg-decoration, HiDPI über die Skalierung der Ausgaben) oder X11 über Xlib. Gewählt wird beim Start: Wayland, wenn `WAYLAND_DISPLAY` gesetzt und ein Compositor erreichbar ist, sonst X11; `NHAL_WINDOW_BACKEND=wayland` bzw. `x11` erzwingt eines. Tasten nach evdev-Code, also physischer Lage; Text über xkbcommon bzw. XIM/XLookupString. Unter Wayland: `HIDDEN` nimmt dem Fenster die Rolle, `inject_key` läuft durch dieselbe xkb-Übersetzung, Tastenwiederholung macht NHAL selbst. Noch ohne Datei-Drops, Touch, Stift und Eingabemethoden; unter X11 ohne HiDPI. |
| `gfx.device` | Vulkan 1.3 (`backends/vulkan/`) mit `VK_KHR_push_descriptor`. Shader in GLSL, die glslang zur Laufzeit übersetzt, oder fertiges SPIR-V. Oberflächen über `VK_KHR_xlib_surface`. |
| `gfx.mesh_shader` | `VK_EXT_mesh_shader` (Task = Object). |
| `gfx.raytracing` | `VK_KHR_acceleration_structure` und `VK_KHR_ray_query`. |
| `gfx.buffer_address` | `bufferDeviceAddress` und `shaderInt64`; jeder Puffer bekommt eine Adresse. GLSL über `GL_EXT_buffer_reference`. |
| `gfx.atomics64` | `shaderBufferInt64Atomics` und `shaderInt64`; nur Min/Max auf `uint64_t`. |
| `audio.output` | ALSA, Gerät `default` (meist PipeWire oder PulseAudio dahinter); `render()` auf einem eigenen Thread. |
| `input.gamepad` | evdev (`/dev/input/event*`) nach der Gamepad-Belegung des Kernels; braucht Leserechte (Gruppe `input`). |
| `sys.shell` | `/proc/self/exe`, `$XDG_DATA_HOME` (sonst `~/.local/share`), `xdg-open`. |
| übrige | POSIX wie auf macOS (`backends/posix/`) oder plattformunabhängig (`backends/common/`). |

## Pakete

Debian/Ubuntu: `build-essential cmake python3 libvulkan-dev glslang-dev spirv-tools libx11-dev libasound2-dev`.
Zum Testen ohne GPU und Bildschirm zusätzlich `mesa-vulkan-drivers` (lavapipe) und `xvfb`:

```sh
xvfb-run -a ctest --test-dir build --output-on-failure
NHAL_VULKAN_VALIDATION=1 …   # mit vulkan-validationlayers: Meldungen landen in take_error()
```

## So unterscheidet sich Vulkan (beschrieben, nicht versteckt)

- Texturen bleiben immer in `VK_IMAGE_LAYOUT_GENERAL`; NHAL setzt vor und
  nach jedem Pass und jeder Kopie eine volle Barriere. Das ist korrekt und
  einfach, aber nicht die schnellste Lösung.
- Der Viewport ist gespiegelt, damit y wie bei Metal und WebGPU nach oben zeigt
  und der Drehsinn der Vorderseite gleich bleibt.
- Push-Konstanten sind echte Vulkan-Push-Konstanten (128 Bytes).

## Geprüft

In einer Ubuntu-26.04-VM (aarch64) mit lavapipe unter Xvfb laufen alle Tests,
auch mit der Validierungsschicht, darunter `game_input` mit Fenster, Vulkan
und Eingabe. Gamepads prüft der Test mit einem virtuellen Gerät über `uinput`,
wenn `/dev/uinput` beschreibbar ist.

In der CI laufen Fenster-, UI- und Grafiktests sowie `game_input` zusätzlich
unter weston (headless) über Wayland.

Gebraucht werden zum Bauen: `libx11-dev`, `libwayland-dev`, `libxkbcommon-dev`
(dazu `xkb-data` für die Tastaturbelegung), Vulkan, glslang und ALSA.

Nicht geprüft: echte GPUs, Wayland-Desktops wie GNOME und KDE, echte Audiogeräte und
Gamepads. `gfx.raytracing` lief nicht durch, weil lavapipe (Mesa 26.0,
aarch64) schon beim kleinsten BLAS-Bau abstürzt – auch ganz ohne NHAL. Der
Test überspringt es dort mit diesem Grund.
