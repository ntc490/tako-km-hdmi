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

typedef struct {
    int8_t  mode;          // MODE_*, or MODE_CUSTOM / MODE_UNKNOWN
    int8_t  out_in[2];     // input on out1 / out2, 0 = unknown
    uint8_t job;           // 0 none, 1 mode change, 2 relink
    int8_t  job_mode;      // MODE_* while job == 1
    uint8_t last_result;   // 0 none yet, 1 ok, 2 error
    bool    answering;     // the matrix replied to the last query
} matrix_status_t;

void matrix_status(matrix_status_t *st);

// Focus by screen: the host on the next screen to the left (dir -1) or right
// (+1) of `host`, in the desk's current layout. Screens, left to right: the
// ThinkPad's built-in screen, out1 (central), out2 (secondary). Screens showing
// the same host are skipped over. A host on no screen starts from the central
// one. Returns -1 at the edge or with nothing to move to.
int matrix_screen_neighbor(int host, int dir);

// LED feedback after a mode change or relink: true while a pattern is playing.
bool matrix_led(uint32_t now, bool *on);

// Implemented by reader.c: the KM side of a mode change.
void tako_mode_switch_host(int host);       // move keyboard and mouse
void tako_mode_leave(int host);             // host is on no display: leave the session
void tako_desk_changed(void);               // status changed: tell the apps
