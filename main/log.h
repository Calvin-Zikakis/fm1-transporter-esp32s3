// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Logs go into a RAM ring and never block. The UART task prints them as
// "# ..." lines while live logging is on (until the first `ping`, or after
// `logon`). `log` dumps the ring.

void log_init(void);
void dlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

extern volatile bool g_live_logs;

// UART task: copy up to max bytes of complete, not yet printed lines.
uint32_t log_take_live(char *out, uint32_t max);
// Copy the whole ring (oldest first) for the `log` command.
uint32_t log_snapshot(char *out, uint32_t max);
