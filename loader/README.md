`wl82loader.bin` goes here. It is JieLi's code and is not part of this repository.

    python3 tools/fetch_loader.py

downloads it from kagaimiq/jl-uboot-tool at a pinned commit and checks its size
(24064 bytes) and sha256 (`d41da612...`). The build fails with a hint if it is missing.
