// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

// FM-1 Transporter (ESP32-S3) - data channel on UART0.
// Request handling ported from FM-1-transporter src/transporter_proto.c (MIT);
// TinyUSB CDC replaced by the UART driver, core 0/core 1 split kept.

#include "transporter_proto.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "driver/uart.h"

#include "board.h"
#include "jieli_uboot.h"
#include "log.h"
#include "usb_bot.h"

#define UART UART_NUM_0
#define BAUD 115200
#define REQ_LINE_MAX 64
#define TX_SB_SIZE 16384

// UART task -> host task: one request line at a time, plus a binary payload.
static char rx_line[REQ_LINE_MAX];
static unsigned rx_len;
static uint8_t sector[JL_SECTOR_SIZE] __attribute__((aligned(4)));
static unsigned sector_fill;
static bool rx_binary;
static unsigned rx_expect;
static char req[REQ_LINE_MAX];
static volatile bool req_pending;
static volatile bool req_busy;

// host task -> UART TX task
static StreamBufferHandle_t tx_sb;

static uint8_t io[JL_READ_MAX] __attribute__((aligned(4)));

static void uart_str(const char *s) { uart_write_bytes(UART, s, strlen(s)); }

static void uart_linef(const char *fmt, ...) {
    char line[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    uart_write_bytes(UART, line, (size_t)n);
}

//--------------------------------------------------------------------+
// UART task (core 0): immediate commands, request framing
//--------------------------------------------------------------------+

static void do_set(char *args) {
    char *name = strtok(args, " \t");
    char *val = strtok(NULL, " \t");
    if (!name || !val) {
        uart_str("ERR usage: set <pulsemax|calmin|pulselow|probe|hold> <value>\n");
        return;
    }
    uint32_t v = (uint32_t)strtoul(val, NULL, 0);
    volatile uint32_t *p = NULL;
    uint32_t lo = 0, hi = 0;
    if (!strcmp(name, "pulsemax")) { p = &g_set.pulse_max_ms; lo = 1000; hi = 30000; }
    else if (!strcmp(name, "calmin")) { p = &g_set.cal_min_ms; lo = 0; hi = 30000; }
    else if (!strcmp(name, "pulselow")) { p = &g_set.pulse_low_us; lo = 1; hi = 20; }
    else if (!strcmp(name, "probe")) { p = &g_set.probe_us; lo = 1; hi = 20; }
    else if (!strcmp(name, "hold")) { p = &g_set.hold_ms; lo = 0; hi = 120000; }
    if (!p) {
        uart_str("ERR unknown setting\n");
        return;
    }
    if (v < lo || v > hi) {
        uart_linef("ERR range %lu..%lu", (unsigned long)lo, (unsigned long)hi);
        return;
    }
    *p = v;
    dlog("SET %s=%lu", name, (unsigned long)v);
    uart_linef("OK %s=%lu", name, (unsigned long)v);
}

static void do_get(void) {
    uart_linef("OK pulsemax=%lu calmin=%lu pulselow=%lu probe=%lu hold=%lu handed_off=%d",
               (unsigned long)g_set.pulse_max_ms, (unsigned long)g_set.cal_min_ms,
               (unsigned long)g_set.pulse_low_us, (unsigned long)g_set.probe_us,
               (unsigned long)g_set.hold_ms, g_handed_off);
}

static void do_log_dump(void) {
    static char snap[16384];
    uint32_t n = log_snapshot(snap, sizeof(snap));
    uart_write_bytes(UART, snap, n);
    uart_str("END LOG\n");
}

static void proto_rx(const uint8_t *buf, unsigned len) {
    for (unsigned i = 0; i < len; i++) {
        if (rx_binary) {
            unsigned n = len - i;
            if (n > rx_expect - sector_fill) n = rx_expect - sector_fill;
            memcpy(&sector[sector_fill], &buf[i], n);
            sector_fill += n;
            i += n - 1;
            if (sector_fill == rx_expect) {
                rx_binary = false;
                __sync_synchronize();
                req_pending = true;
            }
            continue;
        }
        char c = (char)buf[i];
        if (c == '\r') continue;
        if (c != '\n') {
            if (rx_len < REQ_LINE_MAX - 1) rx_line[rx_len++] = c;
            continue;
        }
        rx_line[rx_len] = 0;
        rx_len = 0;
        if (!rx_line[0]) continue;

        if (!strcmp(rx_line, "ping")) {
            g_live_logs = false;   // a client is here: replies only from now on
            uart_str("PONG\n");
            continue;
        }
        if (!strcmp(rx_line, "rekey")) {
            uart_str("OK rekey\n");
            uart_wait_tx_done(UART, pdMS_TO_TICKS(100));
            fm1_rekey();
            continue;
        }
        if (!strncmp(rx_line, "set ", 4)) { do_set(rx_line + 4); continue; }
        if (!strcmp(rx_line, "get")) { do_get(); continue; }
        if (!strcmp(rx_line, "log")) { do_log_dump(); continue; }
        if (!strcmp(rx_line, "logon")) { g_live_logs = true; uart_str("OK logon\n"); continue; }
        if (!strcmp(rx_line, "logoff")) { g_live_logs = false; uart_str("OK logoff\n"); continue; }

        if (req_pending) continue;   // one request at a time; drop extras
        memcpy(req, rx_line, sizeof(req));
        if (!strncmp(rx_line, "wsec ", 5)) {
            sector_fill = 0;
            rx_expect = JL_SECTOR_SIZE;
            rx_binary = true;
            continue;
        }
        if (!strncmp(rx_line, "ldr ", 4) || !strncmp(rx_line, "memw ", 5)) {
            // ldr <off> <len> <crc32> / memw <addr> <len> <crc32>, then <len> raw bytes
            char *a = strchr(rx_line + 4, ' ');
            unsigned long n = a ? strtoul(a + 1, NULL, 0) : 0;
            if (n >= 1 && n <= JL_SECTOR_SIZE) {
                sector_fill = 0;
                rx_expect = (unsigned)n;
                rx_binary = true;
                continue;
            }
        }
        __sync_synchronize();
        req_pending = true;
    }
}

static void rx_task(void *arg) {
    (void)arg;
    static uint8_t buf[512];
    for (;;) {
        int n = uart_read_bytes(UART, buf, sizeof(buf), pdMS_TO_TICKS(5));
        if (n > 0) proto_rx(buf, (unsigned)n);
    }
}

static void tx_task(void *arg) {
    (void)arg;
    static uint8_t buf[1024];
    static char lbuf[1024];
    for (;;) {
        size_t n = xStreamBufferReceive(tx_sb, buf, sizeof(buf), pdMS_TO_TICKS(5));
        if (n) {
            uart_write_bytes(UART, buf, n);
            continue;
        }
        if (g_live_logs && !req_busy && !req_pending) {
            uint32_t m = log_take_live(lbuf, sizeof(lbuf));
            if (m) uart_write_bytes(UART, lbuf, m);
        }
    }
}

void proto_uart_init(void) {
    uart_config_t cfg = {
        .baud_rate = BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(UART, 16384, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART, &cfg));
    tx_sb = xStreamBufferCreate(TX_SB_SIZE, 1);
    xTaskCreatePinnedToCore(rx_task, "uart_rx", 4096, NULL, 15, NULL, 0);
    xTaskCreatePinnedToCore(tx_task, "uart_tx", 4096, NULL, 14, NULL, 0);
}

//--------------------------------------------------------------------+
// host task (core 1)
//--------------------------------------------------------------------+

static void tx_bytes(const void *data, uint32_t len) {
    const uint8_t *p = data;
    while (len) {
        size_t n = xStreamBufferSend(tx_sb, p, len, portMAX_DELAY);
        p += n;
        len -= (uint32_t)n;
    }
}

static void tx_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tx_line(const char *fmt, ...) {
    char line[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    tx_bytes(line, (uint32_t)n);
}

// zlib-compatible CRC-32
static uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t len) {
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static void do_write_sector(uint32_t addr, uint32_t crc) {
    uint32_t got = crc32_update(0, sector, JL_SECTOR_SIZE);
    if (got != crc) {
        tx_line("ERR crc %08lX", (unsigned long)got);
        return;
    }
    if (addr < JL_WRITE_MIN || addr >= JL_WRITE_END || (addr % JL_SECTOR_SIZE)) {
        tx_line("ERR range");
        return;
    }
    dlog("PROTO: write sector %06lX", (unsigned long)addr);
    tx_line(jl_flash_write_sector(addr, sector) ? "OK" : "ERR write");
}

static void do_read(uint32_t addr, uint32_t len) {
    if (len == 0 || addr >= JL_FLASH_SIZE || len > JL_FLASH_SIZE - addr) {
        tx_line("ERR range");
        return;
    }
    if (!jl_ensure_loader()) {
        tx_line("ERR loader");
        return;
    }
    dlog("PROTO: read %06lX+%lu", (unsigned long)addr, (unsigned long)len);
    uint64_t t0 = now_us();
    tx_line("DATA %lu", (unsigned long)len);

    uint32_t crc = 0;
    uint32_t chunk = jl_read_chunk();
    for (uint32_t off = 0; off < len; off += chunk) {
        uint16_t n = (uint16_t)((len - off) < chunk ? (len - off) : chunk);
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; attempt++) ok = jl_flash_read(addr + off, n, io);
        if (!ok) {
            memset(io, 0, n);
            tx_bytes(io, n);
            for (off += n; off < len; off += chunk) {
                uint32_t m = (len - off) < chunk ? (len - off) : chunk;
                tx_bytes(io, m);
            }
            tx_line("END FAIL");
            return;
        }
        crc = crc32_update(crc, io, n);
        // The UART drains at ~11.5 KB/s; the loader resets after ~3 s idle,
        // and tx_bytes blocks while the stream buffer is full. Reads are
        // spaced by that drain (a 4 KiB chunk is ~0.36 s), well inside 3 s.
        tx_bytes(io, n);
    }
    tx_line("END %08lX", (unsigned long)crc);
    dlog("PROTO: read done, %lu bytes in %.2f s, crc32 %08lX", (unsigned long)len,
         (now_us() - t0) / 1e6, (unsigned long)crc);
}

static void do_memw(uint32_t addr, uint32_t len, uint32_t crc) {
    if (len < 1 || len > JL_SECTOR_SIZE) {
        tx_line("ERR len");
        return;
    }
    uint32_t got = crc32_update(0, sector, len);
    if (got != crc) {
        tx_line("ERR crc %08lX", (unsigned long)got);
        return;
    }
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    for (uint32_t off = 0; off < len; off += JL_IO_SIZE) {
        uint16_t n = (uint16_t)((len - off) < JL_IO_SIZE ? (len - off) : JL_IO_SIZE);
        if (!jl_rom_mem_write(addr + off, &sector[off], n)) {
            tx_line("ERR memw at %08lX", (unsigned long)(addr + off));
            return;
        }
    }
    tx_line("OK");
}

static void do_memr(uint32_t addr, uint32_t len) {
    if (len < 1 || len > JL_READ_MAX) {
        tx_line("ERR len");
        return;
    }
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    for (uint32_t off = 0; off < len; off += JL_IO_SIZE) {
        uint16_t n = (uint16_t)((len - off) < JL_IO_SIZE ? (len - off) : JL_IO_SIZE);
        if (!jl_rom_mem_read(addr + off, n, &io[off])) {
            tx_line("ERR memr at %08lX", (unsigned long)(addr + off));
            return;
        }
    }
    tx_line("DATA %lu", (unsigned long)len);
    tx_bytes(io, len);
    tx_line("END %08lX", (unsigned long)crc32_update(0, io, len));
}

static void do_ldr(uint32_t off, uint32_t len, uint32_t crc) {
    uint32_t got = crc32_update(0, sector, len);
    if (got != crc) {
        tx_line("ERR crc %08lX", (unsigned long)got);
        return;
    }
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    tx_line(jl_loader_load(off, sector, len) ? "OK" : "ERR loader-range");
}

static void do_jump(uint32_t addr, uint32_t arg) {
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    dlog("PROTO: jump %08lX arg %04lX", (unsigned long)addr, (unsigned long)arg);
    uint64_t t0 = now_us();
    bool ok = jl_rom_jump(addr, (uint16_t)arg);
    uint32_t ms = (uint32_t)((now_us() - t0) / 1000);
    if (ok) tx_line("OK ms=%lu", (unsigned long)ms);
    else tx_line("ERR jump ms=%lu", (unsigned long)ms);
}

static bool held(const char *line) {
    if (!strncmp(line, "ldr ", 4)) return false;
    if (fm1_host_uboot_ready()) return false;
    if (!g_handed_off) return true;
    return now_us() - g_handoff_us < (uint64_t)g_set.hold_ms * 1000;
}

void fm1_proto_poll(void) {
    if (!req_pending || held(req)) {
        jl_keepalive();
        return;
    }
    __sync_synchronize();
    req_busy = true;
    char line[REQ_LINE_MAX];
    memcpy(line, req, sizeof(line));
    req_pending = false;
    dlog("PROTO: > %s", line);

    char *argv[4] = {0};
    int argc = 0;
    for (char *tok = strtok(line, " \t"); tok && argc < 4; tok = strtok(NULL, " \t")) {
        argv[argc++] = tok;
    }
    if (!argc) {
        req_busy = false;
        return;
    }

    if (!strcmp(argv[0], "status")) {
        tx_line("OK uboot=%d v15=%d loader=%d loader_running=%d", fm1_host_uboot_ready(),
                fm1_host_v15_mounted(), jl_have_loader(), jl_loader_running());
    } else if (!strcmp(argv[0], "uboot")) {
        if (fm1_host_uboot_ready()) tx_line("OK uboot");
        else tx_line(fm1_host_v15_mounted() ? "ERR no-softkey" : "ERR no-v15");
    } else if (!strcmp(argv[0], "info")) {
        jl_info_t info;
        if (!fm1_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else if (!jl_info(&info)) {
            tx_line("ERR info");
        } else {
            dlog("PROTO: chip key %04X, device type %u, flash id %06lX", info.chip_key,
                 info.dev_type, (unsigned long)info.flash_id);
            tx_line("OK key=%04X type=%u id=%06lX", info.chip_key, info.dev_type,
                    (unsigned long)info.flash_id);
        }
    } else if (!strcmp(argv[0], "read") && argc == 3) {
        if (!fm1_host_uboot_ready()) tx_line("ERR no-uboot");
        else do_read(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0));
    } else if (!strcmp(argv[0], "runapp")) {
        tx_line(jl_run_app() ? "OK" : "ERR no-loader");
    } else if (!strcmp(argv[0], "wsec") && argc == 3) {
        if (!fm1_host_uboot_ready()) tx_line("ERR no-uboot");
        else do_write_sector(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 16));
    } else if (!strcmp(argv[0], "ldr") && argc == 4) {
        do_ldr(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0), strtoul(argv[3], NULL, 16));
    } else if (!strcmp(argv[0], "memw") && argc == 4) {
        if (!fm1_host_uboot_ready()) tx_line("ERR no-uboot");
        else do_memw(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0),
                     strtoul(argv[3], NULL, 16));
    } else if (!strcmp(argv[0], "memr") && argc == 3) {
        if (!fm1_host_uboot_ready()) tx_line("ERR no-uboot");
        else do_memr(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0));
    } else if (!strcmp(argv[0], "jump") && argc == 3) {
        if (!fm1_host_uboot_ready()) tx_line("ERR no-uboot");
        else do_jump(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0));
    } else {
        tx_line("ERR unknown");
    }
    req_busy = false;
}
