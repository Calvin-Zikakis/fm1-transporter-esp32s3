#!/usr/bin/env python3
"""Run MvaveFM1Unbricker's fm1_transporter_recover.py against the ESP32-S3
Transporter, without modifying the upstream script.

What differs from the XIAO RP2040 Transporter, and what this wrapper does:
  - one USB-to-UART port (e.g. /dev/cu.wchusbserial*, /dev/ttyUSB0), not two
    CDC ports: it probes those names and runs without a console reader (the
    firmware stops its live "# ..." logs at the first `ping`);
  - DTR and RTS are deasserted before the port opens, so the dev board's
    auto-reset circuit does not reboot the S3 in the middle of a session;
  - stray "# ..." log lines are skipped wherever a reply line is expected.

Use the upstream subcommands: status, info, dump, analyse, restore, recover,
rekey. `setup`, `flash-xiao` and `wizard` build and flash XIAO firmware and
are refused here.

The Unbricker checkout is found with --unbricker DIR, the FM1_UNBRICKER
environment variable, or a MvaveFM1Unbricker folder next to this repository.

    python3 tools/fm1_s3_recover.py --port /dev/cu.wchusbserial110 info
"""

import glob
import os
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BLOCKED = {"setup", "flash-xiao", "wizard"}


def find_unbricker(argv):
    if "--unbricker" in argv:
        i = argv.index("--unbricker")
        path = argv[i + 1]
        del argv[i:i + 2]
        return Path(path).expanduser()
    if os.environ.get("FM1_UNBRICKER"):
        return Path(os.environ["FM1_UNBRICKER"]).expanduser()
    for cand in (REPO.parent / "MvaveFM1Unbricker", REPO / "MvaveFM1Unbricker"):
        if cand.is_dir():
            return cand
    sys.exit("fm1_s3_recover: MvaveFM1Unbricker not found. Clone "
             "https://github.com/Quixotic7/MvaveFM1Unbricker next to this repository, or pass "
             "--unbricker DIR / set FM1_UNBRICKER.")


def install(ftr):
    def open_port(path):
        serial = ftr._serial()
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = path, 115200, 0.3
        s.dtr = False
        s.rts = False
        try:
            s.open()
        except (serial.SerialException, OSError) as e:
            ftr.log.debug("cannot open %s: %s", path, e)
            return None
        return ftr.Transporter(s, path)

    def candidate_ports():
        if sys.platform == "darwin":
            pats = ["/dev/cu.wchusbserial*", "/dev/cu.usbserial*", "/dev/cu.SLAB_USBtoUART*"]
        elif sys.platform.startswith("linux"):
            pats = ["/dev/ttyUSB*", "/dev/ttyACM*"]
        else:
            return [p.device for p in ftr._serial().tools.list_ports.comports()]
        return [p for pat in pats for p in sorted(glob.glob(pat))]

    orig_readline = ftr.Transporter._readline

    def readline(self, timeout):
        while True:
            line = orig_readline(self, timeout)
            if not line.startswith("#"):
                return line
            ftr.log.debug("transporter log: %s", line)

    ftr.open_port = open_port
    ftr.candidate_ports = candidate_ports
    ftr.start_console_drain = lambda data_port: None
    ftr.Transporter._readline = readline


def main():
    argv = sys.argv[1:]
    if any(a in BLOCKED for a in argv):
        sys.exit("fm1_s3_recover: setup/flash-xiao/wizard are for the XIAO RP2040 Transporter. "
                 "Use status, info, dump, restore or recover (with --port).")
    unbricker = find_unbricker(argv)
    sys.path.insert(0, str(unbricker))
    try:
        import fm1_transporter_recover as ftr
    except ImportError as e:
        sys.exit("fm1_s3_recover: cannot import fm1_transporter_recover from %s: %s"
                 % (unbricker, e))
    install(ftr)
    return ftr.main(argv)


if __name__ == "__main__":
    sys.exit(main())
