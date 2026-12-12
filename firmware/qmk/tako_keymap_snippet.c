// SPDX-License-Identifier: GPL-2.0-or-later  (matches QMK)
// Copyright (c) 2026 Nathan Crapo
// tako_keymap_snippet.c — QMK integration for the Tako KM switch.
//
// Drop these pieces into your keyboard's keymap.c (merge with anything you
// already have). Two keys:
//   F24 = switch LEADER — press F24, then a digit 1..N to select that host.
//   F13 = presence HEARTBEAT — tapped periodically while you're present so the
//         Tako reader stays "live" even when you're reading (not typing).
//
// F13/F24 are standard HID keycodes (no rules.mk change, no EXTRAKEY), and are
// unbound by default in Windows/macOS/Linux — so they won't collide with apps.

#include QMK_KEYBOARD_H

#define TAKO_PRESENCE_KEY  KC_F13
#define TAKO_LEADER_KEY    KC_F24
#define TAKO_PRESENCE_MS   60000   // tap F13 this often while present
                                   // (keep it well under the reader's 5-min LIVE_TIMEOUT)

// 1) Put the leader key somewhere in your layout, e.g. on a function layer:
//        [_FN] = LAYOUT( ..., KC_F24, ... )
//    To switch: tap F24, then a normal number key 1..N. (The host digits are
//    just the number row — no special mapping needed.)

// 2) Presence: return true while a human is actually at the desk.
static bool tako_present(void) {
    // BEST — read your presence sensor (proximity / PIR / hand-detect):
    //     return gpio_read_pin(PRESENCE_PIN);     // older QMK: readPin(PRESENCE_PIN)
    //
    // FALLBACK (no sensor) — recent input activity. NOTE: this is largely
    // redundant with the reader's own activity detection and will NOT keep
    // things awake while you read without typing. A real sensor is what unlocks
    // the "stay awake while present-but-idle" behavior.
    return last_input_activity_elapsed() < TAKO_PRESENCE_MS;
}

// 3) Tap F13 on an interval while present. (If you already define
//    housekeeping_task_user, just fold this block into it.)
void housekeeping_task_user(void) {
    static uint32_t last_tap = 0;
    if (timer_elapsed32(last_tap) >= TAKO_PRESENCE_MS) {
        last_tap = timer_read32();
        if (tako_present()) {
            tap_code(TAKO_PRESENCE_KEY);   // inert F13 tap -> reader stays "live"
        }
    }
}
