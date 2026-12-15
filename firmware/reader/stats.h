// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// stats.h — the keyboard pedometer (docs/plan-next.md §2).
//
// Counts only, never which keys: per host, key presses, mouse clicks, wheel
// ticks and motion, since boot, plus a per-minute ring of key presses and
// clicks for the last 24 h. The reader has no clock: everything is in minutes
// since boot, tagged with a random boot id; Sumi turns that into dates.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define STATS_HOSTS        4
#define STATS_RING_MIN     1440        // minutes of per-minute history (24 h)

typedef struct {
    uint32_t keys, clicks, wheel, motion;
} stats_totals_t;

void     stats_init(void);
void     stats_key_report(int host, const uint8_t *k, bool forwarded);  // every boot-kbd report
void     stats_mouse_report(int host, const uint8_t *m);                // every forwarded mouse report
uint32_t stats_boot_id(void);
uint32_t stats_minute(void);                                     // minutes since boot
const stats_totals_t *stats_totals(int host);

// History: the next minute >= *from (within the ring) with any count for any
// host. Returns false when there is none. Fills keys / clicks per host.
bool     stats_next_minute(uint32_t *from, uint16_t keys[STATS_HOSTS], uint16_t clicks[STATS_HOSTS]);
