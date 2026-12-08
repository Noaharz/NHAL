#!/usr/bin/env python3
"""Erzeugt backends/common/text/unicode_data.h aus Pythons unicodedata.

Tabellen für die Normalisierung in text.truetype shape():
  - Kombinationsklassen (ccc) als Bereiche,
  - Marks (Allgemeine Kategorie Mn, Mc, Me) als Bereiche,
  - kanonische Zerlegungen in einem Schritt (ein oder zwei Zeichen), mit
    Kennzeichen, ob die Zerlegung wieder zusammengesetzt wird (primäre
    Komposition, also ohne Ausschlüsse und Einzelzeichen).
Hangul-Silben stehen nicht in der Tabelle (die zerlegt man rechnerisch).

Aufruf: python3 tools/unicode_data.py [ausgabe.h]
"""
import sys
import unicodedata as ud

MAX = 0x110000


def ranges(pred):
    out, start, val = [], None, None
    for cp in range(MAX + 1):
        v = pred(cp) if cp < MAX else None
        if v != val:
            if val:
                out.append((start, cp - 1, val))
            start, val = cp, v
    return out


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "backends/common/text/unicode_data.h"
    ccc = ranges(lambda cp: ud.combining(chr(cp)))
    marks = ranges(lambda cp: ud.category(chr(cp)) in ("Mn", "Mc", "Me"))
    decomp = []
    for cp in range(MAX):
        d = ud.decomposition(chr(cp))
        if not d or d.startswith("<") or 0xAC00 <= cp <= 0xD7A3:
            continue
        parts = [int(x, 16) for x in d.split()]
        assert 1 <= len(parts) <= 2, hex(cp)
        a, b = parts[0], parts[1] if len(parts) == 2 else 0
        composes = b != 0 and ud.normalize("NFC", chr(a) + chr(b)) == chr(cp)
        decomp.append((cp, a, b, composes))
    lines = [
        "/* Erzeugt von tools/unicode_data.py aus Unicode %s – nicht von Hand ändern. */" % ud.unidata_version,
        "#ifndef NHAL_TEXT_UNICODE_DATA_H",
        "#define NHAL_TEXT_UNICODE_DATA_H",
        "",
        "#include <stdint.h>",
        "",
        "/* Kombinationsklasse: Bereich lo..hi (hi in den unteren 24 Bit, Klasse oben). */",
        "typedef struct ucd_ccc { uint32_t lo, hi_ccc; } ucd_ccc;",
        "/* Mark-Bereich lo..hi. */",
        "typedef struct ucd_range { uint32_t lo, hi; } ucd_range;",
        "/* Zerlegung: cp (Bit 31 = setzt sich wieder zusammen) → a (+ b, 0 = Einzelzeichen). */",
        "typedef struct ucd_decomp { uint32_t cp, a, b; } ucd_decomp;",
        "",
        "#define UCD_COMPOSES 0x80000000u",
        "",
        "static const ucd_ccc ucd_ccc_table[%d] = {" % len(ccc),
    ]
    for lo, hi, v in ccc:
        lines.append("    {0x%X, 0x%X | %du << 24}," % (lo, hi, v))
    lines += ["};", "", "static const ucd_range ucd_mark_table[%d] = {" % len(marks)]
    row = []
    for lo, hi, _ in marks:
        row.append("{0x%X, 0x%X}," % (lo, hi))
        if len(row) == 6:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "", "static const ucd_decomp ucd_decomp_table[%d] = {" % len(decomp)]
    row = []
    for cp, a, b, c in decomp:
        row.append("{0x%X%s, 0x%X, 0x%X}," % (cp, " | UCD_COMPOSES" if c else "", a, b))
        if len(row) == 3:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "", "#endif", ""]
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print("%s: %d ccc-Bereiche, %d Mark-Bereiche, %d Zerlegungen" % (path, len(ccc), len(marks), len(decomp)))


if __name__ == "__main__":
    main()
