# Katalog-Format

Jedes Feature ist eine Datei `catalog/<gruppe>/<name>.toml`. Der Pfad muss zur
ID passen: `gfx.mesh_shader` liegt in `catalog/gfx/mesh_shader.toml`.

```toml
id = "time.monotonic"          # gruppe.name, klein, Ziffern und _ erlaubt
version = 1                    # Version der Funktionstabelle
status = "stable"              # stable | experimental | draft
summary = "Monotone Uhr mit Nanosekunden-Werten"
requires = []                  # andere Feature-IDs

[platforms.macos]
policy = "native"              # native | emulated | planned | reject | external
sources = ["backends/posix/time/monotonic.c"]
link = []                      # Bibliotheken/Frameworks, z. B. ["-framework Metal"]
js_libraries = []              # nur web: JS-Bibliotheken (--js-library), Pfade wie sources
older = 0                      # ältere Versionen, die das Backend zusätzlich anbietet
note = "CLOCK_UPTIME_RAW, pausiert im Ruhezustand"

[platforms.xernel]
policy = "reject"
note = "Xernel-Backend folgt"
```

## Regeln, die `nhalgen check` prüft

- `id`, `version`, `status` und `summary` sind gesetzt und gültig.
- Der Pfad passt zur ID, und keine ID ist doppelt.
- Alle `requires` existieren, und es gibt keine Zyklen.
- Ein nicht-Entwurf hängt nicht von einem Entwurf ab.
- `native`/`emulated` haben `sources` (außer bei Entwürfen), und die Dateien existieren.
- `planned`/`reject`/`external` haben keine `sources`/`link`/`js_libraries`.
- `older` ist eine Zahl von 0 bis `version - 1`, nur bei `native`/`emulated`.
- `js_libraries` gibt es nur für `web`. Dorthin gehört JS-Code, der für `EM_JS` zu
  groß ist (C-Compiler begrenzen String-Literale, `-Wpedantic` auf 4095 Zeichen).
- Ein nicht-Entwurf hat seinen Header `include/nhal/features/<gruppe>/<name>.h`.
- Plattformen sind in `catalog/platforms.toml` bekannt.
- Die Hashes der IDs kollidieren nicht und sind nicht 0.

## Status

| Status | Bedeutung |
|---|---|
| `draft` | Geplant. Kann nicht gewählt werden und erscheint *kursiv* in der Matrix |
| `experimental` | Benutzbar, die Schnittstelle kann sich noch ändern |
| `stable` | Änderungen nur noch kompatibel oder über eine neue Version |

## Manifest der App (`nhal.toml`)

```toml
[platforms]
targets = ["macos", "xernel"]   # oder ["all"]

[features]
required = ["time.monotonic", "fs.async_read"]
optional = ["gfx.mesh_shader"]
```

- Abhängigkeiten werden automatisch mitgenommen. Die Abhängigkeiten eines
  Pflicht-Features sind ebenfalls Pflicht.
- Ein optionales Feature, das auf der Plattform nicht geht, wird mit Hinweis
  weggelassen. Features, die davon abhängen, fallen ebenfalls weg.
- Ohne Manifest nimmt der Build alle verfügbaren Features als optional.
- Alles lässt sich auch ohne Manifest angeben: `./nhal build --xernel --macos
  --features a,b --optional c`. Flags auf der Kommandozeile ergänzen das Manifest,
  Plattform-Flags ersetzen `targets`.

## Plattformen (`catalog/platforms.toml`)

```toml
[xernel]
name = "Xernel"
freestanding = true                                  # ohne libc bauen
allocator = ["backends/xernel/allocator.c", "…"]     # Standard-Allocator der Plattform
toolchain = "cmake/toolchains/xernel-x86_64.cmake"   # Cross-Build
note = "…"

[web]
name = "Web (WebAssembly)"
wrapper = "emcmake"                                  # Programm, das cmake umhüllt

[console]
name = "Konsolen"
external = true       # Backends außerhalb dieses Repos
```

Die ID ist zugleich das Flag von `./nhal` (`--xernel`).

## Externe Backends (Overlay)

Einträge mit `policy = "external"` füllt ein Ordner außerhalb dieses Repos –
etwa das private Repo eines lizenzierten Konsolen-Entwicklers. NHAL selbst
enthält dafür nur die Schnittstelle. Aufbau (Vorlage:
`templates/console_overlay`):

```toml
# overlay.toml – macht eine externe Plattform baubar
[platforms.console]
allocator = ["backends/allocator.c"]  # Pfade relativ zum Overlay
toolchain = "toolchain.cmake"

# catalog/time/monotonic.toml – füllt einen external-Eintrag
id = "time.monotonic"
[platforms.console]
policy = "native"                     # native oder emulated
sources = ["backends/time/monotonic.c"]
```

Einbinden mit `./nhal build --console --external-backends ORDNER` oder
`-DNHAL_EXTERNAL_BACKEND_DIR=ORDNER` (mehrere durch `;`). Der Overlay-Ordner
kommt in den Include-Pfad der Backends. Geprüft wird:

- Nur Einträge mit `external` lassen sich füllen; native, geplante oder
  abgelehnte Einträge bleiben unverändert.
- Das Feature muss im Katalog stehen, die Quellen müssen existieren.
- Ohne `overlay.toml` bleibt eine externe Plattform nicht baubar.
- Fehlt einem Feature das Backend im Overlay, nennt die Meldung die Option.

## Neues Feature anlegen

1. Entwurf unter `docs/rfcs/` beschreiben (Semantik, Plattform-Unterschiede).
2. `catalog/<gruppe>/<name>.toml` mit `status = "draft"` anlegen.
3. Header und Implementierungen schreiben, dann den Status auf `experimental` setzen.
4. `python3 tools/nhalgen/nhalgen.py matrix` ausführen, damit die Matrix aktuell ist.

## Neue Version eines Features (mehrere Versionen gleichzeitig)

Ändert sich die Funktionstabelle inkompatibel, steigt `version`. Damit Apps
schrittweise umsteigen können, darf ein Backend die alten Tabellen weiter
anbieten:

1. Den alten Typ (`nhal_<feature>_v1`) und seinen Getter im Header behalten,
   den neuen (`_v2`) dazuschreiben; `version = 2` im Katalog.
2. Im Backend die neue Tabelle in `nhal_impl_<feature>` eintragen und die alten
   in `const void* const nhal_older_<feature>[N]` – Eintrag `k` ist Version
   `version - 1 - k`, `NULL` heißt: nicht mehr angeboten.
3. Im Katalog bei dieser Plattform `older = N` setzen.

Eine App darf dann `v1` und `v2` im Manifest anfordern und mit `nhal_get` beide
Tabellen holen; `init` und `shutdown` laufen einmal für alle Versionen.
Backends ohne `older` bleiben, wie sie sind (siehe `tests/core/versions_test.c`).
