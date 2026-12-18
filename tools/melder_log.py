#!/usr/bin/env python3
"""Schreibt die serielle Ausgabe des Überschlagmelders mit Rechner-Zeitstempel mit.

Jede Zeile wird mit der Uhrzeit des Rechners versehen (Unix-Zeit und ISO), damit
sie sich mit Zeitstempeln anderer Messsysteme auf demselben Rechner vergleichen lässt.

    python melder_log.py /dev/tty.usbserial-XXXX            # macOS
    python melder_log.py COM14 --out ueberschlag.csv         # Windows
    python melder_log.py COM14 --cmd "M STATUS"              # Befehl senden

Ausgabedatei: host_unix,host_iso,<Zeile vom Gerät>
Zeilenarten vom Gerät: Ereignis (beginnt mit Ziffer), Status "S,...", Kommentar "#...".
Benötigt pyserial (pip install pyserial).
"""
import argparse
import datetime as dt
import sys
import time

import serial


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--out", default=None, help="CSV-Datei (Vorgabe: melder_JJJJMMTT_hhmmss.csv)")
    ap.add_argument("--cmd", action="append", default=[], help="Befehl nach dem Öffnen senden")
    ap.add_argument("--quiet", action="store_true", help="Statuszeilen nicht auf der Konsole zeigen")
    ap.add_argument("--reset", action="store_true", help="Gerät beim Öffnen neu starten (DTR/RTS)")
    a = ap.parse_args()

    out = a.out or dt.datetime.now().strftime("melder_%Y%m%d_%H%M%S.csv")
    ser = serial.Serial()
    ser.port = a.port
    ser.baudrate = a.baud
    ser.timeout = 0.2
    if not a.reset:
        # CH340: DTR/RTS nicht anfassen, sonst startet das CYD neu.
        ser.dtr = False
        ser.rts = False
    ser.open()
    if a.reset:
        ser.dtr = False
        ser.rts = True
        time.sleep(0.1)
        ser.rts = False
    for c in a.cmd:
        ser.write((c.strip() + "\n").encode())
    buf = b""
    with open(out, "a", encoding="utf-8", newline="") as f:
        print(f"# schreibe nach {out}", file=sys.stderr)
        while True:
            try:
                chunk = ser.read(4096)
            except KeyboardInterrupt:
                break
            if not chunk:
                continue
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").rstrip("\r")
                if not line:
                    continue
                now = time.time()
                iso = dt.datetime.fromtimestamp(now).isoformat(timespec="milliseconds")
                f.write(f"{now:.3f},{iso},{line}\n")
                f.flush()
                if not (a.quiet and line.startswith("S,")):
                    print(f"{iso} {line}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
