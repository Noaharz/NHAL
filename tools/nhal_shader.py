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
class Binding:
    name: str
    group: int
    slot: int
    kind: str       # NHAL_GFX_BIND_*
    dimension: str  # NHAL_GFX_DIM_*


@dataclass
class Result:
    name: str
    entries: list[Entry]
    bindings: list[Binding] = field(default_factory=list)
    constants_size: int = 0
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


_DECL = re.compile(r"NHAL_RESOURCE\(\s*([^,]+?)\s*,\s*(\w+)\s*,")


def _binding_kind(p: dict, declared: dict[str, str]) -> tuple[str, str] | None:
    """(Art, Dimension) einer Slot-Bindung aus der Reflexion; None = keine Bindung."""
    t = p["type"]
    decl = declared.get(p["name"], "")
    if t["kind"] == "constantBuffer":
        return "NHAL_GFX_BIND_UNIFORM_BUFFER", "NHAL_GFX_DIM_DEFAULT"
    if t["kind"] == "samplerState":
        cmp = decl.startswith("SamplerComparisonState")
        return ("NHAL_GFX_BIND_COMPARISON_SAMPLER" if cmp else "NHAL_GFX_BIND_SAMPLER"), "NHAL_GFX_DIM_DEFAULT"
    if t["kind"] != "resource":
        return None
    shape, rw = t.get("baseShape"), t.get("access") == "readWrite"
    if shape in ("structuredBuffer", "byteAddressBuffer"):
        return ("NHAL_GFX_BIND_STORAGE_BUFFER" if rw else "NHAL_GFX_BIND_READ_STORAGE_BUFFER"), "NHAL_GFX_DIM_DEFAULT"
    if shape == "accelerationStructure":
        return "NHAL_GFX_BIND_ACCELERATION_STRUCTURE", "NHAL_GFX_DIM_DEFAULT"
    if shape in ("texture2D", "textureCube"):
        if rw:
            return "NHAL_GFX_BIND_STORAGE_TEXTURE", "NHAL_GFX_DIM_DEFAULT"
        dim = "NHAL_GFX_DIM_CUBE" if shape == "textureCube" else "NHAL_GFX_DIM_2D_ARRAY" if t.get("array") else "NHAL_GFX_DIM_DEFAULT"
        kind = "NHAL_GFX_BIND_DEPTH_TEXTURE" if decl.startswith("NHAL_DEPTH_TEXTURE") else "NHAL_GFX_BIND_SAMPLED_TEXTURE"
        return kind, dim
    raise ShaderError(f"Ressource {p['name']} ({shape}) kennt NHAL nicht")


def _bindings(data: dict, src: Path) -> tuple[list[Binding], int]:
    declared = {m.group(2): m.group(1) for m in _DECL.finditer(src.read_text())}
    out, constants = [], 0
    for p in data.get("parameters", []):
        b = p.get("binding", {})
        if b.get("kind") == "pushConstantBuffer":
            sizes = p["type"].get("elementType", {}).get("sizes", [])
            constants = next((x["value"] for x in sizes if x.get("kind") == "uniform"), 0)
            continue
        if b.get("kind") != "descriptorTableSlot":
            continue
        k = _binding_kind(p, declared)
        if k:
            out.append(Binding(p["name"], b.get("space", 0), b["index"], *k))
    seen: dict[int, str] = {}
    for b in out:  # NHAL: ein Slot nur einmal je Pipeline, über Gruppen und Arten hinweg
        if b.slot in seen:
            raise ShaderError(f"{src.name}: Slot {b.slot} doppelt ({seen[b.slot]} und {b.name}) – "
                              "WGSL und Vulkan verlangen eindeutige Slots")
        seen[b.slot] = b.name
    return sorted(out, key=lambda x: (x.group, x.slot)), constants


def reflect(slangc: str, src: Path, includes: list[Path]) -> list[Entry]:
    with tempfile.TemporaryDirectory() as tmp:
        js = Path(tmp) / "r.json"
        err = _run(slangc, src, "spirv", ["-reflection-json", str(js)], Path(tmp) / "r.spv", includes)
        if err or not js.exists():
            raise ShaderError(f"{src.name}: Reflexion fehlgeschlagen\n{err}")
        data = json.loads(js.read_text())
    reflect.last = data  # für _bindings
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
    res.bindings, res.constants_size = _bindings(reflect.last, src)
    allowed = _declared_targets(src)
    with tempfile.TemporaryDirectory() as tmp:
        for t in targets:
            if allowed is not None and t not in allowed:
                res.skipped[t] = "im Shader ausgeschlossen (// nhal: targets)"
                continue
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


_TARGETS_LINE = re.compile(r"^\s*//\s*nhal:\s*targets\s+(.+?)\s*$", re.M)


def _declared_targets(src: Path) -> set[str] | None:
    """Ziele aus „// nhal: targets msl spirv“ (z. B. für Zeiger); None = alle."""
    m = _TARGETS_LINE.search(src.read_text(encoding="utf-8"))
    if not m:
        return None
    names = set(m.group(1).replace(",", " ").split())
    bad = names - set(TARGETS)
    if bad or not names:
        raise ShaderError(f"{src.name}: unbekannte Ziele in „// nhal: targets“: {', '.join(sorted(bad)) or '(keine)'}")
    return names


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


def _binding_stages(res: Result) -> int:
    """Nur Compute → COMPUTE (verlangen die Backends); sonst alle Render- bzw. Mesh-Stufen."""
    other = {_STAGE[e.stage] for e in res.entries if e.stage != "compute"}
    return sum(other) if other else _STAGE["compute"]


def _binding_table(res: Result) -> list[str]:
    n = res.name
    o = ["#ifndef NHAL_SHADER_BINDING_DEFINED", "#define NHAL_SHADER_BINDING_DEFINED",
         "typedef struct nhal_shader_binding {",
         "    uint32_t group;             /* 0 = Slot-Bindung der Pipeline, 1–2 = Gruppen-Layout */",
         "    nhal_gfx_binding_desc desc; /* Storage-Texturen: storage_format selbst setzen */",
         "    const char* name;",
         "} nhal_shader_binding;", "#endif", ""]
    st = _binding_stages(res)
    rows = [f'    {{ {b.group}u, {{ {b.slot}u, {b.kind}, {st}u, NHAL_GFX_FORMAT_NONE, {b.dimension} }}, "{b.name}" }}'
            for b in res.bindings]
    count = len(rows)
    if not rows:  # C kennt keine leeren Felder
        rows = ['    { 0u, { 0u, NHAL_GFX_BIND_UNIFORM_BUFFER, 0u, NHAL_GFX_FORMAT_NONE, NHAL_GFX_DIM_DEFAULT }, NULL }']
    o.append(f"/* Bindungen aus der Slang-Reflexion; Stufen: alle des Moduls ({st}). */")
    o.append(f"#define NHAL_SHADER_{n.upper()}_BINDING_COUNT {count}u")
    o.append(f"static const nhal_shader_binding nhal_shader_{n}_bindings[{max(count, 1)}] = {{\n" + ",\n".join(rows) + "\n};")
    o.append(f"#define NHAL_SHADER_{n.upper()}_CONSTANTS_SIZE {res.constants_size}u /* Push-Konstanten in Bytes */")
    o.append("")
    return o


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
    o += _binding_table(res)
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
