// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// matrix.h — HDMI matrix control and desk modes (see docs/plan-hdmi-modes.md).
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { MODE_WORK, MODE_THINKPAD, MODE_MINI, MODE_COUNT, MODE_CUSTOM = -1, MODE_UNKNOWN = -2 };

void matrix_init(void);                     // UART0 on GP12/GP13; queries the matrix
void matrix_task(uint32_t now);             // call every app-loop pass
bool matrix_apply_mode(int mode);           // false if a job is already running
bool matrix_relink(void);                   // re-link the central display (out1)
int  matrix_current_mode(void);             // from the last known routing
const char *matrix_mode_name(int mode);

// LED feedback after a mode change or relink: true while a pattern is playing.
bool matrix_led(uint32_t now, bool *on);

// Implemented by reader.c: the KM side of a mode change.
void tako_mode_switch_host(int host);       // move keyboard and mouse
void tako_mode_leave(int host);             // host is on no display: leave the session
