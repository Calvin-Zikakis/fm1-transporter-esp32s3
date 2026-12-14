// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

// FM-1 Transporter - ESP32-S3 port.
//
// Wiring: FM-1 D+ -> GPIO20, FM-1 D- -> GPIO19, GND -> GND. Never VBUS.
// The computer talks to the board's USB-to-UART port (115200 8N1). Nothing
// may be plugged into the S3's native USB connector: those are the FM-1's pins.
//
// core 0: UART RX/TX tasks, USB Host Library task
// core 1: USB_KEY + ACK + pulses (bit-banged), then the USB host client and
//         the data protocol. GPIO19/20 have one owner at a time.

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_system.h"

#include "board.h"
#include "jieli_uboot.h"
#include "log.h"
#include "recovery.h"
#include "transporter_proto.h"
#include "usb_bot.h"

#ifndef FM1T_ACK_ONLY
#define FM1T_ACK_ONLY 0
#endif

#define ATTACHED_PULSE_MS 6000
#define REKEY_MAGIC 0x4B455931   // "KEY1"

fm1_settings_t g_set = {
    .pulse_max_ms = 10000,   // wait for the D+ release up to 10 s (handoff doc option a)
    .cal_min_ms = 1000,
    .pulse_low_us = 4,
    .probe_us = 2,
    .hold_ms = 20000,
};

volatile bool g_handed_off;
volatile uint64_t g_handoff_us;

static RTC_NOINIT_ATTR uint32_t rekey_magic;

extern const uint8_t loader_start[] asm("_binary_wl82loader_bin_start");
extern const uint8_t loader_end[] asm("_binary_wl82loader_bin_end");

void fm1_rekey(void) {
    rekey_magic = REKEY_MAGIC;
    esp_restart();
}

static void fm1_task(void *arg) {
    (void)arg;
    bool force_key = rekey_magic == REKEY_MAGIC && esp_reset_reason() == ESP_RST_SW;
    rekey_magic = 0;

    vTaskDelay(pdMS_TO_TICKS(200));
    recovery_pin_check();

    if (force_key) {
        dlog("REKEY: waiting for D+ to drop (loader watchdog / power-off)");
        bool dropped = recovery_wait_detached(15000);
        dlog("REKEY: %s; USB_KEY forced now",
             dropped ? "D+ dropped" : "D+ still high after 15 s - power-cycle the FM-1");
        recovery_run();
    } else if (recovery_target_attached()) {
        dlog("D+ already pulled up (FM-1 app or a waiting UBOOT) - skipping USB_KEY");
        recovery_pulses_only(ATTACHED_PULSE_MS);
    } else {
        recovery_run();
    }

#if FM1T_ACK_ONLY
    // Stage 1 build: stop here. The ROM gives up and boots flash (dark again).
    g_handoff_us = now_us();
    g_handed_off = true;
    dlog("ACK-ONLY build: pulses stopped, no USB host. The FM-1 will go dark again; "
         "that is expected. Reset the board to run again.");
    for (;;) {
        fm1_proto_poll();
        vTaskDelay(1);
    }
#else
    // The ROM holds D+ up (or just released it) and our pulses have just
    // stopped. Swap owners with the smallest possible gap.
    uint64_t t_release = now_us();
    recovery_release_for_usb();
    usb_host_take_bus();
    uint64_t t_host = now_us();
    g_handoff_us = t_host;
    g_handed_off = true;
    dlog("HANDOFF: pulses stopped, USB pad + root port on in %llu us",
         (unsigned long long)(t_host - t_release));

    for (;;) {
        usb_host_poll();
        fm1_proto_poll();
    }
#endif
}

void app_main(void) {
    log_init();
    proto_uart_init();

    dlog("FM-1 Transporter, ESP32-S3 port%s. D+=GPIO20 D-=GPIO19 GND, no VBUS.",
         FM1T_ACK_ONLY ? " (ACK-ONLY build)" : "");

    size_t n = (size_t)(loader_end - loader_start);
    if (n == JL_LOADER_SIZE && jl_loader_load(0, loader_start, (uint32_t)n)) {
        dlog("wl82loader built in (%u bytes)", (unsigned)n);
    } else {
        dlog("wl82loader NOT loaded (embedded size %u, want %u)", (unsigned)n,
             (unsigned)JL_LOADER_SIZE);
    }

#if !FM1T_ACK_ONLY
    usb_host_prepare();
#endif
    recovery_init();

    dlog("Keep the FM-1 OFF until the key runs, then switch it ON.");
    xTaskCreatePinnedToCore(fm1_task, "fm1", 8192, NULL, configMAX_PRIORITIES - 2, NULL, 1);
}
