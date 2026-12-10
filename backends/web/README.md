# Backend: Web (WebAssembly)

Gebaut mit [Emscripten](https://emscripten.org). `emcmake` muss im `PATH` liegen
(emsdk installieren und `source emsdk_env.sh`).

```sh
./nhal build --web
./nhal build --web --test             # Tests laufen mit node, falls vorhanden
./nhal build --web --test --browser   # zusätzlich in headless Chrome
```

In node fehlen WebGPU, Web Audio und die Gamepad API; die Tests melden dort den
Grund und bestehen. `--browser` startet `tools/web_browser_test.mjs`: Es liefert
`build/web/tests` über einen lokalen Server (nur 127.0.0.1) aus, öffnet jeden
Test in headless Chrome (`runner.html?test=<name>`) und wartet auf das Ergebnis.
Den Browser findet es am üblichen Ort oder über die Umgebungsvariable `CHROME`.
Von Hand geht es so:

```sh
python3 -m http.server -d build/web/tests 8000
# dann http://localhost:8000/runner.html?test=gfx öffnen
```

Besonderheiten des Browsers, die NHAL beschreibt, statt sie zu verstecken:

- `time.monotonic`: Der Browser vergröbert `performance.now()`. NHAL misst die
  tatsächliche Schrittweite beim Start.
- Kein direkter Zugriff auf das Dateisystem oder die Sockets des
  Betriebssystems. `fs.*` läuft über das virtuelle Dateisystem von Emscripten.
  `fs.async_read` liest außerdem URLs (`url:pfad` relativ zur Seite,
  `http://`, `https://`) mit fetch und einer HTTP-Range-Anfrage; solche
  Aufträge werden erst in der Ereignisschleife fertig. Was gar nicht geht (z. B. `net.socket_udp`), steht im Katalog mit
  `reject` und einer Begründung.
- `gfx.device`: WebGPU, direkt über `EM_JS` angebunden (ohne fremde
  Bibliothek). Das Gerät kommt asynchron: Die App ruft pro Frame `poll()` und
  `ready()`. Ergebnisse (Lesen, Validierungsfehler) kommen erst an, wenn die
  Seite in die Ereignisschleife zurückkehrt. Es braucht also eine Hauptschleife
  (`emscripten_set_main_loop`). Dauerhaft gemappte Puffer (`HOST_VISIBLE`) gibt
  es nicht; `buffer_create` lehnt sie mit Grund ab. Der größere JS-Teil
  (Layouts, Pipelines, Passes) steht in `gfx/device.js`.
  Version 2: `wait()` blockiert nicht (`info().blocking_wait = false`), der
  Fortschritt kommt über `onSubmittedWorkDone` in `completed()` an.
  Push-Konstanten liegen in 64-KiB-Uniform-Blöcken (je Draw 256 Bytes), die
  beim `commands_submit` mit `writeBuffer` hochgeladen und nach Abschluss
  wiederverwendet werden. Occlusion meldet nur 0 oder 1, keine Anzahl.
  Zeitstempel und `first_instance` in Indirect-Draws gibt es, wenn der Adapter
  `timestamp-query` bzw. `indirect-first-instance` anbietet.
- `gfx.mesh_shader`: abgelehnt, WebGPU kennt keine Mesh-Shader.
- `gfx.raytracing`: abgelehnt, WebGPU kennt kein Raytracing.
- `gfx.buffer_address`, `gfx.atomics64`: abgelehnt, WGSL kennt weder Zeiger auf Puffer noch 64-Bit-Atomics.
- `sys.info`: nur, was `navigator` preisgibt; RAM nur in Chromium und
  geschätzt.
- `sys.crash_report`: `error`/`unhandledrejection`-Ereignisse; der Bericht
  liegt im virtuellen FS und im localStorage (für `previous()` nach dem
  Neuladen).
- `thread.basic`, `ipc.local_socket`: abgelehnt (keine Threads ohne
  SharedArrayBuffer, keine lokalen Sockets im Browser).
- `audio.output`: Web Audio mit AudioWorklet (`audio/output.js`). Ohne
  SharedArrayBuffer: Der Worklet fordert Blöcke über seinen MessagePort an,
  `render()` läuft im Hauptthread mit etwa zwei Blöcken Vorlauf. AudioWorklet
  gibt es nur in sicheren Kontexten (https, localhost). Browser starten Audio erst nach einer
  Nutzeraktion; bis dahin meldet `state()` `SUSPENDED`.
- `input.gamepad`: Gamepad API. Ein Pad erscheint erst nach dem ersten
  Tastendruck darauf.
- `window.basic`: Ein Fenster ist eine Canvas. Der DOM-Teil steht in
  `window/basic.js` und wird als `--js-library` gelinkt (Katalogfeld
  `js_libraries`). Text und IME laufen über ein verstecktes Textfeld.
  `inject_key` erzeugt ein KeyboardEvent; weil Browser dafür keinen Text
  erzeugen, liefert NHAL den Text selbst – wie unter macOS. Abgelegte Dateien
  landen unter `/drop/` im virtuellen FS.
- `sys.shell`: Ordner liegen im virtuellen FS und sind flüchtig. `open()`
  öffnet nur URLs (neuer Tab, oft nur nach einer Nutzeraktion erlaubt).

## Browser-Tests ohne GPU (CI)

Chrome ohne GPU (Linux-CI, WebGPU über SwiftShader) verliert die
WebGPU-Instanz, sobald eine Seite in eine Canvas präsentiert *und* Puffer
zurückliest. Einzeln geht beides. `tools/web_browser_test.mjs` prüft das vor
den Tests; trifft es zu, lässt `gfx_test` nur seinen Canvas-Teil weg und nennt
den Grund. Canvas prüfen dort weiter `window` und `game_input`, auf echten
GPUs auch `gfx_test`.
