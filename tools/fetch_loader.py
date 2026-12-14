#!/usr/bin/env python3
"""Put JieLi's wl82 USB loader (wl82loader.bin) into loader/ for the build.

The loader is JieLi's code, so this repository does not ship it. This script
downloads it from kagaimiq/jl-uboot-tool at a pinned commit (the same one
MvaveFM1Unbricker pins), or copies it from a local jl-uboot-tool checkout, and
refuses anything whose size or sha256 differs.

    python3 tools/fetch_loader.py                      # download
    python3 tools/fetch_loader.py --from ~/src/jl-uboot-tool
"""

import argparse
import hashlib
import sys
import urllib.request
from pathlib import Path

COMMIT = "adb3f18889e88ac512ce0a3c4d8cc3d3cb30696a"
REL = "data/loaderblobs/usb/wl82loader.bin"
URL = "https://raw.githubusercontent.com/kagaimiq/jl-uboot-tool/%s/%s" % (COMMIT, REL)
SIZE = 24064
SHA256 = "d41da6126760c9d66660bcc0cac8d27d221806c5e369a8036921efe68dca5376"
DEST = Path(__file__).resolve().parent.parent / "loader" / "wl82loader.bin"


def check(data: bytes, what: str) -> bytes:
    got = hashlib.sha256(data).hexdigest()
    if len(data) != SIZE or got != SHA256:
        sys.exit("%s is not the expected wl82loader.bin (%d bytes, sha256 %s; want %d bytes, %s)"
                 % (what, len(data), got, SIZE, SHA256))
    return data


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--from", dest="src", help="a local jl-uboot-tool checkout (or the .bin)")
    a = ap.parse_args()

    if DEST.exists():
        check(DEST.read_bytes(), str(DEST))
        print("%s already present, sha256 OK" % DEST)
        return
    if a.src:
        p = Path(a.src).expanduser()
        if p.is_dir():
            p = p / REL
        data = check(p.read_bytes(), str(p))
    else:
        print("Downloading %s" % URL)
        req = urllib.request.Request(URL, headers={"User-Agent": "fetch-loader"})
        with urllib.request.urlopen(req, timeout=30) as r:
            data = check(r.read(), URL)
    DEST.parent.mkdir(parents=True, exist_ok=True)
    DEST.write_bytes(data)
    print("Wrote %s (%d bytes, sha256 OK)" % (DEST, len(data)))


if __name__ == "__main__":
    main()
