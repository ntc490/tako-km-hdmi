// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// stats.c — the keyboard pedometer: counts only, never key identity.

#include <string.h>
#include "pico/stdlib.h"
#include "pico/rand.h"
#include "stats.h"

static uint32_t       boot_id;
static stats_totals_t totals[STATS_HOSTS];

// Per-minute ring: slot = minute % STATS_RING_MIN. ring_minute[slot] says which
// minute the slot holds, so stale slots (a quiet stretch) read as empty.
typedef struct { uint16_t keys[STATS_HOSTS], clicks[STATS_HOSTS]; } minute_t;
static minute_t ring[STATS_RING_MIN];
static uint32_t ring_minute[STATS_RING_MIN];

static uint8_t prev_keys[6];               // last keyboard report's keys (any host)
static uint8_t prev_buttons;

uint32_t stats_minute(void) { return to_ms_since_boot(get_absolute_time()) / 60000u; }
uint32_t stats_boot_id(void) { return boot_id; }
const stats_totals_t *stats_totals(int host) { return &totals[host]; }

void stats_init(void) {
    boot_id = get_rand_32();
    if (!boot_id) boot_id = 1;
    for (int i = 0; i < STATS_RING_MIN; i++) ring_minute[i] = UINT32_MAX;
}

static minute_t *this_minute(void) {
    uint32_t m = stats_minute();
    uint32_t slot = m % STATS_RING_MIN;
    if (ring_minute[slot] != m) {               // first count this minute: reuse the slot
        memset(&ring[slot], 0, sizeof ring[slot]);
        ring_minute[slot] = m;
    }
    return &ring[slot];
}

static void sat_add16(uint16_t *v, uint32_t n) { *v = (uint16_t)((*v + n > 0xFFFF) ? 0xFFFF : *v + n); }

// A key press = a keycode in this report that wasn't in the last one. Reports
// the hotkey logic swallowed (Hyper+H ..., Hyper+C/V) update the "last" state
// but aren't counted, and modifiers alone never count.
void stats_key_report(int host, const uint8_t *k, bool forwarded) {
    uint32_t n = 0;
    for (int i = 2; i < 8; i++) {
        if (!k[i] || k[i] <= 3) continue;       // none / rollover error codes
        bool was = false;
        for (int j = 0; j < 6; j++) if (prev_keys[j] == k[i]) was = true;
        if (!was) n++;
    }
    memcpy(prev_keys, &k[2], 6);
    if (!forwarded || !n || host < 0 || host >= STATS_HOSTS) return;
    totals[host].keys += n;
    sat_add16(&this_minute()->keys[host], n);
}

static uint32_t abs8(uint8_t v) { int8_t s = (int8_t)v; return (uint32_t)(s < 0 ? -s : s); }

void stats_mouse_report(int host, const uint8_t *m) {   // [buttons][dx][dy][wheel][pan]
    uint8_t down = m[0] & ~prev_buttons;
    prev_buttons = m[0];
    if (host < 0 || host >= STATS_HOSTS) return;
    uint32_t clicks = (uint32_t)__builtin_popcount(down);
    totals[host].clicks += clicks;
    totals[host].wheel  += abs8(m[3]) + abs8(m[4]);
    totals[host].motion += abs8(m[1]) + abs8(m[2]);
    if (clicks) sat_add16(&this_minute()->clicks[host], clicks);
}

bool stats_next_minute(uint32_t *from, uint16_t keys[STATS_HOSTS], uint16_t clicks[STATS_HOSTS]) {
    uint32_t now = stats_minute();
    uint32_t oldest = now >= STATS_RING_MIN - 1 ? now - (STATS_RING_MIN - 1) : 0;
    for (uint32_t m = *from < oldest ? oldest : *from; m <= now; m++) {
        uint32_t slot = m % STATS_RING_MIN;
        if (ring_minute[slot] != m) continue;
        const minute_t *e = &ring[slot];
        bool any = false;
        for (int h = 0; h < STATS_HOSTS; h++) {
            keys[h] = e->keys[h];
            clicks[h] = e->clicks[h];
            if (keys[h] || clicks[h]) any = true;
        }
        if (any) { *from = m; return true; }
    }
    return false;
}
