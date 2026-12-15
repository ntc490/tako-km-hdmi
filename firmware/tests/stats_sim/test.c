// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// test.c — checks reader/stats.c (the pedometer) on the PC.
//
//   cc -std=c11 -Wall -I stub -I ../../reader -o test test.c ../../reader/stats.c \&\& ./test

#include <stdio.h>
#include <assert.h>
#include "stats.h"
uint32_t sim_ms;
static void key(int h, uint8_t mods, uint8_t a, uint8_t b, bool fwd) { uint8_t k[8] = { mods, 0, a, b }; stats_key_report(h, k, fwd); }
int main(void) {
    stats_init();
    key(0, 0, 4, 0, true);          // a down: 1
    key(0, 0, 4, 5, true);          // b down while a held: 1
    key(0, 0, 0, 5, true);          // a up: 0
    key(0, 0, 0, 0, true);
    key(0, 0x02, 0, 0, true);       // shift alone: 0
    key(0, 0x0F, 0x0B, 0, false);   // Hyper+H swallowed: 0
    key(0, 0x0F, 0, 0, false);
    key(0, 0, 1, 1, true);          // rollover error codes: 0
    key(0, 0, 0, 0, true);
    assert(stats_totals(0)->keys == 2);
    uint8_t m1[5] = { 1, 5, (uint8_t)-3, 1, 0 }, m2[5] = { 1, 0, 0, 0, 0 }, m3[5] = { 0 };
    sim_ms = 61000;                 // minute 1
    stats_mouse_report(2, m1); stats_mouse_report(2, m2); stats_mouse_report(2, m3); stats_mouse_report(2, m1);
    assert(stats_totals(2)->clicks == 2 && stats_totals(2)->motion == 16 && stats_totals(2)->wheel == 2);
    sim_ms = 5 * 60000;             // minute 5, host 1 types
    key(1, 0, 7, 0, true); key(1, 0, 0, 0, true);
    uint16_t k[4], c[4]; uint32_t m = 0;
    assert(stats_next_minute(&m, k, c) && m == 0 && k[0] == 2);
    m++; assert(stats_next_minute(&m, k, c) && m == 1 && c[2] == 2 && k[0] == 0);
    m++; assert(stats_next_minute(&m, k, c) && m == 5 && k[1] == 1);
    m++; assert(!stats_next_minute(&m, k, c));
    sim_ms = (5 + 1440) * 60000u;   // a day later: minutes 0..5 have aged out
    m = 0; assert(!stats_next_minute(&m, k, c));
    key(0, 0, 9, 0, true);          // same ring slot as minute 5: reused, not added to
    m = 0; assert(stats_next_minute(&m, k, c) && m == 1445 && k[0] == 1 && k[1] == 0);
    puts("stats ok");
}
