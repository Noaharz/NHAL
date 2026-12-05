#!/usr/bin/env python3
"""make_audio_fixtures – Testdateien für audio.decode erzeugen.

Das Signal entsteht nur aus Ganzzahlen (Dreiecke und ein linearer
Kongruenzgenerator), damit der Test es in C exakt nachbauen kann. Daraus
werden mit ffmpeg, lame und oggenc FLAC-, MP3- und Ogg-Vorbis-Dateien kodiert und als
C-Arrays nach tests/data/audio_fixtures.h geschrieben (läuft so auch im Web
und unter Xernel ohne Dateizugriff).

Aufruf: python3 tools/make_audio_fixtures.py   (braucht ffmpeg, lame und oggenc)

Vorbis kommt bewusst aus oggenc (libvorbis): Der eingebaute experimentelle
Vorbis-Encoder von ffmpeg schreibt bei Stereo einen unbrauchbaren zweiten Kanal.
"""
import os
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "tests" / "data" / "audio_fixtures.h"
RATE = 22050
FRAMES = 6000


def tri(i, period, amp):
    t = i % period
    half = period // 2
    v = t if t < half else period - t  # 0..half
    return (2 * v - half) * amp // half


def noise():
    x = 12345
    while True:
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        yield ((x >> 16) & 0x7FFF) - 16384


def write_wav(path, channels, width, frames):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(width)
        w.setframerate(RATE)
        data = bytearray()
        for f in frames:
            for v in f:
                data += struct.pack("<i", v)[:width]
        w.writeframes(bytes(data))


def run(*cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        n = noise()
        lossless = [(tri(i, 100, 20000), next(n) // 4 + tri(i, 50, 6000)) for i in range(FRAMES)]
        lossy = [(tri(i, 100, 20000), tri(i, 50, 8000)) for i in range(FRAMES)]
        mono24 = [(tri(i, 100, 20000) * 256 + (i % 7),) for i in range(FRAMES)]
        write_wav(t / "ll.wav", 2, 2, lossless)
        write_wav(t / "ly.wav", 2, 2, lossy)
        write_wav(t / "m24.wav", 1, 3, mono24)
        ff = ["ffmpeg", "-hide_banner", "-y"]
        run(*ff, "-i", t / "ll.wav", "-c:a", "flac", "-compression_level", "8", t / "flac16.flac")
        run(*ff, "-i", t / "m24.wav", "-c:a", "flac", "-compression_level", "5", "-frame_size", "1000", t / "flac24.flac")
        run("lame", "--quiet", "-b", "128", t / "ly.wav", t / "stereo.mp3")
        run(*ff, "-i", t / "ly.wav", "-ac", "1", t / "mono.wav")
        run("lame", "--quiet", "-V", "4", t / "mono.wav", t / "mono_vbr.mp3")
        run("oggenc", "-Q", "-q", "4", "-o", t / "stereo.ogg", t / "ly.wav")
        files = [("flac16", "flac16.flac"), ("flac24", "flac24.flac"), ("mp3_stereo", "stereo.mp3"),
                 ("mp3_mono_vbr", "mono_vbr.mp3"), ("ogg_stereo", "stereo.ogg")]
        lines = ["/* Erzeugt von tools/make_audio_fixtures.py – nicht von Hand ändern. */",
                 "#ifndef NHAL_TEST_AUDIO_FIXTURES_H", "#define NHAL_TEST_AUDIO_FIXTURES_H", "",
                 "#include <stdint.h>", "", f"#define FIXTURE_RATE {RATE}", f"#define FIXTURE_FRAMES {FRAMES}", ""]
        for name, fn in files:
            data = (t / fn).read_bytes()
            lines.append(f"static const uint8_t fixture_{name}[{len(data)}] = {{")
            for k in range(0, len(data), 20):
                lines.append("    " + ", ".join(str(b) for b in data[k:k + 20]) + ",")
            lines.append("};")
            lines.append("")
            print(f"{fn}: {len(data)} Bytes")
        lines.append("#endif")
        OUT.parent.mkdir(parents=True, exist_ok=True)
        OUT.write_text("\n".join(lines) + "\n")
        print(f"geschrieben: {OUT.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
