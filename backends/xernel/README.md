# Backend: Xernel

Xernel ist ein eigenständiges Betriebssystem (Mikrokernel in Rust, x86_64),
so wie Linux eines ist, und für NHAL eine Plattform wie jede andere: `--xernel`.
NHAL nutzt die C-Bibliothek von Xernel, **xlibc**.

## Bauen und testen

```sh
export XERNEL_ROOT=<pfad>/Xernel/Xernel      # Xernel-Workspace (enthält libs/xlibc)
./nhal build --xernel                        # Bibliothek und Testprogramme
./nhal build --xernel --test                 # dazu: Tests in QEMU auf Xernel ausführen
```

- `cmake/toolchains/xernel-x86_64.cmake` übersetzt mit clang nach den Regeln
  des Xernel-Userlands: kein SSE/MMX, keine Red Zone, statisch, nicht
  positionsunabhängig. Gelinkt wird mit `rust-lld`, dem Linkerskript des
  Userlands und `libxlibc.a` (inklusive `crt0`).
- Vorher muss `libxlibc.a` gebaut sein (im Xernel-Workspace, siehe dessen
  xlibc-Doku). `XERNEL_PROFILE=release` nimmt die Release-Variante, Standard
  ist `debug`.
- `--test` startet jedes Testprogramm mit `cargo xtask run --init <programm>`
  als `init.elf` in QEMU, liest die serielle Konsole und wertet das Ergebnis
  aus (`tools/xernel_qemu.py`). Am Xernel-Workspace selbst ändert das nichts.

Gebraucht werden `clang`, `cargo` mit der Xernel-Toolchain (bringt `llvm-ar`
und `rust-lld` mit), `qemu-system-x86_64` und `xorriso`.

## Was NHAL auf Xernel nutzt

| Xernel / xlibc | NHAL |
|---|---|
| `malloc`/`free` | Standard-Allocator (`allocator.c`). Ausrichtungen über 16 Byte richtet NHAL selbst aus, weil xlibc kein `aligned_alloc` hat |
| – | `mem.pool`, `mem.frame`, `audio.mixer`, `audio.decode`, `input.state`, `input.actions`, `compute.tensor_basic` (plattformunabhängig, laufen nativ) |
| `clock_gettime(CLOCK_MONOTONIC)`, `clock_getres` (ab Xernel 0.31.0, `SYS_CLOCK_NS`) | `time.monotonic` über das POSIX-Backend; in QEMU 17 ns Auflösung. Xernel kennt keinen Ruhezustand, die Uhr läuft durch |
| `uname`, `sysconf(_SC_PAGESIZE, _SC_NPROCESSORS_ONLN, _SC_PHYS_PAGES)` (ab Xernel 0.32.0) | `sys.info` über das POSIX-Backend; CPU-Name aus `uname.version` |
| Dateien in xlibc (`open`, `pread`, `pwrite`, `stat`, `opendir` …, ab 0.33.0) | `fs.file` über das POSIX-Backend. Flüchtige Ramdisk, Dateien höchstens 1 MiB, höchstens 32 offene Dateien, kein `rename` |
| `pthread.h`, `nanosleep` (ab 0.36.0) | `thread.basic`, `thread.scheduler`, `fs.async_read`, `fs.async_write`. Höchstens 16 Threads je Prozess, alle auf einer CPU; Zeitlimits bis zu einem Timer-Tick (16 ms) länger als verlangt |
| `<xernel/ipc.h>`: Endpunkte, Call/Reply, Marken, Namensdienst | `ipc.local_socket` (eigenes Backend): Server mit Endpunkt und Empfangs-Thread unter `nhal.<name>`, Client holt und schickt Daten per Call (104 Bytes je Nachricht), Puffer 64 KiB je Richtung. `wait()` beim Client fragt im Millisekundentakt. Ein Endpunkt je Prozess, der bleibt (Xernel gibt Endpunkte nicht frei); Namen abgestürzter Server bleiben belegt; höchstens 16 Server und 64 Verbindungen je Prozess |
| `<xernel/crashd.h>` (ab 0.35.0) | `sys.crash_report` (eigenes Backend): Berichte von crashd in `/var/crash/<app>-<pid>.txt`, ohne Stack-Abzug; überleben keinen Neustart |

## Tests in QEMU

`tools/xernel_qemu.py` startet jedes Testprogramm als App unter dem vollen
System (`cargo run --package xtask --release -- run --test --app <elf>`): das
echte init startet Namensdienst, Dateiserver und crashd, dann die App.
`crash_test` läuft zweimal in derselben Sitzung (Lauf 1 stürzt absichtlich ab).

## Was noch fehlt (und warum)

| Feature | Grund | Was Xernel bräuchte |
|---|---|---|
| `net.*` | Der TCP/IP-Stack läuft noch in init | Netzstack-Server mit Socket-API in xlibc |
| Fenster, Grafik, Audio-Ausgabe, Gamepads | keine Treiber bzw. Server | eigene große Kapitel in Xernel |

Alles nur auf x86_64; aarch64 und riscv64 haben in Xernel noch keinen Timer,
Kontextwechsel und User-Mode.

Hinweis: `printf` in xlibc kann Gleitkomma erst ab Xernel 0.37.0; davor
werden `%f`, `%.1f` wörtlich ausgegeben. In NHAL betrifft das nur Testausgaben.

Für `ipc.local_socket` würde eine Frist für CALL helfen: Dann bliebe ein
Client nicht hängen, wenn sein Server mitten in einer Anfrage stirbt.
