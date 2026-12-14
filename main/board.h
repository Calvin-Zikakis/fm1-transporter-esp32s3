// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

#pragma once

// FM-1 Transporter, ESP32-S3 port.
// Wiring: FM-1 D+ -> GPIO20, FM-1 D- -> GPIO19, GND -> GND. Never VBUS.
// GPIO19/20 are the S3's internal USB PHY pads: plain GPIO while keying and
// pulsing, USB OTG host after the handoff.

#include <stdbool.h>
#include <stdint.h>

#include "esp_timer.h"
#include "esp_cpu.h"

#define PIN_DP 20
#define PIN_DM 19
#define DP_BIT (1u << PIN_DP)
#define DM_BIT (1u << PIN_DM)

#define CPU_MHZ 240

static inline uint64_t now_us(void) { return (uint64_t)esp_timer_get_time(); }
static inline uint32_t cyc(void) { return esp_cpu_get_cycle_count(); }
static inline void cyc_wait_until(uint32_t t) {
    while ((int32_t)(cyc() - t) < 0) {
    }
}
static inline void busy_us(uint32_t us) { cyc_wait_until(cyc() + us * CPU_MHZ); }

// Runtime settings (changed with `set <name> <value>` on the UART).
typedef struct {
    volatile uint32_t pulse_max_ms;   // hand off after this long if D+ never drops
    volatile uint32_t cal_min_ms;     // a D+ drop after this long = calibration done
    volatile uint32_t pulse_low_us;   // width of each D+ low pulse
    volatile uint32_t probe_us;       // ACK probe settle time
    volatile uint32_t hold_ms;        // hold proto requests this long after handoff
} fm1_settings_t;

extern fm1_settings_t g_set;

// Set once the USB host owns GPIO19/20 (or the ACK-only build finished).
extern volatile bool g_handed_off;
extern volatile uint64_t g_handoff_us;

void fm1_rekey(void);   // reboot into forced USB_KEY mode
