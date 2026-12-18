// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// tako_host_proto.h — messages between the Sumi app and the Tako reader.
//
// Mirrored by sumi/src/sumi/proto.py: change both together and bump
// TAKO_HOST_PROTO_VERSION when the wire format changes.
//
// Path: Sumi <-> emulator vendor HID interface (64-byte reports) <-> reader.
//   app -> reader: OUT report -> emulator -> return line -> reader
//   reader -> app: bus TAKO_MSG_HOST frame -> emulator -> IN report -> app
// The emulator relays without looking inside, except for HM_ECHO (answered
// locally, for tools/hid_loopback.py). The reader knows which host a message
// came from by the return line it arrived on.
//
// Report layout: [type][seq][flags][len][payload: len <= 60]
//   seq   : chosen by the sender of a request, echoed in the reply
//   flags : reserved, 0
// On the bus/return line only the first 4 + len bytes travel; the emulator pads
// IN reports back to 64 with zeros. Multi-byte fields are little-endian.
#pragma once
#include <stdint.h>

#define TAKO_HOST_PROTO_VERSION  7   // 2: HF_TEXT_ASCII, type-out. 3: desk modes.
                                     // 4: keep-awake status. 5: lock time, sound.
                                     // 6: pedometer. 7: bootloader
#define HM_REPORT_LEN            64
#define HM_HDR_LEN               4
#define HM_MAX_PAYLOAD           (HM_REPORT_LEN - HM_HDR_LEN)   // 60

// ---- app -> reader ----------------------------------------------------------
enum {
    HM_HELLO       = 0x01,  // [proto][os 'L'/'M'/'W']; heartbeat every 2 s.
                            //   Reply: HELLO_ACK, then SLOT.
    HM_CLIP_BEGIN  = 0x10,  // [id u32][size u32][crc32 u32][format u8][text_len u32]
                            //   Starts an upload into the desk slot (replacing it).
    HM_CLIP_DATA   = 0x11,  // [offset u32][bytes...] upload chunk; offsets in order.
                            //   After the last byte: RESULT, and SLOT to every app.
    HM_CLIP_FETCH  = 0x12,  // [id u32] download the slot -> HM_SLOT_DATA chunks
    HM_CLIP_CLEAR  = 0x13,  // -> SLOT (empty) to every app
    HM_INJECT      = 0x14,  // [mods][key] type the paste chord. Accepted only from
                            //   the host the reader just sent PASTE_REQUEST to,
                            //   within a few seconds, and only paste chords:
                            //   Cmd/Ctrl/Ctrl+Shift+V, Ctrl+Y (Emacs), Shift+Insert.
    HM_GET_DESK    = 0x20,  // -> DESK
    HM_APPLY_MODE  = 0x21,  // [mode] 0 work, 1 thinkpad, 2 mac-mini -> RESULT (accepted
                            //   or busy) now; DESK to every app as it starts and ends
    HM_RELINK      = 0x22,  // re-link the central display; same replies as APPLY_MODE
    HM_GET_HOSTS   = 0x23,  // -> HOSTS
    HM_SET_AWAKE   = 0x24,  // [host][on] keep that host awake while not selected -> RESULT
    HM_SET_LOCK_TIME = 0x25,// [seconds u16] how long THIS computer takes to lock when idle
                            //   (read from its OS settings); forwarded to its emulator
    HM_SET_SOUND   = 0x26,  // [on] sound feedback on the reader -> RESULT
    HM_GET_STATS   = 0x27,  // pedometer totals -> STATS (two messages, 2 hosts each)
    HM_GET_HISTORY = 0x28,  // [from minute u32] per-minute counts -> HISTORY messages,
                            //   the last with HIST_DONE. A new request replaces the old.
    HM_BOOTLOADER  = 0x29,  // [target: emulator index, or HM_BOOT_READER] + TAKO_BOOT_MAGIC:
                            //   reboot that Pico into its USB bootloader for flashing.
                            //   RESULT (OK, or REFUSED for a bad target) first, then
                            //   the reboot ~0.4 s later.
    HM_ECHO        = 0x7F,  // answered by the emulator itself, unchanged
};

// ---- reader -> app ----------------------------------------------------------
enum {
    HM_HELLO_ACK     = 0x81,  // [proto][host index][n hosts]
    HM_CLIP_REQUEST  = 0x82,  // Hyper+C pressed on this host: read and upload
    HM_PASTE_REQUEST = 0x83,  // [id u32] Hyper+V on this host: fetch, set, INJECT
    HM_SLOT          = 0x84,  // [id u32][size u32][crc32 u32][format u8][text_len u32]
                              // [origin u8][age_s u32]  size 0 = empty
    HM_SLOT_DATA     = 0x85,  // [offset u32][bytes...] download chunk
    HM_RESULT        = 0x86,  // [request type][code] reply to the request with that seq
    HM_DESK          = 0x87,  // desk state, to every app whenever it changes:
                              // [mode i8: 0-2, -1 custom, -2 unknown][out1 input][out2 input]
                              // [job: 0 none, 1 mode, 2 relink][job mode i8][last result:
                              // 0 none, 1 ok, 2 error][matrix answering][active host]
    HM_HOSTS         = 0x88,  // keep-awake status, to every app whenever it changes:
                              // [live][n hosts] then per host HM_HOST_ENTRY bytes:
                              // [flags: TAKO_ST_* | HS_REPORTING | HS_SUMI][why TAKO_WHY_*]
                              // [keepalives u16][tap age s u16][leave in s u16][lock s u16]
                              // then [sound on] after the host entries
    HM_STATS         = 0x89,  // pedometer, counts only (never which keys):
                              // [boot id u32][minute now u32][uptime s u32][first host][n]
                              // then n x [keys u32][clicks u32][wheel u32][motion u32]
                              // (motion = sum of |dx|+|dy| in mouse counts)
    HM_HISTORY       = 0x8A,  // [boot id u32][flags: HIST_DONE][n] then n x
                              // [minute u32][host][keys u16][clicks u16]: only nonzero
                              // host-minutes, oldest first; the reader keeps 24 h
};
#define HM_BOOT_READER     0xFF
#define HM_STATS_PER_MSG   2
#define HM_HIST_ENTRY      9
#define HM_HIST_PER_MSG    6
enum { HIST_DONE = 0x01 };
#define HM_HOST_ENTRY  10
enum { HS_REPORTING = 0x40,   // the emulator's STATUS is fresh (else ignore the rest)
       HS_SUMI      = 0x80 }; // Sumi is running on that computer

// HM_RESULT codes
enum {
    HR_OK        = 0,
    HR_TOO_BIG   = 1,   // upload larger than TAKO_SLOT_MAX
    HR_BAD_DATA  = 2,   // offset gap, or CRC mismatch at the end
    HR_NO_SLOT   = 3,   // fetch: the slot is empty or holds a different id
    HR_REFUSED   = 4,   // INJECT without a pending paste, or not a paste chord
    HR_BUSY      = 5,   // a mode change or relink is already running
};

// Slot formats
enum {
    HF_TEXT_ZLIB  = 1,  // UTF-8 text, zlib-compressed by the app
    HF_TEXT_ASCII = 2,  // uncompressed ASCII: 0x20-0x7E, \n, \t (and \r, skipped),
                        // at most TAKO_TYPEOUT_MAX bytes. The app uses this whenever
                        // the text qualifies, so the reader can type it out on a
                        // host without Sumi (Hyper+V there).
};

#define TAKO_TYPEOUT_MAX     4096u           // longest clip the reader will type

#define TAKO_SLOT_MAX        (64u * 1024u)   // compressed bytes
#define HM_CHUNK             (HM_MAX_PAYLOAD - 4)   // data bytes per CLIP/SLOT_DATA = 56
#define HM_APP_TIMEOUT_MS    6000            // no HELLO this long -> app not running

static inline uint32_t hm_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void hm_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

// zlib's CRC-32 (poly 0xEDB88320), so Python's zlib.crc32 matches. Bitwise is
// fine: 64 KB is a few ms at 240 MHz, once per upload.
static inline uint32_t hm_crc32(uint32_t crc, const uint8_t *d, uint32_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *d++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
