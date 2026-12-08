#!/usr/bin/env python3
"""Erzeugt backends/common/text/unicode_data.h aus Pythons unicodedata.

Tabellen für die Normalisierung in text.truetype shape():
  - Kombinationsklassen (ccc) als Bereiche,
  - Marks (Allgemeine Kategorie Mn, Mc, Me) als Bereiche,
  - kanonische Zerlegungen in einem Schritt (ein oder zwei Zeichen), mit
    Kennzeichen, ob die Zerlegung wieder zusammengesetzt wird (primäre
    Komposition, also ohne Ausschlüsse und Einzelzeichen).
Hangul-Silben stehen nicht in der Tabelle (die zerlegt man rechnerisch).
  - Verbindungsart (Joining_Type, für Arabisch, Syrisch, N'Ko, Mongolisch …)
    als Bereiche, Syrisch Alaph und Dalath/Rish als eigene Werte. Python
    kennt sie nicht; sie kommen aus ICU (gleiche Unicode-Version nötig).
  - Indische Kategorie und Position je Zeichen (aus Indic_Syllabic_Category
    und Indic_Positional_Category von ICU), abgebildet wie HarfBuzz
    (gen-indic-table.py): Kategorien, Matra-Positionen je Schrift, Ausnahmen.
  - USE-Kategorie je Zeichen (Universal Shaping Engine) nach den Regeln von
    HarfBuzz (gen-use-table.py) aus Indic_Syllabic_Category,
    Indic_Positional_Category, Joining_Type, Allgemeiner Kategorie und
    Default_Ignorable_Code_Point. Microsofts Zusatzdatei mit Werten, die sich
    nicht ableiten lassen, ist nicht eingearbeitet; Marks ohne syllabische
    Kategorie gelten stattdessen als Konsonanten-Modifikatoren.

Aufruf: ICU_LIB=<pfad zu libicuuc> python3 tools/unicode_data.py [ausgabe.h]
z. B. ICU_LIB="$(brew --prefix icu4c@78)/lib/libicuuc.dylib" (ICU 78 = Unicode 17)
"""
import ctypes
import os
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


def icu_lib():
    path = os.environ.get("ICU_LIB")
    if not path:
        sys.exit("ICU_LIB fehlt: Pfad zu libicuuc einer ICU mit Unicode %s" % ud.unidata_version)
    lib = ctypes.CDLL(path)
    for v in range(99, 49, -1):
        if hasattr(lib, "u_getIntPropertyValue_%d" % v):
            prop = getattr(lib, "u_getIntPropertyValue_%d" % v)
            name = getattr(lib, "u_getPropertyValueName_%d" % v)
            prop.restype = ctypes.c_int32
            prop.argtypes = [ctypes.c_int32, ctypes.c_int]
            name.restype = ctypes.c_char_p
            name.argtypes = [ctypes.c_int, ctypes.c_int32, ctypes.c_int]
            return prop, name
    sys.exit("u_getIntPropertyValue nicht gefunden")


# Indisch: Kategorien und Positionen wie HarfBuzz
INDIC_CATS = ["X", "C", "V", "N", "H", "ZWNJ", "ZWJ", "M", "SM", "VD", "A", "PLACEHOLDER", "DOTTEDCIRCLE", "RS",
              "MPst", "Repha", "Ra", "CM", "Symbol", "CS", "SMPst"]
INDIC_POS = ["START", "RA_TO_BECOME_REPH", "PRE_M", "PRE_C", "BASE_C", "AFTER_MAIN", "ABOVE_C", "BEFORE_SUB",
             "BELOW_C", "AFTER_SUB", "BEFORE_POST", "POST_C", "AFTER_POST", "SMVD", "END"]
ISC_MAP = {
    "Other": "X", "Avagraha": "Symbol", "Bindu": "SM", "Brahmi_Joining_Number": "PLACEHOLDER",
    "Cantillation_Mark": "A", "Consonant": "C", "Consonant_Dead": "C", "Consonant_Final": "CM",
    "Consonant_Head_Letter": "C", "Consonant_Initial_Postfixed": "C", "Consonant_Killer": "M",
    "Consonant_Medial": "CM", "Consonant_Placeholder": "PLACEHOLDER", "Consonant_Preceding_Repha": "Repha",
    "Consonant_Prefixed": "X", "Consonant_Subjoined": "CM", "Consonant_Succeeding_Repha": "CM",
    "Consonant_With_Stacker": "CS", "Gemination_Mark": "SM", "Invisible_Stacker": "H", "Joiner": "ZWJ",
    "Modifying_Letter": "X", "Non_Joiner": "ZWNJ", "Nukta": "N", "Number": "PLACEHOLDER",
    "Number_Joiner": "PLACEHOLDER", "Pure_Killer": "M", "Register_Shifter": "RS", "Syllable_Modifier": "SM",
    "Tone_Letter": "X", "Tone_Mark": "N", "Virama": "H", "Visarga": "SM", "Vowel": "V", "Vowel_Dependent": "M",
    "Vowel_Independent": "V",
}
IPC_MAP = {
    "Not_Applicable": "END", "Left": "PRE_C", "Top": "ABOVE_C", "Bottom": "BELOW_C", "Right": "POST_C",
    "Bottom_And_Right": "POST_C", "Left_And_Right": "POST_C", "Top_And_Bottom": "BELOW_C",
    "Top_And_Bottom_And_Left": "BELOW_C", "Top_And_Bottom_And_Right": "POST_C", "Top_And_Left": "ABOVE_C",
    "Top_And_Left_And_Right": "POST_C", "Top_And_Right": "POST_C", "Overstruck": "AFTER_MAIN",
    "Visual_Order_Left": "PRE_M",
}
CAT_OVERRIDES = {0x0953: "SM", 0x0954: "SM", 0x0A72: "C", 0x0A73: "C", 0x1CF5: "C", 0x1CF6: "C", 0x1CED: "A",
                 0x0A51: "M", 0x11301: "SM", 0x11302: "SM", 0x11303: "SM", 0x1133B: "N", 0x1133C: "N",
                 0x0AFB: "N", 0x0B55: "N", 0x09FC: "PLACEHOLDER", 0x0C80: "PLACEHOLDER", 0x0D04: "PLACEHOLDER",
                 0x25CC: "DOTTEDCIRCLE", 0x200C: "ZWNJ", 0x200D: "ZWJ", 0x2010: "PLACEHOLDER", 0x2011: "PLACEHOLDER"}
for _u in range(0x1CE2, 0x1CE9):
    CAT_OVERRIDES[_u] = "A"
for _u in list(range(0xA8F2, 0xA8F8)) + list(range(0x1CE9, 0x1CED)) + list(range(0x1CEE, 0x1CF2)):
    CAT_OVERRIDES[_u] = "Symbol"
# Allgemeine Platzhalter wie HarfBuzz (Ziffern, Bindestriche, Punkte, Kästchen)
for _u in [0x2D, 0xA0, 0xD7, 0x2022] + list(range(0x30, 0x3A)) + list(range(0x2010, 0x2016)) + list(range(0x25FB, 0x25FF)):
    CAT_OVERRIDES[_u] = "PLACEHOLDER"
for _u in (0x0930, 0x09B0, 0x09F0, 0x0A30, 0x0AB0, 0x0B30, 0x0BB0, 0x0C30, 0x0CB0, 0x0D30):
    CAT_OVERRIDES[_u] = "Ra"
POS_OVERRIDES = {0x0A51: "BELOW_C", 0x0B01: "BEFORE_SUB"}
BLOCKS = [(0x0900, "Devanagari"), (0x0980, "Bengali"), (0x0A00, "Gurmukhi"), (0x0A80, "Gujarati"),
          (0x0B00, "Oriya"), (0x0B80, "Tamil"), (0x0C00, "Telugu"), (0x0C80, "Kannada"), (0x0D00, "Malayalam"),
          (0x0D80, "Sinhala")]


def indic_block(u):
    for lo, name in BLOCKS:
        if lo <= u < lo + 0x80:
            return name
    return ""


def matra_position(u, pos, block):
    if pos == "PRE_C":
        return "PRE_M"
    if pos == "POST_C":
        return {"Devanagari": "AFTER_SUB", "Bengali": "AFTER_POST", "Gurmukhi": "AFTER_POST",
                "Gujarati": "AFTER_POST", "Oriya": "AFTER_POST", "Tamil": "AFTER_POST",
                "Telugu": "BEFORE_SUB" if u <= 0x0C42 else "AFTER_SUB",
                "Kannada": "BEFORE_SUB" if u < 0x0CC3 or u > 0x0CD6 else "AFTER_SUB",
                "Malayalam": "AFTER_POST"}.get(block, "AFTER_SUB")
    if pos == "ABOVE_C":
        return {"Devanagari": "AFTER_SUB", "Gurmukhi": "AFTER_POST", "Gujarati": "AFTER_SUB",
                "Oriya": "AFTER_MAIN", "Tamil": "AFTER_SUB", "Telugu": "BEFORE_SUB",
                "Kannada": "BEFORE_SUB"}.get(block, "AFTER_SUB")
    if pos == "BELOW_C":
        return {"Devanagari": "AFTER_SUB", "Bengali": "AFTER_SUB", "Gurmukhi": "AFTER_POST",
                "Gujarati": "AFTER_POST", "Oriya": "AFTER_SUB", "Tamil": "AFTER_POST", "Telugu": "BEFORE_SUB",
                "Kannada": "BEFORE_SUB", "Malayalam": "AFTER_POST"}.get(block, "BELOW_C")
    return pos


def indic_value(prop, name):
    ISC, IPC = 0x1017, 0x1016
    def value(u):
        isc = name(ISC, prop(u, ISC), 1).decode()
        ipc = name(IPC, prop(u, IPC), 1).decode()
        cat = CAT_OVERRIDES.get(u, ISC_MAP.get(isc, "X"))
        pos = IPC_MAP.get(ipc, "END")
        if cat not in ("CM", "SM", "RS", "M", "MPst"):
            pos = "END"
        if cat in ("C", "CS", "Ra", "CM", "V", "PLACEHOLDER", "DOTTEDCIRCLE"):
            pos = "BASE_C"
        elif cat in ("M", "MPst"):
            pos = matra_position(u, pos, indic_block(u))
        elif cat in ("SM", "SMPst", "VD", "A", "Symbol"):
            pos = "SMVD"
        pos = POS_OVERRIDES.get(u, pos)
        if cat == "X":
            return None
        return INDIC_CATS.index(cat) | INDIC_POS.index(pos) << 8
    return value


def indic_table(prop, name):
    value = indic_value(prop, name)
    spans = [(0x0000, 0x0DFF), (0x1CD0, 0x1CFF), (0x2000, 0x206F), (0x25CC, 0x25CC), (0x25FB, 0x25FE), (0xA8E0, 0xA8FF),
             (0x11300, 0x1137F)]
    out = []
    for lo, hi in spans:
        start, cur = None, None
        for u in range(lo, hi + 2):
            v = value(u) if u <= hi else None
            if v != cur:
                if cur is not None:
                    out.append((start, u - 1, cur))
                start, cur = u, v
    return out


# USE: Kategorien (Reihenfolge = Nummer in C) und Positionen wie HarfBuzz
USE_CATS = ["O", "B", "N", "GB", "CGJ", "SUB", "H", "HN", "ZWNJ", "WJ", "R", "VPre", "VMPre", "FAbv", "FBlw", "FPst",
            "MAbv", "MBlw", "MPst", "MPre", "CMAbv", "CMBlw", "VAbv", "VBlw", "VPst", "VMAbv", "VMBlw", "VMPst",
            "SMAbv", "SMBlw", "CS", "IS", "FMAbv", "FMBlw", "FMPst", "Sk", "G", "J", "SB", "SE", "HVM", "HM", "HR", "RK"]
USE_POS = {
    "F": {"Abv": ["Top"], "Blw": ["Bottom"], "Pst": ["Right"]},
    "M": {"Abv": ["Top"], "Blw": ["Bottom", "Bottom_And_Left", "Bottom_And_Right"], "Pst": ["Right"],
          "Pre": ["Left", "Top_And_Bottom_And_Left"]},
    "CM": {"Abv": ["Top"], "Blw": ["Bottom", "Overstruck"]},
    "V": {"Abv": ["Top", "Top_And_Bottom", "Top_And_Bottom_And_Right", "Top_And_Right"],
          "Blw": ["Bottom", "Overstruck", "Bottom_And_Right"], "Pst": ["Right"],
          "Pre": ["Left", "Top_And_Left", "Top_And_Left_And_Right", "Left_And_Right"]},
    "VM": {"Abv": ["Top"], "Blw": ["Bottom", "Overstruck"], "Pst": ["Right"], "Pre": ["Left"]},
    "SM": {"Abv": ["Top"], "Blw": ["Bottom"]},
    "FM": {"Abv": ["Top"], "Blw": ["Bottom"], "Pst": ["Not_Applicable"]},
}


def use_value(prop, name):
    ISC, IPC, JT, DI, SCRIPT = 0x1017, 0x1016, 0x1007, 5, 0x100A
    def value(u):
        gc = ud.category(chr(u))
        if gc in ("Cn", "Cs", "Co"):
            return None
        if u == 0x25CC:  # Dotted Circle trägt eine Silbe wie eine Basis
            return USE_CATS.index("B")
        isc = name(ISC, prop(u, ISC), 1).decode()
        ipc = name(IPC, prop(u, IPC), 1).decode()
        di, jt = prop(u, DI) == 1, prop(u, JT)
        if 0x1CE2 <= u <= 0x1CE8:
            isc = "Cantillation_Mark"
        if 0x0F18 <= u <= 0x0F19 or 0x0F3E <= u <= 0x0F3F:
            isc = "Vowel_Dependent"
        if u == 0x1CED:
            isc = "Tone_Mark"
        base = (isc in ("Number", "Consonant", "Consonant_Head_Letter", "Tone_Letter", "Vowel_Independent")
                or (jt in (1, 2, 3, 4) and isc != "Joiner")
                or (gc == "Lo" and isc in ("Avagraha", "Bindu", "Consonant_Final", "Consonant_Medial",
                                           "Consonant_Subjoined", "Vowel", "Vowel_Dependent")))
        base_other = isc == "Consonant_Placeholder"
        cgj = isc == "Joiner" or (di and gc in ("Mc", "Me", "Mn"))
        sym_mod = 0x1B6B <= u <= 0x1B73
        wj = (di and u not in (0x115F, 0x1160, 0x3164, 0xFFA0, 0x1BCA0, 0x1BCA1, 0x1BCA2, 0x1BCA3)
              and isc == "Other" and not cgj)
        t = []
        if base: t.append("B")
        if isc == "Brahmi_Joining_Number": t.append("N")
        if base_other: t.append("GB")
        if cgj: t.append("CGJ")
        if (isc == "Consonant_Final" and gc != "Lo") or isc == "Consonant_Succeeding_Repha": t.append("F")
        if isc == "Syllable_Modifier": t.append("FM")
        if (isc == "Consonant_Medial" and gc != "Lo") or isc == "Consonant_Initial_Postfixed": t.append("M")
        if isc in ("Nukta", "Gemination_Mark", "Consonant_Killer"): t.append("CM")
        if isc == "Consonant_Subjoined" and gc != "Lo": t.append("SUB")
        if isc == "Consonant_With_Stacker": t.append("CS")
        if isc == "Virama": t.append("HVM" if u == 0x0DCA else "H")
        if isc == "Number_Joiner": t.append("HN")
        if isc == "Hieroglyph": t.append("G")
        if isc == "Hieroglyph_Joiner": t.append("J")
        if isc == "Hieroglyph_Mirror": t.append("HR")
        if isc == "Hieroglyph_Modifier": t.append("HM")
        if isc in ("Hieroglyph_Mark_Begin", "Hieroglyph_Segment_Begin"): t.append("SB")
        if isc in ("Hieroglyph_Mark_End", "Hieroglyph_Segment_End"): t.append("SE")
        if isc == "Invisible_Stacker": t.append("Sk" if u == 0x1A60 else "IS")
        if isc == "Non_Joiner": t.append("ZWNJ")
        if isc == "Reordering_Killer": t.append("RK")
        if isc in ("Consonant_Preceding_Repha", "Consonant_Prefixed"): t.append("R")
        if sym_mod: t.append("SM")
        if isc == "Pure_Killer" or (gc != "Lo" and isc in ("Vowel", "Vowel_Dependent")): t.append("V")
        if isc in ("Tone_Mark", "Cantillation_Mark", "Register_Shifter", "Visarga") or (gc != "Lo" and isc == "Bindu"):
            t.append("VM")
        if wj: t.append("WJ")
        if not t and gc in ("Mn", "Mc", "Me") and not di and prop(u, SCRIPT) > 1:  # nicht Common/Inherited
            # eigene Regel: Marks ohne syllabische Kategorie hängen wie
            # Konsonanten-Modifikatoren an der Basis (oben/unten nach ccc)
            t.append("CM")
            ipc = "Bottom" if ud.combining(chr(u)) in (202, 214, 218, 220, 222, 233) else "Top"
        if len(t) != 1:  # O (auch alles Übrige)
            assert not t, (hex(u), t)
            return None
        k = t[0]
        if u in (0x11302, 0x11303, 0x114C1):
            ipc = "Top"
        if k in USE_POS:
            v = [p for p, l in USE_POS[k].items() if ipc in l]
            if len(v) != 1:
                return None
            k += v[0]
        return USE_CATS.index(k)
    return value


def icu_joining():
    """Joining_Type je Zeichen: 0 U, 1 C, 2 D, 3 L, 4 R, 5 T, 6 R (Alaph), 7 R (Dalath/Rish)."""
    path = os.environ.get("ICU_LIB")
    if not path:
        sys.exit("ICU_LIB fehlt: Pfad zu libicuuc einer ICU mit Unicode %s" % ud.unidata_version)
    lib = ctypes.CDLL(path)
    for v in range(99, 49, -1):
        if hasattr(lib, "u_getIntPropertyValue_%d" % v):
            prop = getattr(lib, "u_getIntPropertyValue_%d" % v)
            version = getattr(lib, "u_getUnicodeVersion_%d" % v)
            break
    else:
        sys.exit("u_getIntPropertyValue nicht gefunden")
    buf = (ctypes.c_uint8 * 4)()
    version(buf)
    have = "%d.%d.%d" % (buf[0], buf[1], buf[2])
    if have != ud.unidata_version:
        sys.exit("ICU hat Unicode %s, Python %s – bitte passende ICU wählen" % (have, ud.unidata_version))
    prop.restype = ctypes.c_int32
    prop.argtypes = [ctypes.c_int32, ctypes.c_int]
    JOINING_GROUP, JOINING_TYPE, JG_ALAPH, JG_DALATH_RISH = 0x1006, 0x1007, 2, 7
    # ICU: 0 U, 1 C, 2 D, 3 L, 4 R, 5 T – dieselbe Nummerierung wie hier
    def value(cp):
        t = prop(cp, JOINING_TYPE)
        if t == 4:
            g = prop(cp, JOINING_GROUP)
            if g == JG_ALAPH:
                return 6
            if g == JG_DALATH_RISH:
                return 7
        return t
    return value


def icu_pictographic():
    """Extended_Pictographic aus ICU (UCHAR_EXTENDED_PICTOGRAPHIC = 64)."""
    lib = ctypes.CDLL(os.environ["ICU_LIB"])
    for v in range(99, 49, -1):
        if hasattr(lib, "u_hasBinaryProperty_%d" % v):
            f = getattr(lib, "u_hasBinaryProperty_%d" % v)
            f.restype = ctypes.c_int8
            f.argtypes = [ctypes.c_int32, ctypes.c_int]
            return lambda cp: bool(f(cp, 64))
    sys.exit("u_hasBinaryProperty nicht gefunden")


# Arabische Ersatzformen (Schriften ohne GSUB-Formen): Präsentationsformen aus
# den Zerlegungen <initial>/<medial>/<final>/<isolated>. Ligaturen: dieselbe
# Auswahl wie HarfBuzz (übliche Zwei-Buchstaben-Ligaturen und Lam-Alef); die
# Bestandteile ergeben sich aus der Form der Ligatur.
FORM_TAGS = ["<initial>", "<medial>", "<final>", "<isolated>"]
FALLBACK_LIG2 = [
    0xFC08, 0xFC0E, 0xFC12, 0xFC32, 0xFC3F, 0xFC40, 0xFC41, 0xFC42, 0xFC43, 0xFC44, 0xFC4E, 0xFC6A, 0xFC6D, 0xFC6F,
    0xFC70, 0xFC73, 0xFC75, 0xFC86, 0xFC8F, 0xFC91, 0xFC94, 0xFC9C, 0xFC9D, 0xFC9E, 0xFC9F, 0xFCA1, 0xFCA2, 0xFCA3,
    0xFCA4, 0xFCA8, 0xFCAA, 0xFCAC, 0xFCB0, 0xFCC9, 0xFCCA, 0xFCCB, 0xFCCC, 0xFCCD, 0xFCCE, 0xFCCF, 0xFCD0, 0xFCD1,
    0xFCD2, 0xFCD3, 0xFCD5, 0xFCDA, 0xFCDB, 0xFCDC, 0xFCDD, 0xFD30, 0xFEF5, 0xFEF6, 0xFEF7, 0xFEF8, 0xFEF9, 0xFEFA,
    0xFEFB, 0xFEFC,
]
FALLBACK_LIG3 = [0xFD88]
# Ligaturen ohne Zerlegung (Privatbereich älterer Schriften): Bestandteile, Ligatur
FALLBACK_LIG3_PUA = [((0x644, 0x644, 0x647), 0xF201), ((0x644, 0x645, 0x62C), 0xF211)]
# Shadda + Vokalzeichen (Marks, nicht in Formen): erstes, zweites, Ligatur
FALLBACK_MARK = [(0x651, 0x64C, 0xFC5E), (0x651, 0x64E, 0xFC60), (0x651, 0x64F, 0xFC61), (0x651, 0x650, 0xFC62),
                 (0x651, 0x64B, 0xF2EE)]


def arabic_fallback():
    forms = {}
    for cp in range(0xFB50, 0xFF00):
        d = ud.decomposition(chr(cp)).split()
        if len(d) == 2 and d[0] in FORM_TAGS:
            row = forms.setdefault(int(d[1], 16), [0, 0, 0, 0])
            k = FORM_TAGS.index(d[0])
            if not row[k]:
                row[k] = cp
    I, M, F = 0, 1, 2

    def components(seq, tag):
        n = len(seq)
        pattern = {"<isolated>": [I] + [M] * (n - 2) + [F], "<initial>": [I] + [M] * (n - 1),
                   "<final>": [M] * (n - 1) + [F], "<medial>": [M] * n}[tag]
        out = [forms[c][k] for c, k in zip(seq, pattern)]
        assert all(out), [hex(c) for c in seq]
        return out

    lig2, lig3 = [], []
    for lig in FALLBACK_LIG2 + FALLBACK_LIG3:
        d = ud.decomposition(chr(lig)).split()
        comps = components([int(x, 16) for x in d[1:]], d[0])
        (lig2 if len(comps) == 2 else lig3).append(tuple(comps) + (lig,))
    for seq, lig in FALLBACK_LIG3_PUA:
        lig3.append(tuple(components(list(seq), "<initial>" if seq[-1] != 0x647 else "<isolated>")) + (lig,))
    lig2.sort(key=lambda e: e[0])  # stabil: Reihenfolge je erster Glyphe bleibt
    lig3.sort(key=lambda e: e[0])
    rows = sorted((u, r) for u, r in forms.items() if 0x621 <= u <= 0x6D3)
    return rows, lig2, lig3


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "backends/common/text/unicode_data.h"
    joining = ranges(icu_joining())
    indic = indic_table(*icu_lib())
    use = ranges(use_value(*icu_lib()))
    picto = ranges(icu_pictographic())
    ccc = ranges(lambda cp: ud.combining(chr(cp)))
    marks = ranges(lambda cp: ud.category(chr(cp)) in ("Mn", "Mc", "Me"))
    nsm = ranges(lambda cp: ud.category(chr(cp)) == "Mn")
    fb_forms, fb_lig2, fb_lig3 = arabic_fallback()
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
        "/* Bereich lo..hi (Marks, Extended_Pictographic). */",
        "typedef struct ucd_range { uint32_t lo, hi; } ucd_range;",
        "/* Zerlegung: cp (Bit 31 = setzt sich wieder zusammen) → a (+ b, 0 = Einzelzeichen). */",
        "typedef struct ucd_decomp { uint32_t cp, a, b; } ucd_decomp;",
        "",
        "#define UCD_COMPOSES 0x80000000u",
        "",
        "/* Verbindungsart: 1 C, 2 D, 3 L, 4 R, 5 T, 6 R (Alaph), 7 R (Dalath/Rish); fehlt = U. */",
        "enum { UCD_JT_U, UCD_JT_C, UCD_JT_D, UCD_JT_L, UCD_JT_R, UCD_JT_T, UCD_JT_ALAPH, UCD_JT_DALATH_RISH };",
        "",
        "/* Indische Kategorien und Positionen (wie HarfBuzz). */",
        "enum { " + ", ".join("IC_" + c.upper() for c in INDIC_CATS) + " };",
        "enum { " + ", ".join("IP_" + p for p in INDIC_POS) + " };",
        "/* Bereich lo..hi: Kategorie (unteres Byte) und Position (oberes Byte); fehlt = X, END. */",
        "typedef struct ucd_indic { uint32_t lo, hi; uint16_t v; } ucd_indic;",
        "",
        "/* USE-Kategorien (wie HarfBuzz; Tabelle: Bereich, Kategorie oben; fehlt = O). */",
        "enum { " + ", ".join("UC_" + c.upper() for c in USE_CATS) + " };",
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
    lines += ["};", "", "/* Allgemeine Kategorie Mn (Marks ohne GDEF wie bei HarfBuzz). */",
              "static const ucd_range ucd_nsm_table[%d] = {" % len(nsm)]
    row = []
    for lo, hi, _ in nsm:
        row.append("{0x%X, 0x%X}," % (lo, hi))
        if len(row) == 6:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "", "/* Arabische Ersatzformen: Buchstabe → init, medi, fina, isol (0 = keine). */",
              "static const uint16_t ucd_arabic_forms[%d][5] = {" % len(fb_forms)]
    for u, r in fb_forms:
        lines.append("    {0x%04X, 0x%04X, 0x%04X, 0x%04X, 0x%04X}," % ((u,) + tuple(r)))
    lines += ["};", "", "/* Ligaturen aus Präsentationsformen: Bestandteile, Ligatur (nach erstem sortiert). */",
              "static const uint16_t ucd_arabic_lig2[%d][3] = {" % len(fb_lig2)]
    row = []
    for e in fb_lig2:
        row.append("{0x%04X, 0x%04X, 0x%04X}," % e)
        if len(row) == 4:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "static const uint16_t ucd_arabic_lig3[%d][4] = {" % len(fb_lig3)]
    for e in fb_lig3:
        lines.append("    {0x%04X, 0x%04X, 0x%04X, 0x%04X}," % e)
    lines += ["};", "/* Shadda + Vokalzeichen: erstes, zweites, Ligatur. */",
              "static const uint16_t ucd_arabic_ligmark[%d][3] = {" % len(FALLBACK_MARK)]
    lines.append("    " + " ".join("{0x%04X, 0x%04X, 0x%04X}," % e for e in FALLBACK_MARK))
    lines += ["};", "", "static const ucd_range ucd_picto_table[%d] = {" % len(picto)]
    row = []
    for lo, hi, _ in picto:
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
    lines += ["};", "", "static const ucd_ccc ucd_joining_table[%d] = {" % len(joining)]
    row = []
    for lo, hi, v in joining:
        row.append("{0x%X, 0x%X | %du << 24}," % (lo, hi, v))
        if len(row) == 4:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "", "static const ucd_indic ucd_indic_table[%d] = {" % len(indic)]
    row = []
    for lo, hi, v in indic:
        row.append("{0x%X, 0x%X, 0x%X}," % (lo, hi, v))
        if len(row) == 4:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "", "static const ucd_ccc ucd_use_table[%d] = {" % len(use)]
    row = []
    for lo, hi, v in use:
        row.append("{0x%X, 0x%X | %du << 24}," % (lo, hi, v))
        if len(row) == 4:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += ["};", "", "#endif", ""]
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print("%s: %d ccc-Bereiche, %d Mark-Bereiche, %d Piktogramm-Bereiche, %d Zerlegungen, %d Verbindungs-Bereiche, %d indische Bereiche, %d USE-Bereiche"
          % (path, len(ccc), len(marks), len(picto), len(decomp), len(joining), len(indic), len(use)))


if __name__ == "__main__":
    main()
