# Porting notes

How the RP2040 Transporter maps onto the ESP32-S3, and what was verified on hardware. Written
for reviewers and for anyone porting to another chip.

## Pin ownership

GPIO19 (D-) and GPIO20 (D+) are the S3's internal USB PHY pads. They have exactly one owner at a
time:

1. **Boot.** The USB Host Library is installed with `root_port_unpowered = true`. Installing it
   routes the internal PHY to the OTG controller and enables the pad
   (`USB_WRAP.otg_conf.pad_enable`). The firmware then clears `pad_enable`, and `gpio_config()`
   puts both pins on the GPIO matrix as inputs with pull-downs. On the S3, selecting the GPIO
   function for 19/20 also clears USB-Serial-JTAG's pad enable (`gpio_ll_func_sel`). The console
   is UART0 only (`CONFIG_ESP_CONSOLE_SECONDARY_NONE`), so nothing re-enables USB-Serial-JTAG.
2. **Key and pulses.** Bit-banged by a task pinned to core 1, using direct register writes
   (`GPIO_OUT_W1TS/W1TC`, `GPIO_ENABLE_W1TS/W1TC`, `GPIO_IN`).
3. **Handoff.** Pins back to inputs with no pulls, drive strength back to `CAP_3` (what
   `usb_new_phy()` sets), `usb_wrap_ll_phy_enable_pad(&USB_WRAP, true)`, then
   `usb_host_lib_set_root_port_power(true)`. Measured: 85 us from the last pulse.

## USB_KEY

Same timing as `pio/usb_key.pio` at 1 MHz. Each packet is one critical section timed with the
240 MHz cycle counter:

| Phase | Time |
|---|---|
| both lines driven low | 4 us |
| bits 15..1 | D- = data, D+ low 8 us, D+ high 12 us |
| bit 0 | D+ low 8 us, high 10 us, then both released (inputs with pull-downs) |
| next step | 340 us after the packet start |
| `gap_sense` | 4 probes 35 us apart, as upstream (D+ high twice = "ACK missed", D- driven high for 2 us and read back low twice = ACK) |

The measured packet period is 493.6 us, against about 491 us on the XIAO (4052 against 4070
packets per 2 s). Drive strength is `GPIO_DRIVE_CAP_0` for the key and `CAP_1` for the pulses,
the nearest steps to upstream's 2 mA and 8 mA.

## Calibration pulses

The same task drives D+ low for 4 us every 1 ms and samples D+ every 100 us, offset by 50 us
from the pulses. It hands off when either:

- D+ is low for 3 samples after `calmin` (1000 ms): calibration done, the ROM re-attaches about
  1.1 s later; or
- `pulsemax` has passed (default 10000 ms; upstream uses 6000).

`pulsemax` is longer than upstream's on purpose. The DWC2 host cannot send SOFs before its own
debounce and port reset, whereas Pico-PIO-USB keeps SOFs going from the moment of attach. If the
ROM releases D+ at about 4 s, as upstream saw once, the host only has to be ready before the
re-attach. On the tested unit, D+ stayed up for the full 10 s, the host took over with D+ still
high, and the ROM tolerated the gap: debounce 20 ms, reset hold 20 ms, recovery 10 ms (see
`sdkconfig.defaults`). Enumeration finished 91 ms after the handoff. The release branch has not
been seen on this port yet.

## USB host and Bulk-Only Transport

`usb_bot.c` replaces upstream's `pio_host.c`.

- **Devices.** It opens the device on `NEW_DEV`, requires `4C4A:8057`, claims the MSC interface
  and finds the bulk endpoints.
- **Transfers.** CBW, data and CSW go through `usb_host_transfer_submit()`. The calling task pumps
  `usb_host_client_handle_events()` until the callback fires, with a 2000 ms timeout; on timeout
  the endpoint is halted, flushed and cleared. IN lengths are rounded up to the endpoint's MPS.
- **Mount sequence.** As upstream: 1500 ms wait, GET MAX LUN, then INQUIRY with retries.
- **Fixed by the controller.** The DWC2 retries NAKs in hardware. Upstream needed a Pico-PIO-USB
  patch for the loader's NAK-heavy bulk transfers; nothing equivalent was needed here.

`jieli_uboot.c` is upstream's file with `time_us_64()` replaced by `esp_timer_get_time()`.

## Loader and keep-alive

The ROM resets the chip after about 4 s without a command. Upstream relies on the client sending
`info` or `read` quickly after UBOOT appears. With a single serial port and a human starting the
client, that race is easy to lose. Because the loader is embedded, the firmware uploads it as
soon as INQUIRY succeeds. This writes RAM only. From then on `jl_keepalive()` sends
`GET_ONLINE_DEVICE` every second, and the FM-1 stays in UBOOT until it loses power.

## One UART for logs and data

The clients (`fm1t.py`, `fm1_transporter_recover.py`) call `reset_input_buffer()` and then
`readline()`, so a log line between a request and its reply would break them. Logs go to a 16
KiB RAM ring. The UART TX task prints them as `# ...` lines only while live logging is on: from
boot until the first `ping`, or after `logon`. ESP-IDF's own `ESP_LOGx` output is redirected
into the same ring with `esp_log_set_vprintf()`, so it cannot interleave with replies either.
The wrapper in `tools/` also skips `#` lines as a second line of defence.

Opening the port must not reset the board. Dev boards wire DTR/RTS to EN and GPIO0, so the
tools set `dtr = False` and `rts = False` on an unopened `serial.Serial` before `open()`.
Verified: two opens with uptime continuing.

## Not done

- **Stock V15 soft key** (USB-MIDI `04 F0 22 24 07 35 7D F7`). Needs a bulk OUT to V15's MIDI
  endpoint. Not needed for a dark unit.
- **A faster data channel.** At 115200 a full read takes about 90 s. The bridge chips go much
  faster, but every client opens at 115200.
- **The automatic re-host reboot.** Upstream reboots the transporter when D+ stays up but
  nothing enumerates. Not ported: with the pad on USB, D+ cannot be read as a GPIO.
- **The D+-release branch** (see above). Logged and handled, not yet observed.
