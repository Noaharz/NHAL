"""Slang-Shader für alle NHAL-Backends übersetzen (zur Bauzeit).

Aus einer .slang-Datei entstehen je nach Ziel:
  msl   (Metal)   – je Einstiegspunkt übersetzt, in #ifdef NHAL_ENTRY_<entry>
  hlsl  (D3D12)   – ebenso; NHAL setzt die Makros beim Übersetzen
  spirv (Vulkan)  – ein Modul, Einstiegspunkte unter ihren Namen
  wgsl  (WebGPU)  – ein Modul mit allen Einstiegspunkten
Einstiegspunkte, Stufen und Workgroup-Größen kommen aus der Slang-Reflexion
([shader("…")] in der Datei). Ziele, die die Datei nicht unterstützt (z. B.
Mesh-Shader oder Raytracing für WebGPU), fehlen in der Ausgabe – das Backend
meldet dann NHAL_ERR_UNSUPPORTED.

slangc kommt aus --slangc, NHAL_SLANGC oder PATH.
"""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INCLUDE = ROOT / "include" / "nhal" / "shader"
TARGETS = ("msl", "hlsl", "spirv", "wgsl")
_SLANG_TARGET = {"msl": "metal", "hlsl": "hlsl", "spirv": "spirv", "wgsl": "wgsl"}
_MACRO = {"msl": "NHAL_TARGET_METAL", "hlsl": "NHAL_TARGET_HLSL", "spirv": "NHAL_TARGET_SPIRV", "wgsl": "NHAL_TARGET_WGSL"}
# NHAL_GFX_STAGE_* aus gfx/device.h
_STAGE = {"vertex": 1, "fragment": 2, "compute": 4, "amplification": 8, "mesh": 16}
_UNAVAILABLE = "E36107"  # „unavailable features in entry point“


class ShaderError(Exception):
    pass


@dataclass
class Entry:
    name: str
    stage: str
    threads: tuple[int, int, int] = (0, 0, 0)


@dataclass
class Result:
    name: str
    entries: list[Entry]
    outputs: dict[str, bytes] = field(default_factory=dict)  # Ziel → Inhalt
    skipped: dict[str, str] = field(default_factory=dict)    # Ziel → Grund


def find_slangc(explicit: str | None = None) -> str:
    for c in (explicit, os.environ.get("NHAL_SLANGC"), shutil.which("slangc")):
        if c and Path(c).is_file():
            return c
    raise ShaderError("slangc nicht gefunden – --slangc, NHAL_SLANGC oder PATH")


def _run(slangc: str, src: Path, target: str, extra: list[str], out: Path, includes: list[Path]) -> str | None:
    """Übersetzt; liefert None bei Erfolg, sonst die Meldung von slangc."""
    cmd = [slangc, str(src), "-target", _SLANG_TARGET[target], "-D", _MACRO[target], "-I", str(INCLUDE),
           "-warnings-disable", "39029", "-line-directive-mode", "none", "-o", str(out)]
    for i in includes:
        cmd += ["-I", str(i)]
    if target == "spirv":
        cmd.append("-fvk-use-entrypoint-name")
    p = subprocess.run(cmd + extra, capture_output=True, text=True)
    if p.returncode != 0 or not out.exists():
        return (p.stderr or p.stdout or "slangc ohne Ausgabe").strip()
    return None


def reflect(slangc: str, src: Path, includes: list[Path]) -> list[Entry]:
    with tempfile.TemporaryDirectory() as tmp:
        js = Path(tmp) / "r.json"
        err = _run(slangc, src, "spirv", ["-reflection-json", str(js)], Path(tmp) / "r.spv", includes)
        if err or not js.exists():
            raise ShaderError(f"{src.name}: Reflexion fehlgeschlagen\n{err}")
        data = json.loads(js.read_text())
    entries = []
    for e in data.get("entryPoints", []):
        if e["stage"] not in _STAGE:
            raise ShaderError(f"{src.name}: Stufe {e['stage']} von {e['name']} kennt NHAL nicht")
        t = e.get("threadGroupSize") or [0, 0, 0]
        entries.append(Entry(e["name"], e["stage"], (t[0], t[1], t[2])))
    if not entries:
        raise ShaderError(f"{src.name}: keine Einstiegspunkte ([shader(\"…\")] fehlt)")
    return entries


def compile_slang(src: Path, targets: tuple[str, ...] = TARGETS, slangc: str | None = None,
                  includes: list[Path] | None = None) -> Result:
    slangc = find_slangc(slangc)
    includes = includes or []
    entries = reflect(slangc, src, includes)
    res = Result(re.sub(r"\W", "_", src.stem), entries)
    with tempfile.TemporaryDirectory() as tmp:
        for t in targets:
            if t in ("msl", "hlsl"):
                parts, reason = [], None
                for e in entries:
                    out = Path(tmp) / f"{e.name}.{t}"
                    reason = _run(slangc, src, t, ["-entry", e.name], out, includes)
                    if reason:
                        break
                    parts.append(f"#ifdef NHAL_ENTRY_{e.name}\n{out.read_text()}\n#endif\n")
                if reason:
                    _skip_or_fail(res, src, t, reason)
                else:
                    res.outputs[t] = "".join(parts).encode()
            else:
                out = Path(tmp) / f"all.{t}"
                args = [a for e in entries for a in ("-entry", e.name)]
                reason = _run(slangc, src, t, args, out, includes)
                if reason:
                    _skip_or_fail(res, src, t, reason)
                else:
                    res.outputs[t] = out.read_bytes()
    return res


def _skip_or_fail(res: Result, src: Path, target: str, reason: str) -> None:
    if _UNAVAILABLE in reason:
        res.skipped[target] = "Funktionen fehlen auf diesem Ziel"
        return
    raise ShaderError(f"{src.name} ({target}):\n{reason}")


# ── Ausgabe ────────────────────────────────────────────────────────────────

_EXT = {"msl": "metal", "hlsl": "hlsl", "spirv": "spv", "wgsl": "wgsl"}


def write_files(res: Result, out_dir: Path) -> list[Path]:
    """Einzeldateien <name>.metal/.hlsl/.spv/.wgsl (für Rust, C# und eigene Lader)."""
    out_dir.mkdir(parents=True, exist_ok=True)
    paths = []
    for t, data in res.outputs.items():
        p = out_dir / f"{res.name}.{_EXT[t]}"
        p.write_bytes(data)
        paths.append(p)
    return paths


def _c_string(text: str) -> str:
    lines = text.splitlines(keepends=True)
    out = []
    for ln in lines:
        esc = ln.replace("\\", "\\\\").replace('"', '\\"').replace("\t", "\\t").replace("\n", "\\n").replace("\r", "")
        out.append(f'    "{esc}"')
    return "\n".join(out) if out else '    ""'


def _c_bytes(data: bytes, ctype: str) -> str:
    """Als Bytefeld – MSVC begrenzt String-Literale auf 64 KiB."""
    rows = [", ".join(f"0x{b:02x}" for b in data[i:i + 16]) for i in range(0, len(data), 16)]
    return f"static const {ctype}[] = {{\n    " + ",\n    ".join(rows) + "\n};\n"


def header(res: Result, src_name: str) -> str:
    n = res.name
    g = f"NHAL_SHADER_{n.upper()}_H"
    o = [f"/* Erzeugt von ./nhal shader aus {src_name} – nicht von Hand ändern. */",
         f"#ifndef {g}", f"#define {g}", "", '#include "nhal/features/gfx/device.h"', ""]
    for t, why in res.skipped.items():
        o.append(f"/* {t}: nicht erzeugt ({why}) */")
    for t in ("msl", "hlsl", "wgsl"):
        if t not in res.outputs:
            continue
        text = res.outputs[t].decode()
        if len(text) < 60000:
            o.append(f"static const char nhal_shader_{n}_{t}[] =\n{_c_string(text)};\n")
        else:
            o.append(_c_bytes(res.outputs[t] + b"\0", f"char nhal_shader_{n}_{t}"))
    if "spirv" in res.outputs:
        o.append(_c_bytes(res.outputs["spirv"], f"unsigned char nhal_shader_{n}_spirv"))
    o += ["#ifndef NHAL_SHADER_ENTRY_DEFINED", "#define NHAL_SHADER_ENTRY_DEFINED",
          "typedef struct nhal_shader_entry {", "    const char* name;",
          "    uint32_t stage;      /* NHAL_GFX_STAGE_* */",
          "    uint32_t threads[3]; /* aus [numthreads]; 0 bei Vertex und Fragment */",
          "} nhal_shader_entry;", "#endif", ""]
    rows = ",\n".join(f'    {{ "{e.name}", {_STAGE[e.stage]}u, {{ {e.threads[0]}u, {e.threads[1]}u, {e.threads[2]}u }} }}'
                      for e in res.entries)
    o.append(f"static const nhal_shader_entry nhal_shader_{n}_entries[{len(res.entries)}] = {{\n{rows}\n}};\n")
    f = lambda t: f"nhal_shader_{n}_{t}" if t in res.outputs else "NULL"
    spirv = (f"nhal_shader_{n}_spirv, sizeof nhal_shader_{n}_spirv") if "spirv" in res.outputs else "NULL, 0"
    o += [f"/* Beschreibung für shader_create; Zeiger zeigen auf statische Daten. */",
          f"static inline nhal_gfx_shader_desc nhal_shader_{n}(void) {{",
          f"    nhal_gfx_shader_desc d = {{ {f('msl')}, {f('wgsl')}, {f('hlsl')}, {spirv}, NULL }};",
          "    return d;", "}", "", f"#endif /* {g} */", ""]
    return "\n".join(o)


_SPIRV_BLOCK = re.compile(r"(static const unsigned char nhal_shader_\w+_spirv\[\] = \{)(.*?)(\};)", re.S)


def _split_spirv(text: str) -> tuple[str, bytes]:
    m = _SPIRV_BLOCK.search(text)
    if not m:
        return text, b""
    data = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", m.group(2)))
    return text[:m.start(2)] + text[m.end(2):], data


def compare_header(new: str, old: str) -> str | None:
    """Gleich bis auf die Nummerierung im SPIR-V? Liefert None oder den Grund.

    slangc nummeriert SPIR-V-IDs je nach Plattform anders (gleiches Modul,
    andere Reihenfolge). Verglichen werden daher: aller Text exakt, beim SPIR-V
    Länge und Kopf (Magic, Version, Generator, ID-Grenze)."""
    nt, ns = _split_spirv(new)
    ot, os_ = _split_spirv(old)
    if nt != ot:
        return "Text (MSL, HLSL, WGSL oder Einstiegspunkte) weicht ab"
    if len(ns) != len(os_) or ns[:20] != os_[:20]:
        return f"SPIR-V weicht ab ({len(os_)} → {len(ns)} Bytes)"
    return None


def main(args) -> int:
    targets = tuple(args.targets.split(",")) if args.targets else TARGETS
    bad = [t for t in targets if t not in TARGETS]
    if bad:
        raise ShaderError(f"unbekannte Ziele: {', '.join(bad)} (erlaubt: {', '.join(TARGETS)})")
    failed = False
    for src in args.files:
        res = compile_slang(src, targets, args.slangc, args.include)
        if args.files_out:
            for p in write_files(res, args.files_out):
                print(f"shader: {p}")
        if args.header_out:
            args.header_out.mkdir(parents=True, exist_ok=True)
            h = args.header_out / f"nhal_shader_{res.name}.h"
            h.write_text(header(res, src.name))
            print(f"shader: {h}")
        if args.compare:
            old = args.compare / f"nhal_shader_{res.name}.h"
            why = compare_header(header(res, src.name), old.read_text()) if old.exists() else "Header fehlt"
            if why:
                print(f"shader: {old.name} veraltet – {why}")
                failed = True
        ent = ", ".join(f"{e.name} ({e.stage})" for e in res.entries)
        miss = "".join(f"; ohne {t}" for t in res.skipped)
        print(f"shader: {src.name}: {ent} → {', '.join(res.outputs)}{miss}")
    return 1 if failed else 0
