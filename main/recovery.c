// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

// FM-1 Transporter (ESP32-S3) - JieLi USB_KEY entry and ROM keep-alive pulses.
//
// Timing copied from pio/usb_key.pio at 1 MHz (1 cycle = 1 us):
//   start:  both pins driven low for 4 us (pull, set pins, set pindirs, set x)
//   bit:    data on D-, clock (D+) low 8 us, then high 12 us (11 + jmp)
//   last:   clock low 8 us, high 10 us, then both released (inputs, pull-down)
//   packet: 4 + 15*20 + 18 = 322 us; next step starts 340 us after the start
// then gap_sense (4 probes, 35 us apart), as in src/recovery.c.
// Everything runs on core 1; each packet is one critical section.

#include "recovery.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

#include "board.h"
#include "log.h"

#define USB_KEY_WORD 0x16EF
#define KEY_PACKET_US 340
#define GAP_PROBES 4
#define GAP_PROBE_SPACING_US 35
#define ACK_PROBE_LOWS 2
#define DP_HIGH_TIMEOUT_MS 500
#define PULSE_PERIOD_US 1000
#define PULSE_SAMPLE_US 100
#define PULSE_LOW_SAMPLES 3

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static inline void out_hi(uint32_t m) { REG_WRITE(GPIO_OUT_W1TS_REG, m); }
static inline void out_lo(uint32_t m) { REG_WRITE(GPIO_OUT_W1TC_REG, m); }
static inline void dir_out(uint32_t m) { REG_WRITE(GPIO_ENABLE_W1TS_REG, m); }
static inline void dir_in(uint32_t m) { REG_WRITE(GPIO_ENABLE_W1TC_REG, m); }
static inline bool rd(uint32_t m) { return (REG_READ(GPIO_IN_REG) & m) != 0; }
static inline bool dp(void) { return rd(DP_BIT); }
static inline bool dm(void) { return rd(DM_BIT); }

void recovery_init(void) {
    gpio_config_t c = {
        .pin_bit_mask = (1ull << PIN_DP) | (1ull << PIN_DM),
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&c);
    out_lo(DP_BIT | DM_BIT);
    dir_in(DP_BIT | DM_BIT);
    gpio_set_drive_capability(PIN_DP, GPIO_DRIVE_CAP_0);
    gpio_set_drive_capability(PIN_DM, GPIO_DRIVE_CAP_0);
}

void recovery_release_for_usb(void) {
    out_lo(DP_BIT | DM_BIT);
    dir_in(DP_BIT | DM_BIT);
    gpio_pulldown_dis(PIN_DP);
    gpio_pulldown_dis(PIN_DM);
    // usb_new_phy() sets CAP_3 on the internal PHY pads; restore it.
    gpio_set_drive_capability(PIN_DP, GPIO_DRIVE_CAP_3);
    gpio_set_drive_capability(PIN_DM, GPIO_DRIVE_CAP_3);
}

static void key_packet(void) {
    portENTER_CRITICAL(&mux);
    uint32_t t = cyc();
    out_lo(DP_BIT | DM_BIT);
    dir_out(DP_BIT | DM_BIT);
    t += 4 * CPU_MHZ;
    cyc_wait_until(t);
    for (int i = 15; i >= 0; i--) {
        // clock falls and data changes together (out pins, 1  side 0)
        if ((USB_KEY_WORD >> i) & 1) {
            REG_WRITE(GPIO_OUT_W1TS_REG, DM_BIT);
            REG_WRITE(GPIO_OUT_W1TC_REG, DP_BIT);
        } else {
            REG_WRITE(GPIO_OUT_W1TC_REG, DM_BIT | DP_BIT);
        }
        t += 8 * CPU_MHZ;
        cyc_wait_until(t);
        out_hi(DP_BIT);   // rising edge: the chip latches D-
        t += (i ? 12 : 10) * CPU_MHZ;
        cyc_wait_until(t);
    }
    out_lo(DP_BIT | DM_BIT);
    dir_in(DP_BIT | DM_BIT);
    portEXIT_CRITICAL(&mux);
}

static bool probe_high(uint32_t m) {
    portENTER_CRITICAL(&mux);
    out_hi(m);
    dir_out(m);
    busy_us(g_set.probe_us);
    bool v = rd(m);
    dir_in(m);
    out_lo(m);
    portEXIT_CRITICAL(&mux);
    return v;
}

// 0: nothing, 1: ACK (D- held low), 2: D+ high in the gap (ACK missed?)
static int gap_sense(bool *alive) {
    int lows = 0, dp_highs = 0;
    for (int i = 0; i < GAP_PROBES; i++) {
        busy_us(GAP_PROBE_SPACING_US);
        if (dp()) {
            if (++dp_highs >= 2) return 2;
        } else {
            dp_highs = 0;
        }
        if (probe_high(DM_BIT)) {
            *alive = true;
            lows = 0;
        } else if (*alive && ++lows >= ACK_PROBE_LOWS) {
            return 1;
        }
    }
    return 0;
}

static bool wait_dp_high(uint32_t timeout_ms) {
    uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000;
    int highs = 0, dm_highs = 0;
    while (now_us() < deadline) {
        if (dp()) {
            if (++highs >= 5) return true;
        } else {
            highs = 0;
        }
        if (dm()) {
            if (++dm_highs == 5) dlog("D- pulled up instead of D+ - are D+/D- wired swapped?");
        } else {
            dm_highs = 0;
        }
        busy_us(50);
    }
    return false;
}

static inline void one_pulse(void) {
    portENTER_CRITICAL(&mux);
    out_lo(DP_BIT);
    dir_out(DP_BIT);
    busy_us(g_set.pulse_low_us);
    dir_in(DP_BIT);
    portEXIT_CRITICAL(&mux);
}

// 4 us low every 1 ms on D+; D+ sampled every 100 us between pulses.
// Returns (pulses stopped, D+ released) when:
//   - D+ low for >= 300 us after cal_min_ms: calibration done, the ROM
//     re-attaches ~1.1 s later and gives up ~2 s after that without a host;
//   - pulse_max_ms elapsed (stop_on_drop=false: always this one).
static void pulse_loop(uint32_t max_ms, bool stop_on_drop) {
    gpio_set_drive_capability(PIN_DP, GPIO_DRIVE_CAP_1);
    uint64_t start = now_us();
    uint64_t next_pulse = start;
    uint64_t next_sample = start + PULSE_SAMPLE_US / 2;
    uint32_t low_samples = 0;
    uint32_t pulses = 0;

    for (;;) {
        uint64_t now = now_us();
        if (now >= next_pulse) {
            one_pulse();
            pulses++;
            next_pulse += PULSE_PERIOD_US;
            continue;
        }
        if (now < next_sample) continue;
        next_sample += PULSE_SAMPLE_US;
        uint64_t elapsed = now - start;

        if (!dp()) {
            if (++low_samples == PULSE_LOW_SAMPLES) {
                if (stop_on_drop && elapsed >= (uint64_t)g_set.cal_min_ms * 1000) {
                    dlog("PULSE: D+ released after %.1f ms (%lu pulses) - calibration done, "
                         "host takes over", elapsed / 1000.0, (unsigned long)pulses);
                    return;
                }
                dlog("PULSE: D+ low blip at %.1f ms, ignored", elapsed / 1000.0);
            }
        } else {
            low_samples = 0;
        }

        if (elapsed >= (uint64_t)max_ms * 1000) {
            dlog("PULSE: %lu ms of pulses (%lu), D+=%d - handing off", (unsigned long)max_ms,
                 (unsigned long)pulses, dp());
            return;
        }
    }
}

void recovery_run(void) {
    uint32_t packets = 0;
    bool alive = false, was_alive = false;
    uint64_t start = now_us();
    uint64_t last_status = start;

    dlog("KEY: sending 0x%04X, D+ clock / D- data. Switch the FM-1 ON now.", USB_KEY_WORD);

    for (;;) {
        uint32_t t_pkt = cyc();
        key_packet();
        packets++;
        cyc_wait_until(t_pkt + KEY_PACKET_US * CPU_MHZ);

        int s = gap_sense(&alive);
        if (alive && !was_alive) {
            dlog("data line probe responds (not proof of a target)");
            was_alive = true;
        }

        if (s) {
            uint64_t t_ack = now_us();
            dlog("%s after %lu packets", s == 1 ? "ACK (data line held low)"
                                                : "D+ high in gap (ACK missed?)",
                 (unsigned long)packets);
            if (s == 2 || wait_dp_high(DP_HIGH_TIMEOUT_MS)) {
                dlog("PULSE: D+ high %.2f ms after the ACK, sending %lu us pulses every 1 ms",
                     (now_us() - t_ack) / 1000.0, (unsigned long)g_set.pulse_low_us);
                pulse_loop(g_set.pulse_max_ms, true);
                return;
            }
            dlog("no D+ pull-up within %d ms (D+=%d D-=%d) - false ACK, resuming key",
                 DP_HIGH_TIMEOUT_MS, dp(), dm());
            alive = was_alive = false;
            continue;
        }

        uint64_t now = now_us();
        if (now - last_status > 2000000) {
            dlog("KEY: %lu packets", (unsigned long)packets);
            last_status = now;
        }
    }
}

void recovery_pulses_only(uint32_t ms) {
    dlog("PULSE: %lu ms of 1 ms pulses for an already attached target", (unsigned long)ms);
    pulse_loop(ms, false);
}

// Drive one line high briefly and read both: catches D+/D- bridged together
// (breadboard rows) or a line shorted to GND. Safe with the FM-1 off.
static void drive_and_read(uint32_t drv, bool *self, bool *other) {
    uint32_t oth = drv == DP_BIT ? DM_BIT : DP_BIT;
    portENTER_CRITICAL(&mux);
    out_hi(drv);
    dir_out(drv);
    busy_us(5);
    *self = rd(drv);
    *other = rd(oth);
    dir_in(drv);
    out_lo(drv);
    portEXIT_CRITICAL(&mux);
    busy_us(50);
}

bool recovery_pin_check(void) {
    bool dp_self, dm_from_dp, dm_self, dp_from_dm;
    drive_and_read(DP_BIT, &dp_self, &dm_from_dp);
    drive_and_read(DM_BIT, &dm_self, &dp_from_dm);
    bool ok = dp_self && dm_self && !dm_from_dp && !dp_from_dm;
    dlog("PINCHECK: D+ drive->read %d (D- saw %d), D- drive->read %d (D+ saw %d): %s", dp_self,
         dm_from_dp, dm_self, dp_from_dm,
         ok ? "OK"
            : (dm_from_dp || dp_from_dm)
                ? "D+ and D- are BRIDGED - check breadboard rows and solder joints"
                : "a line stays LOW while driven: normal with a switched-off FM-1 attached "
                  "(its protection diodes clamp the lines); with nothing attached it means "
                  "a short to GND");
    return ok;
}

bool recovery_target_attached(void) {
    for (int i = 0; i < 50; i++) {
        if (!dp()) return false;
        busy_us(1000);
    }
    return true;
}

bool recovery_wait_detached(uint32_t timeout_ms) {
    uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000;
    int lows = 0;
    while (now_us() < deadline) {
        if (!dp()) {
            if (++lows >= 20) return true;
        } else {
            lows = 0;
        }
        busy_us(100);
    }
    return false;
}
