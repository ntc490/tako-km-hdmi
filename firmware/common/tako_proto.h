// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// tako_proto.h — Tako inter-Pico bus frame (shared by reader + emulators)
//
// Single-wire UART, reader TX -> all emulator RX. One writer (the reader), so no
// contention. Frame is self-synchronising on the START byte and CRC-checked so an
// emulator can recover from a mid-stream power-up or a dropped byte.
//
//   [START=0xAA] [addr] [type] [len] [payload...len] [crc8]
//     addr : 0..N-1 = emulator index (unicast)   0xFF = broadcast
//     type : see enum below
//     crc8 : over addr,type,len,payload  (poly 0x07)
#pragma once
#include <stdint.h>

#define TAKO_START          0xAAu
#define TAKO_ADDR_BROADCAST 0xFFu
#define TAKO_MAX_PAYLOAD    64      // HID reports are <= 8; HOST frames carry up to 64

enum {
    TAKO_MSG_KBD   = 0x01,   // payload = boot keyboard report, 8 bytes (see TAKO_KBD_LEN),
                             // then [seq]: counts KBD+MOUSE frames to this emulator, so it
                             // can count the ones it missed (DIAG_INPUT_GAPS)
    TAKO_MSG_MOUSE = 0x02,   // payload = canonical mouse report (see TAKO_MOUSE_LEN), then [seq]
    TAKO_MSG_TICK  = 0x10,   // payload = [active_host_index, live] — heartbeat + who's selected;
                             // live=0: user idle, stop keep-awakes (1-byte form = live)
    TAKO_MSG_WAKE  = 0x11,   // unicast — whether this host is kept awake while not
                             // selected (RAM only). No payload: toggle (Hyper+H w).
                             // [on]: set it (Sumi's checkbox).
    TAKO_MSG_LEAVE = 0x12,   // no payload, unicast — a desk mode left this host on no
                             // display: leave the keep-awake session
    TAKO_MSG_BOOT  = 0x14,   // unicast, [TAKO_BOOT_MAGIC 4 bytes]: reboot into the USB
                             // bootloader (from Sumi, for flashing). The emulator's
                             // drive appears on the computer it's plugged into.
    TAKO_MSG_PING  = 0x20,   // unicast, payload <= TAKO_PING_MAX: link test. The emulator
                             // answers with a PONG on its return line.
    TAKO_MSG_HOST  = 0x30,   // a Sumi message (DP, tako_host_proto.h), first 5+len bytes
                             // of the 64-byte report. Reader -> emulator: unicast, or
                             // broadcast to every app. Emulator -> reader: on the
                             // return line, addr = the emulator's own address.
    TAKO_MSG_LOCK_TIME = 0x13, // unicast, [seconds u16 LE]: how long this computer takes
                             // to lock when idle (from its Sumi). RAM only.
    TAKO_MSG_STATUS = 0x22,  // emulator -> reader on the RETURN line: keep-awake status,
                             // sent on any change and every TAKO_STATUS_PERIOD_MS.
                             // Payload: see tako_status_t below.
    TAKO_MSG_PONG  = 0x21,   // emulator -> reader on the RETURN line (same frame format,
                             // addr = the emulator's own strap address). Payload = the ping
                             // payload, then [crc_err lo, hi][frames_ok lo, hi]: the
                             // emulator's bus RX counters (u16, wrapping).
};

#define TAKO_BOOT_MAGIC     "BOOT"   // so no corrupted frame can do it

// Return line (emulator GP0, UART0 TX, same baud as the bus): one wire per
// emulator to the reader, so no contention. Same frame format as the bus.
#define TAKO_PING_MAX       12

// STATUS payload (little-endian; 33 bytes, 10 from emulators before 0.8.0).
#define TAKO_STATUS_PERIOD_MS 10000
enum {
    TAKO_ST_IN_SESSION = 0x01,   // being kept awake while not selected
    TAKO_ST_MOUNTED    = 0x02,   // the computer has enumerated us (on, plugged in)
    TAKO_ST_SUSPENDED  = 0x04,   // the computer is asleep
    TAKO_ST_SELECTED   = 0x08,   // latest tick says this host is selected
    TAKO_ST_LIVE       = 0x10,   // latest tick says live, and it's recent
    TAKO_ST_LOCK_SET   = 0x20,   // lock_s came from LOCK_TIME, not the default
};
#define TAKO_LOCK_MIN_S     60
#define TAKO_LOCK_MAX_S     7200
enum {                           // why the session last changed
    TAKO_WHY_NONE = 0,           // nothing yet since boot
    TAKO_WHY_TYPING,             // joined: JOIN_PRESSES real key presses
    TAKO_WHY_HOTKEY,             // Hyper+H w toggled it
    TAKO_WHY_SUMI,               // a Sumi checkbox set it
    TAKO_WHY_ASLEEP,             // left: the computer went to sleep
    TAKO_WHY_UNPLUGGED,          // left: the computer is off or unplugged
    TAKO_WHY_LOCK,               // left: nothing sent long enough that it's about to lock
    TAKO_WHY_NO_DISPLAY,         // left: a desk mode put it on no screen
};
typedef struct __attribute__((packed)) {
    uint8_t  flags;              // TAKO_ST_*
    uint8_t  why;                // TAKO_WHY_*
    uint16_t keepalives;         // taps sent since boot (wrapping)
    uint16_t tap_age_s;          // seconds since the last tap, 0xFFFF = none yet
    uint16_t leave_in_s;         // in session: seconds until it leaves on the lock model
    uint16_t lock_s;             // the lock time in use
    // Since 0.8.0 (an older emulator sends only the fields above):
    uint8_t  fw_major, fw_minor, fw_patch;
    uint32_t fw_build;           // low 32 bits of the git commit
    uint32_t bus_crc_err;        // bus frames with a bad CRC (DIAG_BUS_CRC_ERR)
    uint32_t bus_frames;         // good bus frames (DIAG_BUS_FRAMES)
    uint32_t input_gaps;         // KBD/MOUSE frames missed, from their seq (DIAG_INPUT_GAPS)
    uint32_t hid_drops;          // reports not passed on: queue full, host asleep (DIAG_HID_DROPS)
} tako_status_t;
#define TAKO_STATUS_V1_LEN  10   // the fields before fw_major

// Fixed payload layouts. The reader normalises whatever the real device sends
// into these before it hits the wire, so an emulator can replay a frame without
// knowing anything about the keyboard or trackball on the other end.
//
//   KBD   : [mods][reserved][k0..k5]              — USB boot keyboard, 8 bytes
//   MOUSE : [buttons][dx][dy][wheel][pan]         — USB boot mouse + wheel/pan
//
// Both are 8-bit and report-ID-free; the reader strips report IDs and requests
// boot protocol to guarantee it.
#define TAKO_KBD_LEN        8
#define TAKO_MOUSE_LEN      5

static inline uint8_t tako_crc8(const uint8_t *d, uint32_t n) {
    uint8_t c = 0;
    while (n--) {
        c ^= *d++;
        for (int i = 0; i < 8; i++)
            c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
    }
    return c;
}
