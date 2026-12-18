// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// sound.c — audio feedback on a passive piezo buzzer.
//
// Wiring: GP16 -> ~100 ohm -> piezo -> GND (docs/pinout.md). PWM makes the tone,
// so nothing here blocks: a pattern is a short list of (Hz, ms) notes stepped
// from the app loop, like the LED patterns. A new sound replaces the one playing
// (a desk mode's "done" wins over the host-switch blip it causes).
// Volume is the PWM duty cycle: 50% is loudest for a piezo; the default is
// quieter. Without a piezo fitted, this just toggles a free pin.

#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/clocks.h"
#include "sound.h"

#define SOUND_PIN     16
#define VOLUME_PCT    20           // duty cycle, 1..50
#define PWM_DIV       64           // 240 MHz / 64 = 3.75 MHz counter: 60 Hz..20 kHz fits 16 bits

typedef struct { uint16_t hz, ms; } note_t;   // hz = 0: rest

static const note_t P_NOPE[]      = { {220, 120} };
static const note_t P_AWAKE_ON[]  = { {880, 70}, {0, 20}, {1319, 90} };
static const note_t P_AWAKE_OFF[] = { {1319, 70}, {0, 20}, {880, 90} };
static const note_t P_TOGGLE[]    = { {1175, 70} };
static const note_t P_MODE_OK[]   = { {1047, 50}, {0, 15}, {1319, 50}, {0, 15}, {1568, 80} };
static const note_t P_MODE_FAIL[] = { {330, 150}, {0, 60}, {247, 250} };
static const note_t P_COPY_OK[]   = { {2637, 20} };
static const note_t P_COPY_FAIL[] = { {196, 150} };
static const note_t P_SOUND_ON[]  = { {1568, 60} };
// Low and short, well under the Morse pitch, so it never counts as a dot.
static const note_t P_PREFIX[]    = { {660, 15} };
static const note_t P_BOOT[]      = { {1568, 60}, {0, 15}, {1047, 60}, {0, 15}, {523, 120} };
// Host switch: the host number in Morse, one pitch, standard PARIS timing:
// dot = 1200 / WPM ms, dash = 3 dots, 1 dot between elements.
#define MORSE_WPM  20                    // 20 -> 60 ms dot; 25 -> 48 ms
// Already on that host: the same letter an octave lower.
#define MORSE_HZ   1319
#define HERE_HZ    (MORSE_HZ / 2)
#define DOT_MS     (1200 / MORSE_WPM)
#define DOT(f)     { f, DOT_MS }
#define DASH(f)    { f, 3 * DOT_MS }
#define GAP        { 0, DOT_MS }
#define E(f)       { DOT(f) }
#define I(f)       { DOT(f), GAP, DOT(f) }
#define S(f)       { DOT(f), GAP, DOT(f), GAP, DOT(f) }
#define A(f)       { DOT(f), GAP, DASH(f) }
static const note_t P_HOST1[] = E(MORSE_HZ), P_HERE1[] = E(HERE_HZ);   // E  .
static const note_t P_HOST2[] = I(MORSE_HZ), P_HERE2[] = I(HERE_HZ);   // I  ..
static const note_t P_HOST3[] = S(MORSE_HZ), P_HERE3[] = S(HERE_HZ);   // S  ...
static const note_t P_HOST4[] = A(MORSE_HZ), P_HERE4[] = A(HERE_HZ);   // A  .-

static const note_t *pat;
static uint8_t  pat_len, pat_idx;
static uint32_t note_end;
static bool     note_started;
static bool     enabled = true;
static uint     slice, chan;

static void tone(uint16_t hz) {
    if (!hz) { pwm_set_chan_level(slice, chan, 0); return; }
    uint32_t top = clock_get_hz(clk_sys) / PWM_DIV / hz;
    if (top < 2) top = 2;
    if (top > 65535) top = 65535;
    pwm_set_wrap(slice, (uint16_t)(top - 1));
    pwm_set_chan_level(slice, chan, (uint16_t)(top * VOLUME_PCT / 100));
}

void sound_init(void) {
    gpio_set_function(SOUND_PIN, GPIO_FUNC_PWM);
    slice = pwm_gpio_to_slice_num(SOUND_PIN);
    chan = pwm_gpio_to_channel(SOUND_PIN);
    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv_int(&c, PWM_DIV);
    pwm_init(slice, &c, true);
    tone(0);
}

void sound_play(int id, int arg) {
    if (!enabled && id != SND_SOUND_ON) return;
    const note_t *p = NULL;
    uint8_t n = 1;
#define PAT(x) do { p = x; n = sizeof x / sizeof *x; } while (0)
    switch (id) {
    case SND_HOST:
        switch (arg) {
        case 1:  PAT(P_HOST2); break;
        case 2:  PAT(P_HOST3); break;
        case 3:  PAT(P_HOST4); break;
        default: PAT(P_HOST1); break;
        }
        break;
    case SND_HERE:
        switch (arg) {
        case 1:  PAT(P_HERE2); break;
        case 2:  PAT(P_HERE3); break;
        case 3:  PAT(P_HERE4); break;
        default: PAT(P_HERE1); break;
        }
        break;
    case SND_NOPE:      PAT(P_NOPE);      break;
    case SND_AWAKE_ON:  PAT(P_AWAKE_ON);  break;
    case SND_AWAKE_OFF: PAT(P_AWAKE_OFF); break;
    case SND_TOGGLE:    PAT(P_TOGGLE);    break;
    case SND_MODE_OK:   PAT(P_MODE_OK);   break;
    case SND_MODE_FAIL: PAT(P_MODE_FAIL); break;
    case SND_COPY_OK:   PAT(P_COPY_OK);   break;
    case SND_COPY_FAIL: PAT(P_COPY_FAIL); break;
    case SND_SOUND_ON:  PAT(P_SOUND_ON);  break;
    case SND_PREFIX:    PAT(P_PREFIX);    break;
    case SND_BOOT:      PAT(P_BOOT);      break;
    default: return;
    }
#undef PAT
    pat = p;
    pat_len = n;
    pat_idx = 0;
    note_started = false;
}

void sound_task(uint32_t now) {
    if (!pat) return;
    if (!note_started) {
        tone(pat[pat_idx].hz);
        note_end = now + pat[pat_idx].ms;
        note_started = true;
        return;
    }
    if ((int32_t)(now - note_end) < 0) return;
    note_started = false;
    if (++pat_idx >= pat_len) { pat = NULL; tone(0); }
}

bool sound_enabled(void) { return enabled; }

void sound_set(bool on) {
    if (on == enabled) return;
    enabled = on;
    if (on) sound_play(SND_SOUND_ON, 0);
    else    { pat = NULL; tone(0); }
}
