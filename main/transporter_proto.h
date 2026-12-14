// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

#pragma once

// Mac-facing data channel on UART0 (115200 8N1), same line protocol as
// FM-1-transporter src/transporter_proto.h:
//
//   ping                  -> PONG          (any time; also stops live logs)
//   status                -> OK uboot=<0|1> v15=<0|1> loader=<0|1> loader_running=<0|1>
//   runapp                -> OK | ERR no-loader
//   rekey                 -> OK rekey, then the S3 reboots into USB_KEY mode
//   info                  -> OK key=980F type=3 id=856014 | ERR <why>
//   read <addr> <len>     -> DATA <len>\n <raw bytes> END <crc32>\n | ERR <why>
//   ldr <off> <len> <crc32>\n <raw bytes>   -> OK | ERR <why>
//   wsec <addr> <crc32>\n <4096 raw bytes>  -> OK | ERR <why>
//   memw/memr/jump        ROM-stage RAM access, as upstream
//
// Port-specific (answered at once, from the UART task):
//   set <name> <value>    -> OK <name>=<value>   (pulsemax, calmin, pulselow, probe, hold)
//   get                   -> OK pulsemax=.. calmin=.. pulselow=.. probe=.. hold=..
//   log                   -> the RAM log ring, "# ..." lines, then "END LOG"
//   logon / logoff        -> live "# ..." log lines on/off
//
// Requests other than the port-specific ones and `ldr` are held until the
// FM-1 answered INQUIRY, or `hold` ms after the handoff, whichever is first.
// The wl82loader blob is built in, so `ldr` is optional.

void proto_uart_init(void);   // UART driver + RX/TX tasks on core 0

void fm1_proto_poll(void);    // host task: handle a pending request, if any
