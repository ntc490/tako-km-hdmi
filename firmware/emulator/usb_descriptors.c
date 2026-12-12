// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// usb_descriptors.c — Tako emulator: composite HID (keyboard + mouse + vendor)
//
// The third interface is a vendor-page (0xFF00) HID interface with 64-byte IN
// and OUT reports: the link to the Sumi app on this computer. No driver needed
// on any OS (hidapi), and a vendor usage page shouldn't trigger macOS Input
// Monitoring, which covers keyboard and mouse usages.
#include <string.h>
#include "tusb.h"

// ---- HID report descriptors (no report IDs -> plain 8-byte kbd / 5-byte mouse)
static uint8_t const desc_hid_kbd[]   = { TUD_HID_REPORT_DESC_KEYBOARD() };
static uint8_t const desc_hid_mouse[] = { TUD_HID_REPORT_DESC_MOUSE() };
static uint8_t const desc_hid_vendor[] = { TUD_HID_REPORT_DESC_GENERIC_INOUT(64) };

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    switch (instance) {
    case 0:  return desc_hid_kbd;
    case 1:  return desc_hid_mouse;
    default: return desc_hid_vendor;
    }
}

// ---- Device descriptor -----------------------------------------------------
static tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0x00,
    .bDeviceSubClass    = 0x00,
    .bDeviceProtocol    = 0x00,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = 0xCAFE,      // placeholder VID
    .idProduct          = 0x7A10,      // "Tako"
    .bcdDevice          = 0x0101,      // 1.01: added the vendor interface
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01,
};
uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&desc_device; }

// ---- Configuration descriptor: 3 HID interfaces ----------------------------
enum { ITF_NUM_KBD, ITF_NUM_MOUSE, ITF_NUM_VENDOR, ITF_NUM_TOTAL };
#define EPNUM_KBD         0x81
#define EPNUM_MOUSE       0x82
#define EPNUM_VENDOR_OUT  0x03
#define EPNUM_VENDOR_IN   0x83
#define KM_EP_SIZE        16    // keyboard and mouse reports are tiny
#define CONFIG_TOTAL_LEN  (TUD_CONFIG_DESC_LEN + 2 * TUD_HID_DESC_LEN + TUD_HID_INOUT_DESC_LEN)

static uint8_t const desc_configuration[] = {
    // config: 1 config, ITF_NUM_TOTAL interfaces, self-powered off, remote-wakeup on, 100 mA
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN,
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    // keyboard interface, boot protocol keyboard, 8-byte EP, 5 ms poll
    TUD_HID_DESCRIPTOR(ITF_NUM_KBD, 0, HID_ITF_PROTOCOL_KEYBOARD,
                       sizeof(desc_hid_kbd), EPNUM_KBD, KM_EP_SIZE, 1),
    // mouse interface, boot protocol mouse, 8-byte EP, 5 ms poll
    TUD_HID_DESCRIPTOR(ITF_NUM_MOUSE, 0, HID_ITF_PROTOCOL_MOUSE,
                       sizeof(desc_hid_mouse), EPNUM_MOUSE, KM_EP_SIZE, 1),
    // vendor interface (Sumi link): 64-byte interrupt IN + OUT, 1 ms poll
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_VENDOR, 4, HID_ITF_PROTOCOL_NONE,
                             sizeof(desc_hid_vendor), EPNUM_VENDOR_OUT, EPNUM_VENDOR_IN,
                             64, 1),
};
uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_configuration;
}

// ---- String descriptors ----------------------------------------------------
static char const *string_desc_arr[] = {
    (const char[]){0x09, 0x04},   // 0: language = English (US)
    "Tako",                        // 1: manufacturer
    "Tako KM Emulator",            // 2: product
    "TAKO-EMU",                    // 3: serial
    "Tako Host Link",              // 4: vendor interface
};
static uint16_t _desc_str[32];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    uint8_t chr_count;
    if (index == 0) {
        memcpy(&_desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) return NULL;
        const char *str = string_desc_arr[index];
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 31) chr_count = 31;
        for (uint8_t i = 0; i < chr_count; i++) _desc_str[1 + i] = str[i];
    }
    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return _desc_str;
}
