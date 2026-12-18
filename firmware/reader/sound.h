// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// sound.h — audio feedback on a passive piezo (docs/plan-next.md §7).
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
    SND_HOST,          // host switch: the host number in Morse, E I S A (arg = host index)
    SND_HERE,          // already on that host: its Morse an octave lower (arg = host index)
    SND_NOPE,          // edge (h / l), unknown or cancelled command: a low buzz
    SND_AWAKE_ON,      // keep-awake on: rising two notes
    SND_AWAKE_OFF,     // keep-awake off: falling two notes
    SND_TOGGLE,        // keep-awake toggled, new state unknown: one mid blip
    SND_MODE_OK,       // desk mode or relink done: three quick rising notes
    SND_MODE_FAIL,     // desk mode or relink failed: two low notes
    SND_COPY_OK,       // Hyper+C stored: a tick
    SND_COPY_FAIL,     // Hyper+C failed: a buzz
    SND_SOUND_ON,      // sound just turned on
    SND_PREFIX,        // Hyper+H pressed, waiting for a command: a short low tick
    SND_BOOT,          // a Pico is going into its bootloader: three falling notes
};

void sound_init(void);                 // PWM on SOUND_PIN, silent
void sound_task(uint32_t now);         // steps the current pattern
void sound_play(int id, int arg);      // replaces whatever is playing
bool sound_enabled(void);
void sound_set(bool on);               // RAM only: back on after a reader power cycle
