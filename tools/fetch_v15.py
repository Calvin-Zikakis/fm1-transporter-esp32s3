#!/usr/bin/env python3
"""Download the official M-VAVE V15 package (FM-1.fwsc, identity FM-1_015).

M-VAVE now only distributes V16, which the Transporter route cannot write (its
firmware runs past 0x92FFF). This repository does not redistribute M-VAVE's
firmware. This script fetches V15 from the community archive the
MvaveFM1Unbricker README points to, at a pinned commit, and refuses anything
whose sha256 is not the genuine V15 file's (the Unbricker's V15_FILE_SHA256).
The restore then checks it again with --verify-v15.

    python3 tools/fetch_v15.py                 # writes ./FM-1-V15.fwsc
    python3 tools/fetch_v15.py --out ~/Downloads/FM-1-V15.fwsc
"""

import argparse
import hashlib
import sys
import urllib.request
from pathlib import Path

COMMIT = "8cbc3b066ed15ec6a0d5a990efb78b56f6c17183"
URL = "https://raw.githubusercontent.com/Quixotic7/FM1Backups/%s/V15-FM-1.fwsc" % COMMIT
SIZE = 699956
SHA256 = "db1642b2b6fa5c2cccb11ffd13878068bb28601678d3644049f99dc40e7edb8a"


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", default="FM-1-V15.fwsc", help="where to write it (default: %(default)s)")
    a = ap.parse_args()
    out = Path(a.out).expanduser()

    if out.exists():
        data = out.read_bytes()
        if hashlib.sha256(data).hexdigest() == SHA256:
            print("%s already present, sha256 OK (official V15)" % out)
            return
        sys.exit("%s exists but is not the official V15; move it away first" % out)

    print("Downloading %s" % URL)
    req = urllib.request.Request(URL, headers={"User-Agent": "fetch-v15"})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read()
    got = hashlib.sha256(data).hexdigest()
    if len(data) != SIZE or got != SHA256:
        sys.exit("downloaded file is not the official V15 (%d bytes, sha256 %s; want %d bytes, %s). "
                 "Nothing written." % (len(data), got, SIZE, SHA256))
    out.write_bytes(data)
    print("Wrote %s (%d bytes, sha256 OK: official M-VAVE V15)" % (out, len(data)))


if __name__ == "__main__":
    main()
