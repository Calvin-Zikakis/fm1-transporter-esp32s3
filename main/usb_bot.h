// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

#pragma once

#include <stdbool.h>
#include <stdint.h>

// FM-1-facing USB host on the S3's OTG controller (internal PHY, GPIO19/20).

// Installs the USB Host Library with the root port unpowered, then hands
// GPIO19/20 back to plain GPIO (USB pad disabled). Call from a core-0 task
// before recovery_init().
void usb_host_prepare(void);

// The handoff: USB pad on, root port powered. Call right after the pulses stop.
void usb_host_take_bus(void);

// Services the client (enumeration result, mount, INQUIRY retries). Call
// continuously from the host task after usb_host_take_bus().
void usb_host_poll(void);

bool fm1_host_uboot_ready(void);
bool fm1_host_v15_mounted(void);
bool fm1_host_mounted(void);

// One Bulk-Only Transport command (host task only). len == 0: no data stage.
bool fm1_host_bot(const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf, uint16_t len,
                  uint32_t *got);

