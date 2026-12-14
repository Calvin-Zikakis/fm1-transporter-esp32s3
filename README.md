# FM-1 Transporter for ESP32-S3

A port of the [FM-1 Transporter](https://github.com/kurogedelic/FM-1-transporter) to an ESP32-S3
dev board. It brings back an M-VAVE FM-1 that is completely dark and shows **no USB device in any
mode**, using only three wires to the FM-1's USB data lines.

It does what the RP2040 Transporter does:

1. Sends JieLi's USB_KEY at power-on to force the FM-1's mask-ROM bootloader.
2. Feeds the ROM's calibration pulses.
3. Takes over as USB host for the `WL82 UBOOT1.00` device and serves the Transporter's line
   protocol to your computer.

The restore itself is done by
[MvaveFM1Unbricker](https://github.com/Quixotic7/MvaveFM1Unbricker)'s
`fm1_transporter_recover.py`, through a small wrapper in this repository.

> Unofficial. Not affiliated with or endorsed by M-VAVE or JieLi. At your own risk.

## Status

Tested on one unit on 2026-12-14. The unit was dark, with no USB device in any mode, after a
third-party firmware install. It had the newer B36014 flash and the stock V16 boot head. It was
restored to stock V15 and booted. Full logs are in [docs/logs/](docs/logs/).

| Step | Result |
|---|---|
| USB_KEY ACK | within seconds of switching the FM-1 on; D+ pulled up 1.99 ms after the ACK |
| Handoff to the USB host | 85 us after the last pulse; `4C4A:8057` enumerated 91 ms later |
| INQUIRY, loader upload | first attempt; loader up 86 ms after INQUIRY |
| Chip info | key `980F`, type 3, flash `B36014` |
| 1 MiB dump | two reads identical, ~90 s each at 115200 baud |
| Restore (V15, 143 sectors) | 59 s, final full read equal to the expected image |

One unit is not a lot. If you use this, an issue with your logs (good or bad) helps.

## When you need it

Only when the FM-1 shows no USB device at all: no `WL82 UBOOT1.00` disk, no MIDI device, and
holding OCT- at power-on does nothing. If the FM-1 still shows up over USB in any way, the
plain-cable routes in MvaveFM1Unbricker are simpler.

## What you need

- **An ESP32-S3 dev board with two USB ports**: the S3's native USB, and a USB-to-UART bridge
  port. This is the ESP32-S3-DevKitC-1 layout and most of its clones. The native USB pins (GPIO19,
  GPIO20) become the FM-1's bus, so your computer has to talk to the board through the UART
  bridge. **Boards with only the native USB port will not work** (LOLIN S2/S3 mini, most "super
  mini" boards).
- A USB-C cable you can cut, or a male USB-C breakout that really breaks out D+ and D-. Many
  breakouts are power-only.
- [PlatformIO](https://platformio.org/) (CLI or VS Code), Python 3 with `pyserial`.
- A checkout of [MvaveFM1Unbricker](https://github.com/Quixotic7/MvaveFM1Unbricker), tested at
  `331f848`, next to this repository.
- The official M-VAVE **V15** package (identity `FM-1_015`, file sha256 `db1642b2...`).
  M-VAVE only offers V16 now. `python3 tools/fetch_v15.py` downloads V15 from the community
  archive [Quixotic7/FM1Backups](https://github.com/Quixotic7/FM1Backups) and refuses it unless
  the sha256 matches. See "V15, not V16" below.
- A multimeter helps.

## Wiring

With the FM-1 **switched off**:

| FM-1 USB-C plug | ESP32-S3 |
|---|---|
| D+ (green, usually) | **GPIO20** |
| D- (white, usually) | **GPIO19** |
| GND (black, plus the shield/drain wire) | **GND** |
| VBUS (red) | **not connected**: tape it off |

- **Never connect VBUS.** The FM-1 runs from its battery, and VBUS changes how it boots.
- **Check the wires.** USB-C cable colours are not reliable, so check with a multimeter: black to
  the plug's metal shell should beep, and D+ and D- must not beep to GND or to each other. D+ and
  D- swapped damages nothing; the firmware logs `D- pulled up instead of D+` if it sees it.
- **Nothing goes into the S3's native USB connector.** The computer connects to the UART port only.
- **Breadboards:** the board must straddle the centre channel. Every boot runs a pin check that
  reports bridged D+/D-.

## Build and flash

```sh
python3 tools/fetch_loader.py        # JieLi's wl82loader.bin, pinned and sha256-checked
pio run -e full -t upload --upload-port /dev/cu.wchusbserial110
```

- **The loader blob** is JieLi's code and is not part of this repository. `fetch_loader.py`
  downloads it from [jl-uboot-tool](https://github.com/kagaimiq/jl-uboot-tool) at the commit
  MvaveFM1Unbricker pins, or copies it from a local checkout (`--from DIR`). The firmware embeds
  it, so the FM-1 can be held in UBOOT without the computer's help (see "Differences" below).
- **Your port name** depends on the board's bridge chip: `cu.wchusbserial*` (CH340/CH343),
  `cu.usbserial-*`, `cu.SLAB_USBtoUART` (CP210x), `/dev/ttyUSB0` on Linux.
- **macOS and CH340K boards** (USB ID `1a86:7522`): Apple's built-in driver does not cover this
  chip. Install WCH's CH34xVCPDriver and approve it under System Settings, General, Login Items
  & Extensions, Driver Extensions. Then unplug the board and plug it in again.

## Bench check (no FM-1 attached)

```sh
python3 tools/fm1_s3_monitor.py /dev/cu.wchusbserial110 --reset --timeout 5
```

`--reset` reboots the S3 through RTS. Expect:

```
# [    232994 us] PINCHECK: D+ drive->read 1 (D- saw 0), D- drive->read 1 (D+ saw 0): OK
# [    233081 us] KEY: sending 0x16EF, D+ clock / D- data. Switch the FM-1 ON now.
# [   2233019 us] KEY: 4052 packets
```

About 4050 packets every 2 s matches the RP2040 Transporter. "data line probe responds" is
printed even with nothing attached and means nothing on its own.

## Recovery

1. Wire the FM-1 while it is **off**, and plug the board's UART port into the computer.
2. Start the live log. The S3 reboots and starts keying:

   ```sh
   python3 tools/fm1_s3_monitor.py /dev/cu.wchusbserial110 --reset --log logs/run.log
   ```

   With an FM-1 attached and switched off, the pin check reports that a line stays low. That is
   the FM-1's protection diodes clamping the lines and is normal.

3. **Switch the FM-1 on.** Its screen stays dark. Expect, within seconds:

   ```
   ACK (data line held low) after N packets
   PULSE: D+ high 1.99 ms after the ACK, sending 4 us pulses every 1 ms
   PULSE: 10000 ms of pulses (10001), D+=1 - handing off
   HANDOFF: pulses stopped, USB pad + root port on in 85 us
   DEVICE DESCRIPTOR: VID=4C4A PID=8057 ...
   INQUIRY OK: vendor="WL82    " product="UBOOT1.00       " rev="1.00"
   JL: loader up, keepalive running
   ```

   The monitor exits a few seconds after `JL: loader up`. The FM-1 now stays in UBOOT for as long
   as it is powered.

   If nothing happens within about 10 s of switching on, switch the FM-1 off, wait 5 s, and
   switch it on again. The ROM only takes the key at power-on.

4. Get V15 if you don't have it (`python3 tools/fetch_v15.py`, writes `FM-1-V15.fwsc`). Then
   check the identity and take the backup. Both are read-only:

   ```sh
   python3 tools/fm1_s3_recover.py --port /dev/cu.wchusbserial110 info
   python3 tools/fm1_s3_recover.py --port /dev/cu.wchusbserial110 dump backups --v15 FM-1-V15.fwsc
   ```

   `info` must say `key=980F type=3 id=856014` or `id=B36014`. `dump` reads the whole flash twice,
   refuses if the two reads differ, saves the dump and analyses it. **Keep that file.**

5. Restore. Run the dry run first, then the write (it asks you to type `WRITE`):

   ```sh
   python3 tools/fm1_s3_recover.py --port /dev/cu.wchusbserial110 restore FM-1-V15.fwsc --ref backups/<dump>.bin --verify-v15
   python3 tools/fm1_s3_recover.py --port /dev/cu.wchusbserial110 restore FM-1-V15.fwsc --ref backups/<dump>.bin --verify-v15 --write
   ```

   It writes only the application sectors in `0x4000..0x92FFF`. Each sector is erased, written
   and read back, and the run ends with a full read compared with the expected image.

6. Switch the FM-1 off, remove the wires, and switch it on. It should boot stock V15. Charge it,
   then install the firmware you want the normal way.

If anything reports an error during a write, **leave the FM-1 switched on** (it stays in UBOOT)
and retry. Do not power-cycle it.

## V15, not V16

The Transporter route writes only `0x4000..0x92FFF`: never the boot head below `0x4000`, and never
the device data above. M-VAVE now distributes V16, whose firmware runs to `0xA8FFF`, so the
Unbricker refuses V16 for this route rather than write half of it. Restore V15, then update to
V16 with M-UPGRADE once the FM-1 runs. A unit that already carries the V16 boot head (like the
tested one) boots V15 this way.

## Differences from the RP2040 Transporter

| | RP2040 (XIAO) | This port |
|---|---|---|
| Link to the computer | native USB, two CDC ports (log, data) | one UART, 115200 8N1 |
| Key and pulses | PIO state machines | bit-banged on core 1, cycle-counter timing |
| USB host | Pico-PIO-USB on the same pins | the S3's DWC2 OTG controller and internal PHY on GPIO19/20, handed over from GPIO by switching the USB pad on |
| Loader | uploaded by the client (`ldr`) or spliced into the UF2 | built in; uploaded to the FM-1 as soon as INQUIRY answers, then kept alive every 1 s |
| Logs | separate console port | RAM ring; printed live as `# ...` lines until the first `ping`, then on request (`log`) |
| Stock V15 soft key | yes | not implemented (use `rekey` and a power cycle) |

Port-specific commands on the data channel:

| Command | Effect |
|---|---|
| `log` | dump the RAM log |
| `logon`, `logoff` | live log lines on or off |
| `get` | show the tunables |
| `set NAME VALUE` | change a tunable: `pulsemax` (ms of pulses before the handoff if D+ never drops, default 10000), `calmin`, `pulselow`, `probe`, `hold` |

Requests other than these and `ldr` are held until the FM-1 answers INQUIRY, or until 20 s after
the handoff. A client can therefore send `status` before the FM-1 is switched on and get its
answer when the unit is ready.

Design notes and timing: [docs/PORTING.md](docs/PORTING.md).

## Rules this firmware keeps

- Writes only whole 4 KiB sectors in `0x4000..0x93000`. Everything else is refused in the
  firmware, whatever the client sends.
- No block erase, no chip erase. Each sector write is erase, write, read-back verify.
- The client tools refuse to write without a double-read, compared, saved dump.

## Credits

- **Leo Kuroshita (kurogedelic)** for the
  [FM-1 Transporter](https://github.com/kurogedelic/FM-1-transporter). The USB_KEY timing, the
  calibration-pulse handoff, the UBOOT/loader protocol code (`jieli_uboot.c`, ported almost
  unchanged) and the line protocol are theirs.
- **Michael P Jones (Quixotic7)** for
  [MvaveFM1Unbricker](https://github.com/Quixotic7/MvaveFM1Unbricker), which does the backup,
  analysis and restore.
- **kagaimiq** for [jl-uboot-tool](https://github.com/kagaimiq/jl-uboot-tool) and the JieLi
  documentation the whole approach rests on.

## License

MIT, see [LICENSE](LICENSE). `wl82loader.bin` is JieLi's code, and the `.fwsc` packages are
M-VAVE's firmware. Neither is included in this repository or covered by this license; the
fetch scripts download them from the projects that host them and check their hashes.
