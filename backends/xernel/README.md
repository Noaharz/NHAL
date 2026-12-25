# Backend: Xernel

Xernel ist ein eigenständiges Betriebssystem (Mikrokernel in Rust, x86_64 und AArch64),
so wie Linux eines ist, und für NHAL eine Plattform wie jede andere: `--xernel`.
NHAL nutzt die C-Bibliothek von Xernel, **xlibc**.

## Bauen und testen

```sh
export XERNEL_ROOT=<pfad>/Xernel/Xernel      # Xernel-Workspace (enthält libs/xlibc)
./nhal build --xernel                        # Bibliothek und Testprogramme
./nhal build --xernel --test                 # dazu: Tests in QEMU auf Xernel ausführen
XERNEL_ARCH=aarch64 ./nhal build --xernel    # dasselbe für AArch64 (Standard: x86_64)
```

- `cmake/toolchains/xernel.cmake` übersetzt mit clang nach den Regeln des
  Xernel-Userlands, für die Architektur aus `XERNEL_ARCH` (`x86_64` oder
  `aarch64`): auf x86_64 kein SSE/MMX und keine Red Zone, auf AArch64
  ARMv8-A ohne ausgelagerte Atomics; immer statisch, nicht
  positionsunabhängig. `xernel-x86_64.cmake` und `xernel-aarch64.cmake`
  setzen nur die Architektur fest. Gelinkt wird mit `rust-lld`, dem Linkerskript des
  Userlands und `libxlibc.a` (inklusive `crt0`).
- Vorher muss `libxlibc.a` gebaut sein (im Xernel-Workspace, siehe dessen
  xlibc-Doku). `XERNEL_PROFILE=release` nimmt die Release-Variante, Standard
  ist `debug`.
- `--test` startet jedes Testprogramm mit `cargo xtask run --init <programm>`
  als `init.elf` in QEMU, liest die serielle Konsole und wertet das Ergebnis
  aus (`tools/xernel_qemu.py`). Am Xernel-Workspace selbst ändert das nichts.

Gebraucht werden `clang`, `cargo` mit der Xernel-Toolchain (bringt `llvm-ar`
und `rust-lld` mit), `qemu-system-x86_64` bzw. `qemu-system-aarch64` und `xorriso`.
`tools/xernel_qemu.py --arch aarch64` testet auf AArch64.

## Was NHAL auf Xernel nutzt

| Xernel / xlibc | NHAL |
|---|---|
| `malloc`/`free` | Standard-Allocator (`allocator.c`). Ausrichtungen über 16 Byte richtet NHAL selbst aus, weil xlibc kein `aligned_alloc` hat |
| – | `mem.pool`, `mem.frame`, `audio.mixer`, `audio.decode`, `input.state`, `input.actions`, `compute.tensor_basic` (plattformunabhängig, laufen nativ) |
| `clock_gettime(CLOCK_MONOTONIC)`, `clock_getres` (ab Xernel 0.31.0, `SYS_CLOCK_NS`) | `time.monotonic` über das POSIX-Backend; in QEMU 17 ns Auflösung. Xernel kennt keinen Ruhezustand, die Uhr läuft durch |
| `uname`, `sysconf(_SC_PAGESIZE, _SC_NPROCESSORS_ONLN, _SC_PHYS_PAGES)` (ab Xernel 0.32.0) | `sys.info` über das POSIX-Backend; CPU-Name aus `uname.version` |
| Dateien in xlibc (`open`, `pread`, `pwrite`, `stat`, `opendir` …, ab 0.33.0) | `fs.file` über das POSIX-Backend. Ramdisk flüchtig, `/data` dauerhaft (ab 0.41.0, Blocktreiber); Dateien höchstens 1 MiB, höchstens 32 offene Dateien, kein `rename` |
| `pthread.h`, `nanosleep` (ab 0.36.0) | `thread.basic`, `thread.scheduler`, `fs.async_read`, `fs.async_write`. Höchstens 16 Threads je Prozess, ab 0.48.0 auf allen CPU-Kernen; Zeitlimits bis zu einem Timer-Tick (16 ms) länger als verlangt |
| `<xernel/ipc.h>`: Endpunkte, Call/Reply, Marken, Namensdienst | `ipc.local_socket` (eigenes Backend): Server mit Endpunkt und Empfangs-Thread unter `nhal.<name>`, Client holt und schickt Daten per Call (104 Bytes je Nachricht), Puffer 64 KiB je Richtung. `wait()` beim Client fragt im Millisekundentakt. Calls mit Frist (ab 0.38.0): Stirbt der Server, gilt die Verbindung sofort als geschlossen; Namen toter Server räumt Xernel ab. Ein Endpunkt je Prozess; höchstens 16 Server und 64 Verbindungen je Prozess |
| Sockets in xlibc (`socket`, `connect`, `send`, `recv`, `SO_RCVTIMEO`; Netz-Server ab 0.42.0; `bind`/`listen`/`accept`, UDP ab 0.49.0; `shutdown`, `O_NONBLOCK` ab 0.50.0) | `net.socket_tcp` (eigenes Backend): Clients und Server über IPv4; `connect` wartet, bis die Verbindung steht; `wait` liest bzw. nimmt mit Frist vor (`recv`/`accept` mit `SO_RCVTIMEO`); höchstens 16 wartende Verbindungen, kein TIME_WAIT; `set_nodelay(true)` ohne Wirkung (Xernel sendet ohne Nagle). `net.socket_udp` (eigenes Backend): IPv4, Datagramme bis 1472 Bytes, Kürzung erkennt NHAL über einen eigenen Puffer. Adressen als Text in beiden Familien, IPv6-Sockets UNSUPPORTED |
| `getaddrinfo` in xlibc (ab 0.49.0: DNS über UDP an den Server aus DHCP) | `net.resolve` (eigenes Backend): nur IPv4, keine hosts-Datei; in QEMU löst `example.com` über den Namensdienst des Rechners auf |
| Umgebung `XERNEL_DATA_DIR=/data` (init) | `sys.shell` (eigenes Backend): Nutzerdaten unter `/data/<app>`, Programm- und Ressourcenordner `/`; `open` UNSUPPORTED |
| `<xernel/proc.h>`: `xernel_spawnv` (angehalten), Fähigkeiten weitergeben, `xernel_resume`, `xernel_wait`, `xernel_kill` | `proc.spawn` (eigenes Backend): Programme nach Image-Namen starten, Argumente und Umgebung, Namensdienst und 1 KiB Speicherbudget für das Kind, warten, beenden (15, dann 9). Leitungen, Ausgabe in Dateien, Arbeitsordner, KEEP_RUNNING und Pseudo-Terminals UNSUPPORTED |
| `<xernel/crashd.h>` (ab 0.35.0) | `sys.crash_report` (eigenes Backend): Berichte von crashd in `/var/crash/<app>-<pid>.txt`, ohne Stack-Abzug; überleben keinen Neustart |

## Tests in QEMU

`tools/xernel_qemu.py` startet jedes Testprogramm als App unter dem vollen
System (`cargo run --package xtask --release -- run --test --app <elf>`): das
echte init startet Namensdienst, Dateiserver und crashd, dann die App.
`crash_test` läuft zweimal in derselben Sitzung (Lauf 1 stürzt absichtlich ab).
`tcp_test` spricht mit dem Echo-Server, den QEMU im Test-Netz unter
`10.0.2.100:9` bereitstellt, und prüft Server und Client über Loopback.
Über die Leitung pausiert Xernel 0.50 teils mehrere Sekunden
(Neuübertragung); das Echo hat darum eine Frist von 30 s. Apps bekommen beim Start nur begrenzt Speicher:
große statische Puffer (mehrere MiB) lassen den Start scheitern.

## Was noch fehlt (und warum)

| Feature | Grund | Was Xernel bräuchte |
|---|---|---|
| IPv6 | Der Netz-Server kennt nur IPv4 | IPv6 im Netz-Server und in xlibc |
| Fenster, Grafik, Gamepads | gpu ist virtio-gpu 2D (keine Shader), kein Fenster- oder Eingabedienst für Apps | 3D-fähige GPU-Schnittstelle, Fensterdienst |
| `audio.output`, `audio.input` | snd spielt nur ab und hat nur ein Rust-Protokoll | C-Schnittstelle in xlibc, Aufnahme-Strom |
| `net.tls`, `sys.random` | keine sichere Zufallsquelle für Apps, keine TLS-Bibliothek | Zufallsquelle (z. B. `getentropy`), TLS-Bibliothek |
| `net.websocket`, `net.http`, `net.poll` | connect und send warten in xlibc; die gemeinsame Socket-Schicht von NHAL ist noch nicht an Xernel angepasst | nicht blockierendes connect/send |
| `fs.file`: rename, Rechte, Links, Sperren; Grenzen 1 MiB je Datei, 32 offene Dateien | Dateiserver kann das nicht | rename, Metadaten, größere Dateien |
| `proc.spawn`: Leitungen, Dateien, Arbeitsordner, Pseudo-Terminals | keine Pipes, kein dup, kein cwd | Pipes und Handle-Weitergabe |
| `sys.stop_request` | keine Signale an Apps | Beenden-Nachricht an Apps |
| `sys.library` | nur statische Programme | dynamisches Laden |

Geprüft auf x86_64 und AArch64 (alle Testprogramme in QEMU).

Hinweis: `printf` in xlibc kann Gleitkomma erst ab Xernel 0.37.0; davor
werden `%f`, `%.1f` wörtlich ausgegeben. In NHAL betrifft das nur Testausgaben.
