// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#include "board.h"

#define LOG_SIZE 16384   // power of two

static char ring[LOG_SIZE];
static uint32_t head;        // total bytes written
static uint32_t live_tail;   // total bytes printed live
static uint64_t t0;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

volatile bool g_live_logs = true;

static void put_line(const char *s, uint32_t n) {
    portENTER_CRITICAL_SAFE(&mux);
    for (uint32_t i = 0; i < n; i++) ring[(head + i) & (LOG_SIZE - 1)] = s[i];
    head += n;
    if (head - live_tail > LOG_SIZE) live_tail = head - LOG_SIZE;
    portEXIT_CRITICAL_SAFE(&mux);
}

void dlog(const char *fmt, ...) {
    char line[200];
    int n = snprintf(line, sizeof(line), "# [%10llu us] ", (unsigned long long)(now_us() - t0));
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    put_line(line, (uint32_t)n);
}

// ESP-IDF's own ESP_LOGx output goes into the same ring, so it can never
// interleave with protocol replies on UART0.
static int esp_log_hook(const char *fmt, va_list ap) {
    char line[200] = "# idf: ";
    int n = 7;
    int m = vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    if (m < 0) return 0;
    n += m;
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    // strip ANSI colour / trailing newline, then add exactly one
    while (n > 7 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
    line[n++] = '\n';
    put_line(line, (uint32_t)n);
    return m;
}

void log_init(void) {
    t0 = now_us();
    esp_log_set_vprintf(esp_log_hook);
}

uint32_t log_take_live(char *out, uint32_t max) {
    uint32_t n = 0;
    portENTER_CRITICAL_SAFE(&mux);
    uint32_t avail = head - live_tail;
    if (avail > max) avail = max;
    // only whole lines
    uint32_t last_nl = 0;
    for (uint32_t i = 0; i < avail; i++) {
        char c = ring[(live_tail + i) & (LOG_SIZE - 1)];
        out[i] = c;
        if (c == '\n') last_nl = i + 1;
    }
    n = last_nl;
    live_tail += n;
    portEXIT_CRITICAL_SAFE(&mux);
    return n;
}

uint32_t log_snapshot(char *out, uint32_t max) {
    portENTER_CRITICAL_SAFE(&mux);
    uint32_t avail = head < LOG_SIZE ? head : LOG_SIZE;
    if (avail > max) avail = max;
    uint32_t start = head - avail;
    for (uint32_t i = 0; i < avail; i++) out[i] = ring[(start + i) & (LOG_SIZE - 1)];
    portEXIT_CRITICAL_SAFE(&mux);
    // skip a partial first line
    uint32_t s = 0;
    if (avail == max) {
        while (s < avail && out[s] != '\n') s++;
        if (s < avail) s++;
        memmove(out, out + s, avail - s);
    }
    return avail - s;
}
