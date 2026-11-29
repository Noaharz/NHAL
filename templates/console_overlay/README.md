# Vorlage: externe Backends (Katalog-Overlay)

Konsolen-SDKs stehen unter NDA. Ihre Backends gehören deshalb nicht in dieses
Repo, sondern in ein privates Repo lizenzierter Entwickler. Diese Vorlage zeigt,
wie so ein Repo aussieht und wie NHAL es einbindet.

Ein Overlay füllt nur Katalog-Einträge mit `policy = "external"`. Alles andere
(Schnittstellen, Prüfungen, Tests) bleibt NHAL – die Backends halten sich an
dieselbe Semantik wie überall.

```
overlay.toml                  Plattformdaten: Allocator, Toolchain
catalog/<gruppe>/<name>.toml  je Feature: [platforms.console] mit sources
backends/…                    die Quellen (Pfade relativ zum Overlay)
```

Einbinden:

```sh
./nhal build --console --external-backends /pfad/zum/overlay
# oder direkt mit CMake:
cmake -S nhal -B build -DNHAL_PLATFORM=console -DNHAL_EXTERNAL_BACKEND_DIR=/pfad/zum/overlay
```

Die Dateien hier sind **Platzhalter** auf Basis von C11 (`timespec_get`,
`aligned_alloc`), damit die Vorlage auf jedem Rechner baut. Für eine echte
Konsole ersetzt man sie durch die Uhr, den Allocator und die Toolchain des SDKs.
Weitere Features kommen als eigene Dateien unter `catalog/` dazu.
