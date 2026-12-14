// SPDX-License-Identifier: MIT
// Copyright (c) 2026 kurogedelic (FM-1 Transporter)
// Copyright (c) 2026 Calvin-Zikakis (ESP32-S3 port)

// FM-1 Transporter (ESP32-S3) - USB host + Bulk-Only Transport for the JieLi
// UBOOT (4C4A:8057). Port of FM-1-transporter src/pio_host.c onto the ESP-IDF
// USB Host Library (DWC2 OTG controller, internal PHY on GPIO19/20).

#include "usb_bot.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "usb/usb_host.h"
#include "hal/usb_wrap_ll.h"
#include "soc/usb_wrap_struct.h"

#include "board.h"
#include "jieli_uboot.h"
#include "log.h"

#define FM1_VID 0x4C4A
#define FM1_PID 0x8057
#define FM1_V15_PID 0xC755
#define XFER_TIMEOUT_MS 2000
#define FIRST_CBW_DELAY_MS 1500
#define INQUIRY_RETRY_MS 300
#define INQUIRY_TRIES 30
#define ATTACH_STATUS_MS 2000
#define BULK_BUF (JL_READ_MAX + 64)

static usb_host_client_handle_t client;
static usb_device_handle_t dev;
static usb_transfer_t *xb;   // bulk
static usb_transfer_t *xc;   // control

static volatile bool new_dev_pending;
static volatile uint8_t new_dev_addr;
static volatile bool dev_gone;
static volatile bool xfer_done;

static uint8_t ep_in, ep_out, msc_itf;
static bool itf_claimed;
static uint16_t mps_in = 64;
static bool mounted, mounted_is_v15, uboot_ready;
static uint32_t cbw_tag = 1;
static uint64_t host_start_us, last_status_us, mount_us, next_inquiry_us;
static int inquiry_tries;

//--------------------------------------------------------------------+
// Setup and handoff
//--------------------------------------------------------------------+

static void client_cb(const usb_host_client_event_msg_t *msg, void *arg) {
    (void)arg;
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        new_dev_addr = msg->new_dev.address;
        new_dev_pending = true;
    } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        dev_gone = true;
    }
}

static void lib_task(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
    }
}

void usb_host_prepare(void) {
    usb_host_config_t cfg = {
        .skip_phy_setup = false,
        .root_port_unpowered = true,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    ESP_ERROR_CHECK(usb_host_install(&cfg));
    // The PHY is now the OTG host's; give the pads back to the GPIO matrix
    // until the handoff.
    usb_wrap_ll_phy_enable_pad(&USB_WRAP, false);

    xTaskCreatePinnedToCore(lib_task, "usb_lib", 4096, NULL, 20, NULL, 0);

    usb_host_client_config_t cc = {
        .is_synchronous = false,
        .max_num_event_msg = 5,
        .async = {.client_event_callback = client_cb, .callback_arg = NULL},
    };
    ESP_ERROR_CHECK(usb_host_client_register(&cc, &client));
    ESP_ERROR_CHECK(usb_host_transfer_alloc(BULK_BUF, 0, &xb));
    ESP_ERROR_CHECK(usb_host_transfer_alloc(64, 0, &xc));
}

void usb_host_take_bus(void) {
    usb_wrap_ll_phy_enable_pad(&USB_WRAP, true);
    esp_err_t e = usb_host_lib_set_root_port_power(true);
    host_start_us = last_status_us = now_us();
    if (e != ESP_OK) dlog("HOST: root port power failed: %s", esp_err_to_name(e));
}

//--------------------------------------------------------------------+
// Blocking transfers (host task only; callbacks run inside
// usb_host_client_handle_events, which we pump while waiting)
//--------------------------------------------------------------------+

static void xfer_cb(usb_transfer_t *t) {
    (void)t;
    xfer_done = true;
}

static bool wait_xfer(usb_transfer_t *t, bool can_halt) {
    uint64_t deadline = now_us() + XFER_TIMEOUT_MS * 1000ull;
    while (!xfer_done) {
        usb_host_client_handle_events(client, 1);
        if (!xfer_done && now_us() > deadline) {
            if (can_halt) {
                usb_host_endpoint_halt(t->device_handle, t->bEndpointAddress);
                usb_host_endpoint_flush(t->device_handle, t->bEndpointAddress);
                uint64_t d2 = now_us() + 500000;
                while (!xfer_done && now_us() < d2) usb_host_client_handle_events(client, 1);
                usb_host_endpoint_clear(t->device_handle, t->bEndpointAddress);
            } else {
                // EP0 cannot be halted from here; wait for the HCD.
                uint64_t d2 = now_us() + 3000000;
                while (!xfer_done && now_us() < d2) usb_host_client_handle_events(client, 1);
            }
            dlog("HOST: EP %02X timeout", t->bEndpointAddress);
            return false;
        }
    }
    return true;
}

static bool ctrl_sync(uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *buf,
                      uint16_t len) {
    if (!dev || len > 64 - sizeof(usb_setup_packet_t)) return false;
    usb_setup_packet_t *s = (usb_setup_packet_t *)xc->data_buffer;
    s->bmRequestType = type;
    s->bRequest = req;
    s->wValue = value;
    s->wIndex = index;
    s->wLength = len;
    if (!(type & 0x80) && len) memcpy(xc->data_buffer + sizeof(*s), buf, len);
    xc->num_bytes = sizeof(*s) + len;
    xc->device_handle = dev;
    xc->bEndpointAddress = 0;
    xc->callback = xfer_cb;
    xc->context = NULL;
    xc->timeout_ms = XFER_TIMEOUT_MS;
    xfer_done = false;
    esp_err_t e = usb_host_transfer_submit_control(client, xc);
    if (e != ESP_OK) {
        dlog("HOST: control %02X/%02X submit failed: %s", type, req, esp_err_to_name(e));
        return false;
    }
    if (!wait_xfer(xc, false)) return false;
    if (xc->status != USB_TRANSFER_STATUS_COMPLETED) {
        dlog("HOST: control %02X/%02X status %d%s", type, req, xc->status,
             xc->status == USB_TRANSFER_STATUS_STALL ? " (STALL)" : "");
        return false;
    }
    if ((type & 0x80) && len) {
        int n = xc->actual_num_bytes - (int)sizeof(*s);
        if (n > 0) memcpy(buf, xc->data_buffer + sizeof(*s), (size_t)n);
    }
    return true;
}

static bool clear_halt(uint8_t ep) {
    usb_host_endpoint_clear(dev, ep);
    return ctrl_sync(0x02, 0x01 /* CLEAR_FEATURE */, 0 /* ENDPOINT_HALT */, ep, NULL, 0);
}

static bool edpt_sync(uint8_t ep, void *buf, uint16_t len, uint32_t *actual) {
    if (!dev || dev_gone) return false;
    bool in = ep & 0x80;
    int n = len;
    if (in) n = (len + mps_in - 1) / mps_in * mps_in;   // IN: multiple of MPS
    if (n > BULK_BUF) return false;
    if (!in && len) memcpy(xb->data_buffer, buf, len);
    xb->num_bytes = n;
    xb->device_handle = dev;
    xb->bEndpointAddress = ep;
    xb->callback = xfer_cb;
    xb->context = NULL;
    xb->timeout_ms = XFER_TIMEOUT_MS;
    xb->flags = 0;
    xfer_done = false;
    esp_err_t e = usb_host_transfer_submit(xb);
    if (e != ESP_OK) {
        dlog("HOST: EP %02X submit failed: %s", ep, esp_err_to_name(e));
        return false;
    }
    if (!wait_xfer(xb, true)) return false;
    if (xb->status == USB_TRANSFER_STATUS_STALL) {
        dlog("HOST: EP %02X STALL, clearing", ep);
        clear_halt(ep);
        return false;
    }
    if (xb->status != USB_TRANSFER_STATUS_COMPLETED) {
        dlog("HOST: EP %02X status %d", ep, xb->status);
        return false;
    }
    uint32_t got = (uint32_t)xb->actual_num_bytes;
    if (in) {
        if (got > len) got = len;
        if (buf && got) memcpy(buf, xb->data_buffer, got);
    }
    if (actual) *actual = got;
    return true;
}

typedef struct __attribute__((packed)) {
    uint32_t signature;
    uint32_t tag;
    uint32_t total_bytes;
    uint8_t dir;
    uint8_t lun;
    uint8_t cmd_len;
    uint8_t command[16];
} cbw_t;

typedef struct __attribute__((packed)) {
    uint32_t signature;
    uint32_t tag;
    uint32_t data_residue;
    uint8_t status;
} csw_t;

static bool bot_cmd(const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf, uint16_t len,
                    uint32_t *got) {
    cbw_t cbw = {0};
    csw_t csw = {0};
    cbw.signature = 0x43425355;
    cbw.tag = cbw_tag++;
    cbw.total_bytes = len;
    cbw.dir = in ? 0x80 : 0;
    cbw.cmd_len = cdb_len;
    memcpy(cbw.command, cdb, cdb_len);

    if (!edpt_sync(ep_out, &cbw, sizeof(cbw), NULL)) {
        dlog("HOST: CBW not accepted");
        return false;
    }
    if (len && !edpt_sync(in ? ep_in : ep_out, buf, len, got)) {
        // BOT: after a data-stage failure still try to collect the CSW.
        uint32_t n = 0;
        edpt_sync(ep_in, &csw, sizeof(csw), &n);
        return false;
    }
    uint32_t n = 0;
    if (!edpt_sync(ep_in, &csw, sizeof(csw), &n) || n != sizeof(csw)) {
        dlog("HOST: no CSW (got %lu)", (unsigned long)n);
        return false;
    }
    if (csw.signature != 0x53425355 || csw.tag != cbw.tag) {
        dlog("HOST: bad CSW sig=%08lx tag=%lu", (unsigned long)csw.signature,
             (unsigned long)csw.tag);
        return false;
    }
    if (csw.status != 0) {
        dlog("HOST: CSW status %u residue %lu", csw.status, (unsigned long)csw.data_residue);
        return false;
    }
    return true;
}

bool fm1_host_bot(const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf, uint16_t len,
                  uint32_t *got) {
    if (!mounted || !uboot_ready) return false;
    return bot_cmd(cdb, cdb_len, in, buf, len, got);
}

bool fm1_host_uboot_ready(void) { return mounted && uboot_ready; }
bool fm1_host_v15_mounted(void) { return mounted && mounted_is_v15; }
bool fm1_host_mounted(void) { return mounted; }

//--------------------------------------------------------------------+
// Mount: descriptors, interface claim, then GET MAX LUN + INQUIRY
//--------------------------------------------------------------------+

static void unmount(void) {
    if (dev) {
        if (itf_claimed) usb_host_interface_release(client, dev, msc_itf);
        usb_host_device_close(client, dev);
    }
    dev = NULL;
    itf_claimed = false;
    mounted = mounted_is_v15 = uboot_ready = false;
    inquiry_tries = 0;
    ep_in = ep_out = 0;
}

static bool open_device(uint8_t addr) {
    esp_err_t e = usb_host_device_open(client, addr, &dev);
    if (e != ESP_OK) {
        dlog("HOST: device_open(%u) failed: %s", addr, esp_err_to_name(e));
        dev = NULL;
        return false;
    }
    const usb_device_desc_t *dd;
    usb_host_get_device_descriptor(dev, &dd);
    dlog("DEVICE DESCRIPTOR: VID=%04X PID=%04X bcdDevice=%04X bcdUSB=%04X class=%02X ep0=%u",
         dd->idVendor, dd->idProduct, dd->bcdDevice, dd->bcdUSB, dd->bDeviceClass,
         dd->bMaxPacketSize0);
    mounted_is_v15 = dd->idVendor == FM1_VID && dd->idProduct == FM1_V15_PID;
    if (mounted_is_v15) {
        dlog("  stock FM-1 application (V15). The USB-MIDI soft key is not implemented in "
             "this port: send `rekey`, then switch the FM-1 off and on.");
        mounted = true;
        return false;
    }
    if (dd->idVendor != FM1_VID || dd->idProduct != FM1_PID) {
        dlog("  not the JieLi UBOOT (%04X:%04X expected)", FM1_VID, FM1_PID);
        return false;
    }

    const usb_config_desc_t *cd;
    if (usb_host_get_active_config_descriptor(dev, &cd) != ESP_OK) {
        dlog("HOST: no active configuration");
        return false;
    }
    const uint8_t *p = (const uint8_t *)cd;
    uint16_t total = cd->wTotalLength;
    bool in_msc = false;
    int8_t itf = -1;
    uint8_t alt = 0;
    for (uint16_t off = 0; off + 2 <= total && p[off] >= 2; off += p[off]) {
        const uint8_t *d = &p[off];
        if (d[1] == 0x04) {   // interface
            in_msc = d[5] == 0x08;
            dlog("  interface %u alt %u: class=%02X/%02X/%02X endpoints=%u", d[2], d[3], d[5],
                 d[6], d[7], d[4]);
            if (in_msc && itf < 0) {
                itf = (int8_t)d[2];
                alt = d[3];
            }
        } else if (d[1] == 0x05 && in_msc) {   // endpoint
            uint16_t mps = (uint16_t)(d[4] | d[5] << 8) & 0x7FF;
            dlog("    endpoint %02X attr=%02X maxpacket=%u", d[2], d[3], mps);
            if ((d[3] & 3) == 2) {
                if (d[2] & 0x80) {
                    ep_in = d[2];
                    mps_in = mps ? mps : 64;
                } else {
                    ep_out = d[2];
                }
            }
        }
    }
    if (itf < 0 || !ep_in || !ep_out) {
        dlog("HOST: no MSC bulk IN/OUT pair found");
        return false;
    }
    msc_itf = (uint8_t)itf;
    e = usb_host_interface_claim(client, dev, msc_itf, alt);
    if (e != ESP_OK) {
        dlog("HOST: interface claim failed: %s", esp_err_to_name(e));
        return false;
    }
    itf_claimed = true;
    dlog("HOST: MSC bulk OUT=%02X IN=%02X (IN mps %u)", ep_out, ep_in, mps_in);
    return true;
}

static bool probe_inquiry(void) {
    static const uint8_t inquiry[6] = {0x12, 0, 0, 0, 36, 0};
    uint8_t data[36];
    uint32_t got = 0;
    if (!bot_cmd(inquiry, sizeof(inquiry), true, data, sizeof(data), &got) || got < 36) {
        dlog("INQUIRY failed (got %lu bytes)", (unsigned long)got);
        return false;
    }
    char vendor[9], product[17], rev[5];
    memcpy(vendor, &data[8], 8);
    vendor[8] = 0;
    memcpy(product, &data[16], 16);
    product[16] = 0;
    memcpy(rev, &data[32], 4);
    rev[4] = 0;
    dlog("INQUIRY OK: vendor=\"%s\" product=\"%s\" rev=\"%s\"", vendor, product, rev);
    return true;
}

static void get_max_lun(void) {
    uint8_t lun = 0xFF;
    if (ctrl_sync(0xA1, 0xFE, 0, msc_itf, &lun, 1)) dlog("GET MAX LUN: %u", lun);
}

void usb_host_poll(void) {
    usb_host_client_handle_events(client, 1);
    uint64_t now = now_us();

    if (dev_gone) {
        dev_gone = false;
        dlog("HOST: device detached (%.1f ms after mount)", (now - mount_us) / 1000.0);
        unmount();
        jl_reset();
    }

    if (new_dev_pending) {
        new_dev_pending = false;
        mount_us = now;
        dlog("HOST: new device addr=%u (%.1f ms after host start)", new_dev_addr,
             (now - host_start_us) / 1000.0);
        if (dev) unmount();
        jl_reset();
        if (open_device(new_dev_addr)) {
            mounted = true;
            inquiry_tries = INQUIRY_TRIES;
            next_inquiry_us = mount_us + FIRST_CBW_DELAY_MS * 1000ull;
            dlog("HOST: first CBW in %d ms", FIRST_CBW_DELAY_MS);
        } else if (!mounted_is_v15 && dev) {
            usb_host_device_close(client, dev);
            dev = NULL;
        }
    }

    if (inquiry_tries > 0 && mounted && now >= next_inquiry_us) {
        if (inquiry_tries == INQUIRY_TRIES) get_max_lun();
        inquiry_tries--;
        dlog("INQUIRY attempt %d (%.1f ms after mount)", INQUIRY_TRIES - inquiry_tries,
             (now_us() - mount_us) / 1000.0);
        if (probe_inquiry()) {
            inquiry_tries = 0;
            uboot_ready = true;
            dlog("UBOOT READY: enumerated and answered INQUIRY.");
            // The ROM resets after ~4 s without a command. The loader is built
            // in, so start it now (RAM only); its 1 s keepalive then holds
            // UBOOT open until a client asks for something.
            if (jl_have_loader()) {
                dlog("JL: %s", jl_ensure_loader() ? "loader up, keepalive running"
                                                  : "loader upload FAILED");
            }
        } else if (!mounted) {
            // detached mid-attempt
        } else if (inquiry_tries == 0) {
            dlog("UBOOT: INQUIRY never accepted.");
        } else {
            next_inquiry_us = now_us() + INQUIRY_RETRY_MS * 1000ull;
        }
    }

    if (!mounted && now - last_status_us > ATTACH_STATUS_MS * 1000ull) {
        dlog("HOST: no device yet (%.1f s after host start)", (now - host_start_us) / 1e6);
        last_status_us = now;
    }
}
