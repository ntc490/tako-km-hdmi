// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// dp.h — DP, a small protocol for desk gadgets: the generic part (spec.md).
//
//   [feature][command][seq][flags][len][payload: len bytes]
//
// Device-specific payloads live with the device (Tako: tako_host_proto.h).
#pragma once
#include <stdint.h>

#define DP_PROTO_VERSION   1
#define DP_HDR_LEN         5

// Header offsets
enum { DP_FEATURE = 0, DP_COMMAND = 1, DP_SEQ = 2, DP_FLAGS = 3, DP_LEN = 4 };

// Flags
enum {
    DP_F_REPLY = 0x01,   // a reply to the request with this seq
    DP_F_ERROR = 0x02,   // with REPLY: failed, payload = [DP_E_*]
    DP_F_MORE  = 0x04,   // another reply to the same request follows
    DP_F_EVENT = 0x08,   // sent unasked
};

// Error codes
enum {
    DP_E_UNKNOWN_FEATURE = 1,
    DP_E_UNKNOWN_COMMAND = 2,
    DP_E_BAD_ARGS        = 3,
    DP_E_BUSY            = 4,
    DP_E_REFUSED         = 5,
    DP_E_TOO_BIG         = 6,
    DP_E_BAD_DATA        = 7,
    DP_E_NOT_FOUND       = 8,
};

// Feature registry (spec.md)
enum {
    DP_FEAT_CORE      = 0x00,
    DP_FEAT_DIAG      = 0x01,
    DP_FEAT_PEDOMETER = 0x02,
    DP_FEAT_HID       = 0x03,
    DP_FEAT_DISPLAY   = 0x04,
    DP_FEAT_AWAKE     = 0x05,
    DP_FEAT_CLIP      = 0x06,
    DP_FEAT_SOUND     = 0x07,
    DP_FEAT_TAKO      = 0x08,
    DP_FEAT_FWUPDATE  = 0x09,   // reserved
    DP_FEAT_PRESENCE  = 0x0A,   // reserved
};

// Core commands
enum {
    DP_CORE_HELLO      = 0x01,  // [proto][host OS] -> [proto][report size][fw maj][min][patch]
                                //   [fw build u32][n features] + n x [feature][version]
    DP_CORE_PING       = 0x02,  // any bytes -> the same bytes
    DP_CORE_BOOTLOADER = 0x03,  // [target]["BOOT"] -> OK, then reboot
    DP_CORE_INFO       = 0x04,  // -> [device name]
};
#define DP_BOOT_SELF   0xFF
#define DP_BOOT_MAGIC  "BOOT"

static inline void dp_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void dp_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline uint16_t dp_get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t dp_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
