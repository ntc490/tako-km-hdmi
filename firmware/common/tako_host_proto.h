// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// tako_host_proto.h — Tako's side of DP: messages between Sumi and the reader.
//
// The framing, flags, error codes and core commands are generic: see
// protocol/spec.md and protocol/dp.h. This file has Tako's features and their
// payloads. Mirrored by sumi/src/sumi/proto.py: change both together.
//
// Path: Sumi <-> emulator vendor HID interface (64-byte reports) <-> reader.
//   app -> reader: OUT report -> emulator -> return line -> reader
//   reader -> app: bus TAKO_MSG_HOST frame -> emulator -> IN report -> app
// The emulator relays without looking inside, except core PING (answered
// locally, for tools/hid_loopback.py). The reader knows which host a message
// came from by the return line it arrived on.
//
// On the bus/return line only the first DP_HDR_LEN + len bytes travel; the
// emulator pads IN reports back to 64 with zeros.
#pragma once
#include <stdint.h>
#include "dp.h"

#define HM_REPORT_LEN            64
#define HM_MAX_PAYLOAD           (HM_REPORT_LEN - DP_HDR_LEN)   // 59

// Feature versions, announced in HELLO
#define TAKO_FEATURES { DP_FEAT_DIAG, 1, DP_FEAT_PEDOMETER, 1, DP_FEAT_HID, 1, \
                        DP_FEAT_DISPLAY, 1, DP_FEAT_AWAKE, 1, DP_FEAT_CLIP, 1, \
                        DP_FEAT_SOUND, 1, DP_FEAT_TAKO, 1 }

// ---- diagnostics (DP_FEAT_DIAG) -----------------------------------------------
enum { DP_DIAG_COUNTERS = 0x01 };   // -> replies of up to DIAG_PER_MSG x [source][id][value u32]
#define DIAG_SRC_READER  0xFF       // else the emulator index
#define DIAG_ENTRY       6
#define DIAG_PER_MSG     9
enum {                              // counter ids
    DIAG_UPTIME_S      = 1,         // reader: seconds since boot
    DIAG_EVT_DROPS     = 2,         // reader: USB events lost between the cores (queue full)
    DIAG_FAILED_POLLS  = 3,         // reader: HID transfers that failed (were "empty reports")
    DIAG_KBD_REPORTS   = 4,         // reader: keyboard reports received
    DIAG_MOUSE_REPORTS = 5,         // reader: mouse reports received
    DIAG_RET_BAD       = 6,         // reader: bad frames on that emulator's return line
    DIAG_BUS_CRC_ERR   = 16,        // emulator: bus frames with a bad CRC
    DIAG_BUS_FRAMES    = 17,        // emulator: good bus frames
    DIAG_INPUT_GAPS    = 18,        // emulator: keyboard/mouse frames missing (seq gaps)
    DIAG_HID_DROPS     = 19,        // emulator: reports it couldn't pass to the computer
};

// ---- pedometer (DP_FEAT_PEDOMETER) -------------------------------------------------
enum {
    DP_PED_STATS   = 0x01,  // -> two replies: [boot id u32][minute now u32][uptime s u32]
                            //   [first host][n] then n x [keys u32][clicks u32][wheel u32]
                            //   [motion u32] (motion = sum of |dx|+|dy| in mouse counts)
    DP_PED_HISTORY = 0x02,  // [from minute u32] -> replies (MORE) of [boot id u32]
                            //   [flags: HIST_DONE][n] then n x [minute u32][host][keys u16]
                            //   [clicks u16]: only nonzero host-minutes, oldest first; the
                            //   reader keeps 24 h. A new request replaces the old.
};
#define HM_STATS_PER_MSG   2
#define HM_HIST_ENTRY      9
#define HM_HIST_PER_MSG    5          // 6 + 5 x 9 = 51 <= HM_MAX_PAYLOAD
enum { HIST_DONE = 0x01 };

// ---- HID devices (DP_FEAT_HID) ------------------------------------------------------
enum { DP_HID_LIST = 0x01 };        // -> replies of up to HID_PER_MSG x HID_ENTRY bytes:
                                    // [dev][itf][vid u16][pid u16][kind][itf protocol]
                                    // [report id 0/1][reports u32][failed polls u32]
#define HID_ENTRY    17
#define HID_PER_MSG  3

// ---- display switch (DP_FEAT_DISPLAY) -----------------------------------------------
enum {
    DP_DISPLAY_GET   = 0x01,  // -> desk state; also an event to every app on any change:
                              // [mode i8: 0-2, -1 custom, -2 unknown][out1 input][out2 input]
                              // [job: 0 none, 1 mode, 2 relink][job mode i8][last result:
                              // 0 none, 1 ok, 2 error][matrix answering][active host]
    DP_DISPLAY_MODE  = 0x02,  // [mode] 0 work, 1 thinkpad, 2 mac-mini -> OK or BUSY now;
                              //   GET events as it starts and ends
    DP_DISPLAY_RELINK = 0x03, // re-link the central display; same replies as MODE
};

// ---- keep-awake (DP_FEAT_AWAKE) -------------------------------------------------------
enum {
    DP_AWAKE_GET  = 0x01,     // -> keep-awake status; also an event on any change:
                              // [live][n hosts] then per host HM_HOST_ENTRY bytes:
                              // [flags: TAKO_ST_* | HS_REPORTING | HS_SUMI][why TAKO_WHY_*]
                              // [keepalives u16][tap age s u16][leave in s u16][lock s u16]
                              // then [sound on] after the host entries
    DP_AWAKE_SET  = 0x02,     // [host][on] keep that host awake while not selected
    DP_AWAKE_LOCK_TIME = 0x03,// [seconds u16] how long THIS computer takes to lock when
                              //   idle (read from its OS settings); for its emulator
};
#define HM_HOST_ENTRY  10
enum { HS_REPORTING = 0x40,   // the emulator's STATUS is fresh (else ignore the rest)
       HS_SUMI      = 0x80 }; // Sumi is running on that computer

// ---- clipboard slot (DP_FEAT_CLIP) -------------------------------------------------------
enum {
    DP_CLIP_GET    = 0x01,  // -> [id u32][size u32][crc32 u32][format u8][text_len u32]
                            //   [origin u8][age_s u32], size 0 = empty. Also an event to
                            //   every app whenever the slot changes.
    DP_CLIP_BEGIN  = 0x02,  // [id u32][size u32][crc32 u32][format u8][text_len u32]
                            //   start an upload into the slot (replacing it). One reply,
                            //   after the last DATA: OK, TOO_BIG or BAD_DATA.
    DP_CLIP_DATA   = 0x03,  // [offset u32][bytes...] upload chunk, offsets in order. No reply.
    DP_CLIP_FETCH  = 0x04,  // [id u32] -> replies (MORE) of [offset u32][bytes];
                            //   NOT_FOUND if the slot is empty or holds another id
    DP_CLIP_CLEAR  = 0x05,  // -> OK, and a GET event (empty) to every app
    DP_CLIP_INJECT = 0x06,  // [mods][key] type the paste chord. Accepted only from the
                            //   host the reader just sent PASTE to, within a few seconds,
                            //   and only paste chords: Cmd/Ctrl/Ctrl+Shift+V, Ctrl+Y
                            //   (Emacs), Shift+Insert. Else REFUSED.
    DP_CLIP_COPY   = 0x10,  // event: Hyper+C on this host: read and upload
    DP_CLIP_PASTE  = 0x11,  // event [id u32]: Hyper+V on this host: fetch, set, INJECT
};

// ---- sound (DP_FEAT_SOUND) -----------------------------------------------------------------
enum { DP_SOUND_SET = 0x01 };   // [on] the reader's sound feedback

// ---- Tako hosts (DP_FEAT_TAKO) -------------------------------------------------------------
enum {
    DP_TAKO_WHOAMI    = 0x01,   // -> [host index][n hosts]
    DP_TAKO_EMULATORS = 0x02,   // -> [n] then n x EMU_ENTRY bytes: [present][fw major][minor]
                                //   [patch][fw build u32][Sumi's OS or 0][flags: EMU_*]
};
#define EMU_ENTRY      10
enum { EMU_ACTIVE = 0x01,       // its computer is on, awake and has enumerated it
       EMU_SUMI   = 0x02 };     // Sumi runs there

#define HM_BOOT_READER     DP_BOOT_SELF   // core BOOTLOADER target for the reader; else an emulator index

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
#define HM_CHUNK             (HM_MAX_PAYLOAD - 4)   // data bytes per CLIP DATA / FETCH reply = 55
#define HM_APP_TIMEOUT_MS    6000            // no HELLO this long -> app not running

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
