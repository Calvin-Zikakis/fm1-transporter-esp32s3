// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

#pragma once

#include <stdbool.h>
#include <stdint.h>

// JieLi USB_KEY entry and ROM calibration pulses, bit-banged on GPIO19/20.
// Port of FM-1-transporter src/recovery.c + pio/usb_key.pio (same timing).

// GPIO19/20 as plain inputs with pull-downs. The USB pad must be disabled.
void recovery_init(void);

// Boot-time short check on GPIO19/20; logs PINCHECK.
bool recovery_pin_check(void);

// True if something already pulls D+ up (50 ms steady).
bool recovery_target_attached(void);

// Waits until D+ is steadily low.
bool recovery_wait_detached(uint32_t timeout_ms);

// Sends USB_KEY until the ROM ACKs, then runs the pulse phase. Returns with
// the bus released at the last possible moment: call the handoff right away.
void recovery_run(void);

// Pulses only (target already attached), then returns like recovery_run().
void recovery_pulses_only(uint32_t ms);

// Both pins to inputs, pulls off (the USB host's own 15k pull-downs take over).
void recovery_release_for_usb(void);
