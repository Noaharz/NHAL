#!/usr/bin/env python3
"""xernel_qemu – NHAL-Testprogramme auf Xernel in QEMU ausführen.

Jedes Programm läuft als App unter dem vollen Xernel (ab 0.35.0):
`cargo run --package xtask --release -- run --test --app <programm>`. Das
echte init startet Namensdienst, Dateiserver und crashd, dann die App mit
XERNEL_NAMES=6 und etwas Budget. Bestanden heißt: "…: alles in Ordnung" auf
der Konsole und "app beendet, Exit-Code 0".

  xernel_qemu.py --xernel-root <workspace> [--arch aarch64] <programm> [<programm> …]

Die Architektur kommt aus --arch, sonst aus XERNEL_ARCH (Standard x86_64);
sie muss zu der passen, für die die Programme gebaut sind.

Voraussetzungen: cargo (Xernel-Toolchain), qemu-system-x86_64 bzw.
qemu-system-aarch64, xorriso.
"""

from __future__ import annotations

import argparse
import re
import os
import signal
import subprocess
import sys
from pathlib import Path

PASS_MARK = "alles in Ordnung"
EXIT_RE = re.compile(r"app beendet, Exit-Code (\d+)")


# Programme, die zweimal hintereinander in derselben Sitzung laufen: Lauf 1 stürzt
# absichtlich ab (crashd schreibt den Bericht), Lauf 2 prüft ihn (crash_test).
RUN_TWICE = {"crash"}


def run_one(xernel_root: Path, arch: str, program: Path, timeout: float) -> tuple[bool, str]:
    """Startet das Programm als App unter dem vollen Xernel (names, vfs, crashd)."""
    env = dict(os.environ, XERNEL_TEST_TIMEOUT=str(int(timeout)))
    proc = subprocess.Popen(
        ["cargo", "run", "--package", "xtask", "--release", "--", "run", "--arch", arch.replace("_", "-"), "--test", "--app", str(program)]
        + (["--app", str(program)] if program.stem in RUN_TWICE else []),
        cwd=xernel_root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env,
        start_new_session=True,   # eigene Prozessgruppe: QEMU endet mit
    )
    lines: list[str] = []
    exit_code: int | None = None
    try:
        out, _ = proc.communicate(timeout=timeout + 120)  # Bauen der ISO kommt dazu
        lines = out.splitlines()
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        out, _ = proc.communicate(timeout=10)
        lines = (out or "").splitlines()
    for line in lines:  # der letzte Lauf zählt
        m = EXIT_RE.search(line)
        if m:
            exit_code = int(m.group(1))
    stem = program.stem
    passed = exit_code == 0 and any(PASS_MARK in l for l in lines)
    mine = [l for l in lines if stem in l and "xtask" not in l and "appN" not in l]
    if passed:
        return True, "\n".join(mine)
    why = f"Exit-Code {exit_code}" if exit_code is not None else "kein Exit-Code (Zeitüberschreitung oder Bootfehler)"
    # Zeilen des Programms (auch Prüfungen aus check.h) und das Ende der Ausgabe
    own = [l for l in lines if (stem in l or "fehlgeschlagen" in l) and "xtask" not in l]
    return False, why + "\n" + "\n".join(own + ["…"] + lines[-40:])


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="xernel_qemu", description=__doc__.splitlines()[0])
    ap.add_argument("--xernel-root", type=Path, default=os.environ.get("XERNEL_ROOT"))
    ap.add_argument("--arch", choices=["x86_64", "aarch64"], default=os.environ.get("XERNEL_ARCH") or "x86_64")
    ap.add_argument("--timeout", type=float, default=300.0, help="Sekunden je Programm (ohne Bauen)")
    ap.add_argument("programs", nargs="+", type=Path)
    args = ap.parse_args(argv)
    if not args.xernel_root or not (args.xernel_root / "xtask").is_dir():
        print("xernel_qemu: --xernel-root bzw. XERNEL_ROOT zeigt nicht auf den Xernel-Workspace",
              file=sys.stderr)
        return 1
    failed = 0
    for prog in args.programs:
        print(f"xernel_qemu: {prog.name} …", flush=True)
        ok, text = run_one(args.xernel_root.resolve(), args.arch, prog.resolve(), args.timeout)
        for line in text.splitlines():
            print(f"    {line}")
        print(f"xernel_qemu: {prog.name}: {'bestanden' if ok else 'FEHLGESCHLAGEN'}", flush=True)
        failed += 0 if ok else 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
