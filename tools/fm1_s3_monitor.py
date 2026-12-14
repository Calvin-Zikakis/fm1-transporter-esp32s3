#!/usr/bin/env python3
"""Live log monitor for the ESP32-S3 FM-1 Transporter.

Opens the UART without toggling DTR/RTS (no reset), turns live logs on, and
prints/saves every line until a stop pattern appears or the timeout passes.
Optional --reset reboots the S3 first via RTS (EN), starting a fresh key run.

    python3 tools/fm1_s3_monitor.py /dev/cu.wchusbserial110 --reset --log logs/run1.log
"""

import argparse
import sys
import time

import serial

STOP_DEFAULT = ["JL: loader up", "JL: loader upload FAILED", "UBOOT: INQUIRY never accepted",
                "ACK-ONLY build: pulses stopped"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--log", default=None)
    ap.add_argument("--timeout", type=float, default=300)
    ap.add_argument("--after", type=float, default=3.0,
                    help="keep reading this long after a stop pattern")
    ap.add_argument("--reset", action="store_true", help="pulse EN via RTS first")
    ap.add_argument("--stop", action="append", default=None)
    a = ap.parse_args()
    stops = a.stop or STOP_DEFAULT

    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, 115200, 0.1
    s.dtr = False
    s.rts = False
    s.open()
    if a.reset:
        s.rts = True        # EN low
        time.sleep(0.1)
        s.rts = False       # EN high -> boot (DTR low keeps GPIO0 high: normal boot)
    else:
        s.write(b"logon\n")

    f = open(a.log, "a", buffering=1) if a.log else None
    t0 = time.time()
    stop_at = None
    buf = b""
    try:
        while True:
            now = time.time()
            if stop_at and now >= stop_at:
                break
            if now - t0 > a.timeout:
                print("[monitor] timeout", flush=True)
                break
            buf += s.read(4096)
            *lines, buf = buf.split(b"\n")
            for raw in lines:
                line = raw.decode("utf-8", "replace").rstrip()
                if not line:
                    continue
                stamp = "%8.3f " % (time.time() - t0)
                print(stamp + line, flush=True)
                if f:
                    f.write(stamp + line + "\n")
                if not stop_at and any(p in line for p in stops):
                    stop_at = time.time() + a.after
    except KeyboardInterrupt:
        pass
    finally:
        s.close()
        if f:
            f.close()


if __name__ == "__main__":
    sys.exit(main())
