#!/usr/bin/env python3
"""Bildschirmfoto vom CYD-Überschlagmelder als PNG.

Schickt `M SHOT` (optional vorher `M PAGE n`), liest die Zeilen `P,y,<base64>` mit den
rohen RAMRD-Bytes des Displays und schreibt ein PNG. Dauer bei 115200 Bd: ≈ 30 s.

    python tools/cyd_screenshot.py COM4 melder.png
    python tools/cyd_screenshot.py COM4 spektrum.png --page 1 --scale 2

Der Controller schickt vor den Pixeln ein Dummy-Byte (am CYD2USB/ST7789 geprüft: 8 Bit),
danach 3 Byte je Pixel (RGB666, die unteren 2 Bit jedes Bytes sind 0). Mit --shift auto
wird die Bitverschiebung an den unteren Bits gesucht; das bestimmt sie aber nur bis auf
ganze Bytes, die Farbreihenfolge muss man dann am Bild prüfen. Braucht pyserial.
"""
import argparse
import base64
import struct
import sys
import time
import zlib

import serial


def open_port(port):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.2
    s.dtr = False  # kein Reset beim Öffnen
    s.rts = False
    s.open()
    return s


def capture(s, page, settle):
    s.reset_input_buffer()
    if page is not None:
        s.write(f"M PAGE {page}\n".encode())
        time.sleep(settle)
    s.reset_input_buffer()
    s.write(b"M SHOT\n")
    rows, size, t0, buf = {}, None, time.time(), b""
    while time.time() - t0 < 90:
        buf += s.read(8192)
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            line = line.strip()
            if line.startswith(b"# SHOT fertig"):
                return size, rows
            if line.startswith(b"# SHOT "):
                w, h, nb = map(int, line.split()[2:5])
                size = (w, h, nb)
            elif line.startswith(b"P,") and size:
                _, y, data = line.split(b",", 2)
                rows[int(y)] = base64.b64decode(data)
    raise SystemExit(f"Zeitüberschreitung, {len(rows)} Zeilen empfangen")


def shifted_bytes(raw, shift, count):
    v = int.from_bytes(raw, "big")
    total = len(raw) * 8
    v >>= total - shift - count * 8
    return (v & ((1 << (count * 8)) - 1)).to_bytes(count, "big")


def find_shift(rows, w):
    need = w * 3
    sample = [rows[y] for y in sorted(rows)[::8]]
    scores = []
    for shift in range(0, 24):
        good = bad = 0
        for raw in sample:
            if len(raw) * 8 < shift + need * 8:
                continue
            b = shifted_bytes(raw, shift, need)
            # nur Bytes mit Inhalt zählen, sonst gewinnt jedes schwarze Bild
            nz = [x for x in b if x]
            good += sum(1 for x in nz if x & 3 == 0)
            bad += sum(1 for x in nz if x & 3)
        scores.append((shift, good / max(1, good + bad), good + bad))
    return scores


def write_png(path, w, h, pixels, scale):
    rows = []
    for y in range(h):
        line = bytearray()
        for x in range(w):
            line += bytes(pixels[y * w + x]) * scale
        rows += [b"\x00" + bytes(line)] * scale

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w * scale, h * scale, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("port")
    ap.add_argument("out")
    ap.add_argument("--page", type=int, help="vorher auf Seite n blättern (0 Melder, 1 Spektrum, 2 Protokoll)")
    ap.add_argument("--settle", type=float, default=2.5, help="Wartezeit nach dem Blättern in s")
    ap.add_argument("--scale", type=int, default=1, help="Vergrößerung (ganzzahlig)")
    ap.add_argument("--shift", default="8", help="Dummy-Bits vor dem ersten Pixel oder 'auto' (Standard 8)")
    a = ap.parse_args()

    s = open_port(a.port)
    t0 = time.time()
    size, rows = capture(s, a.page, a.settle)
    s.close()
    w, h, _ = size
    print(f"{len(rows)}/{h} Zeilen in {time.time() - t0:.0f} s", file=sys.stderr)
    if len(rows) < h:
        raise SystemExit("unvollständig")

    scores = find_shift(rows, w)
    if a.shift == "auto":
        best = [sc for sc in scores if sc[1] > 0.97 and sc[2] > 0]
        for sh, q, n in scores:
            if q > 0.9:
                print(f"  Verschiebung {sh:2d}: {q:.3f} ({n} Bytes)", file=sys.stderr)
        if not best:
            raise SystemExit("keine passende Bitverschiebung gefunden, --shift angeben")
        shift = best[0][0]  # nur bis auf ganze Bytes bestimmt
    else:
        shift = int(a.shift)
        if scores[shift][2] and scores[shift][1] < 0.97:
            print(f"Warnung: Verschiebung {shift} passt schlecht ({scores[shift][1]:.2f}), "
                  "--shift auto probieren", file=sys.stderr)
    print(f"Verschiebung {shift} Bit", file=sys.stderr)

    pixels = []
    for y in range(h):
        b = shifted_bytes(rows[y], shift, w * 3)
        for x in range(w):
            r, g, bl = b[3 * x], b[3 * x + 1], b[3 * x + 2]
            pixels.append((r | r >> 6, g | g >> 6, bl | bl >> 6))
    write_png(a.out, w, h, pixels, a.scale)
    print(f"geschrieben: {a.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
