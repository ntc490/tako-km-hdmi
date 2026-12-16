// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// matrix.c — HDMI matrix control and desk modes.
//
// The matrix (Binary B-660-MTRX-4X2 / MX0402) speaks CRLF text at 115200 8N1 on
// UART0 (GP12 TX, GP13 RX) through a MAX3232. Everything here is non-blocking:
// a job is a list of steps (query, set, delay) run from matrix_task(), and
// replies arrive through an RX interrupt, so keyboard forwarding never waits on
// the matrix. Behaviour, all measured (docs/plan-hdmi-modes.md):
//   - EDID per input: preset 2 = copy out1's monitor, 3 = copy out2's.
//   - Never send a no-op: an unchanged SET SW still re-links that output.
//   - Send a mode as one quick burst: the matrix merges it into one re-link.
//   - Swaps go direct (one input briefly on both outputs, inside the burst).
//     Never park on the spare input: a quick spare-and-back wedged the MacBook.
//   - Never LEAVE one input on both outputs.
//   - An echo can take over 300 ms: wait up to 2 s.
// The matrix is the source of truth (its front panel and remote can change
// routing), so every job starts by reading the current state.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "matrix.h"

#if TAKO_DEBUG
#define LOG(...)   printf(__VA_ARGS__)
#else
#define LOG(...)   ((void)0)
#endif

#define MX_UART        uart0
#define MX_TX_PIN      12
#define MX_RX_PIN      13
#define MX_BAUD        115200

#define N_IN           4
#define N_OUT          2
#define SPARE_IN       4
#define ECHO_MS        2000       // longest wait for a command's echo
#define QUERY_MS       1500       // longest wait for a query's first line
#define QUIET_MS       300        // a query is over after this long without a line
#define RELINK_PARK_MS 6000       // slow park: a quick one wedges the MacBook
#define PROBE_MS       5000       // not answering: ask again this often

// ---- the desk --------------------------------------------------------------
// Host N (emulator address N-1, Hyper+H N) is on matrix input N.
typedef struct { const char *name; uint8_t out_in[N_OUT]; uint8_t km_host; } desk_mode_t;
static const desk_mode_t modes[MODE_COUNT] = {
    [MODE_WORK]     = { "work",     { 1, 2 }, 0 },   // MacBook central, mini secondary
    [MODE_THINKPAD] = { "thinkpad", { 3, 2 }, 2 },   // ThinkPad central, mini secondary
    [MODE_MINI]     = { "mac-mini", { 2, 1 }, 1 },   // mini central, MacBook secondary
};
static const char edid_for_out[N_OUT] = { '2', '3' };   // preset that copies that monitor
// Hosts with their own screen stay in the keep-awake session off the matrix.
static const bool has_builtin[N_IN] = { false, false, true, false };   // in3 = ThinkPad

// ---- UART RX: interrupt into a ring, lines parsed in matrix_task -------------
#define RX_RING 512
static volatile char     rx_ring[RX_RING];
static volatile uint16_t rx_head;
static uint16_t          rx_tail;

static void mx_rx_isr(void) {
    while (uart_is_readable(MX_UART)) {
        char c = (char)uart_getc(MX_UART);
        uint16_t h = rx_head;
        if ((uint16_t)(h - rx_tail) < RX_RING) { rx_ring[h % RX_RING] = c; rx_head = h + 1; }
    }
}

static void mx_send(const char *cmd) {
    LOG("[mx] > %s\n", cmd);
    uart_puts(MX_UART, cmd);                // commands are short; the TX FIFO holds 32
    uart_puts(MX_UART, "\r\n");
}

// ---- state learned from the matrix ------------------------------------------
static int8_t route[N_OUT + 1];             // route[out] = input, 0 = unknown
static char   edid[N_IN + 1];               // edid[in] = preset char, 0 = unknown

int matrix_current_mode(void) {
    if (!route[1] || !route[2]) return MODE_UNKNOWN;
    for (int m = 0; m < MODE_COUNT; m++)
        if (route[1] == modes[m].out_in[0] && route[2] == modes[m].out_in[1]) return m;
    return MODE_CUSTOM;
}

const char *matrix_mode_name(int mode) {
    if (mode >= 0 && mode < MODE_COUNT) return modes[mode].name;
    return mode == MODE_CUSTOM ? "custom" : "unknown";
}

// ---- focus by screen ------------------------------------------------------------
int matrix_screen_neighbor(int host, int dir) {
    int screen[1 + N_OUT], n = 0;               // host index per screen, left to right
    for (int in = 1; in <= N_IN; in++)          // built-in screens first (just the ThinkPad)
        if (has_builtin[in - 1]) screen[n++] = in - 1;
    int central = n;
    for (int o = 1; o <= N_OUT; o++)            // host N is on input N; spare/unknown = -1
        screen[n++] = (route[o] >= 1 && route[o] < SPARE_IN) ? route[o] - 1 : -1;

    int from = -1;                              // the outermost screen showing host, in dir
    for (int i = 0; i < n; i++)
        if (screen[i] == host && (from < 0 || dir > 0)) from = i;
    if (from < 0) {                             // off screen: the central screen is "next"
        if (screen[central] >= 0) return screen[central];
        from = central;
    }
    for (int i = from + dir; i >= 0 && i < n; i += dir)
        if (screen[i] >= 0 && screen[i] != host) return screen[i];
    return -1;
}

// ---- jobs: a list of steps ----------------------------------------------------
enum { ST_QUERY_VER, ST_QUERY_MP, ST_QUERY_EDID, ST_PLAN_MODE, ST_PLAN_RELINK, ST_SET, ST_DELAY };
typedef struct { uint8_t kind; char cmd[24]; uint32_t ms; } step_t;

#define MAX_STEPS 16
static step_t   steps[MAX_STEPS];
static int      n_steps, cur = -1;          // cur < 0: no job
static bool     step_started, step_got_line;
static uint32_t step_deadline, step_last_line, job_t0;
static int      job_mode = -1;              // MODE_* for a mode job, -1 otherwise
static bool     job_is_boot;                // startup query or probe: silent, and a request preempts it
static int      retried = -1;               // step already retried in this job
static uint32_t next_probe;                 // when to ask a silent matrix again
static bool     down_logged;                // "not answering" logged once, not every probe
static uint8_t  last_result;                // 0 none, 1 ok, 2 error
static bool     answering;                  // last query got a reply
static uint8_t  relink_back;                // input to route back to out1

static void add_step(uint8_t kind, const char *cmd, uint32_t ms) {
    if (n_steps >= MAX_STEPS) return;
    step_t *s = &steps[n_steps++];
    s->kind = kind;
    s->ms = ms;
    snprintf(s->cmd, sizeof s->cmd, "%s", cmd ? cmd : "");
}

// Insert after the current step (planners add the commands they work out).
static void insert_step(int at, uint8_t kind, const char *cmd, uint32_t ms) {
    if (n_steps >= MAX_STEPS) return;
    memmove(&steps[at + 1], &steps[at], (size_t)(n_steps - at) * sizeof *steps);
    n_steps++;
    steps[at].kind = kind;
    steps[at].ms = ms;
    snprintf(steps[at].cmd, sizeof steps[at].cmd, "%s", cmd ? cmd : "");
}

// LED feedback: OK = three short flashes, error = two long ones.
static uint32_t led_t0;
static int      led_kind;                   // 0 none, 1 ok, 2 error

bool matrix_led(uint32_t now, bool *on) {
    if (!led_kind) return false;
    uint32_t t = now - led_t0;
    if (led_kind == 1) {                    // 150 on / 150 off x3
        if (t >= 900) { led_kind = 0; return false; }
        *on = (t % 300) < 150;
    } else {                                // 600 on / 300 off x2
        if (t >= 1800) { led_kind = 0; return false; }
        *on = (t % 900) < 600;
    }
    return true;
}

static void job_end(bool ok, const char *why, uint32_t now) {
    if (job_mode >= 0 || !job_is_boot) {
        led_kind = ok ? 1 : 2;
        led_t0 = now;
    }
    if (ok && job_mode >= 0) {
        // KM side: move the keyboard and mouse, and drop hosts that are now on
        // no display (unless they have their own screen) from the session.
        const desk_mode_t *m = &modes[job_mode];
        tako_mode_switch_host(m->km_host);
        for (int in = 1; in <= 3; in++) {   // inputs with an emulator (hosts 1-3)
            bool shown = m->out_in[0] == in || m->out_in[1] == in;
            if (!shown && !has_builtin[in - 1]) tako_mode_leave(in - 1);
        }
    }
    if (ok) LOG("[mx] %s done in %lu ms\n", job_mode >= 0 ? modes[job_mode].name :
                job_is_boot ? "startup" : "relink", (unsigned long)(now - job_t0));
    else if (!job_is_boot || !down_logged) LOG("[mx] FAILED: %s\n", why);
    if (ok) down_logged = false;
    else if (job_is_boot) down_logged = true;
    next_probe = now + PROBE_MS;
    if (!job_is_boot) last_result = ok ? 1 : 2;
    cur = -1;
    job_mode = -1;
    job_is_boot = false;
    tako_desk_changed();
}

static bool job_start(uint32_t now) {
    cur = 0;
    step_started = false;
    retried = -1;
    job_t0 = now;
    if (!job_is_boot) tako_desk_changed();
    return true;
}

// A startup query or probe gives way to a real request: nobody is waiting on
// it, and the request reads the same state first anyway.
static bool busy(void) {
    if (cur >= 0 && job_is_boot) {
        LOG("[mx] probe dropped for a request\n");
        cur = -1;
        job_is_boot = false;
    }
    return cur >= 0;
}

void matrix_status(matrix_status_t *st) {
    st->mode = (int8_t)matrix_current_mode();
    st->out_in[0] = route[1];
    st->out_in[1] = route[2];
    st->job = (cur < 0 || job_is_boot) ? 0 : (job_mode >= 0 ? 1 : 2);
    st->job_mode = (int8_t)job_mode;
    st->last_result = last_result;
    st->answering = answering;
}

bool matrix_apply_mode(int mode) {
    if (mode < 0 || mode >= MODE_COUNT) return false;
    if (busy()) { LOG("[mx] busy; %s ignored\n", modes[mode].name); return false; }
    n_steps = 0;
    add_step(ST_QUERY_MP, "GET MP all", 0);
    add_step(ST_QUERY_EDID, "GET EDID all", 0);
    add_step(ST_PLAN_MODE, NULL, 0);
    job_mode = mode;
    LOG("[mx] mode %s requested\n", modes[mode].name);
    return job_start(to_ms_since_boot(get_absolute_time()));
}

bool matrix_relink(void) {
    if (busy()) { LOG("[mx] busy; relink ignored\n"); return false; }
    n_steps = 0;
    add_step(ST_QUERY_MP, "GET MP all", 0);
    add_step(ST_PLAN_RELINK, NULL, 0);
    LOG("[mx] relink requested\n");
    return job_start(to_ms_since_boot(get_absolute_time()));
}

// Work out the burst for a mode from the state just read: EDID first, then
// routes, skipping anything already right (see the header comment).
static void plan_mode(int at) {
    const desk_mode_t *m = &modes[job_mode];
    char cmd[24];
    int pos = at;
    for (int o = 1; o <= N_OUT; o++) {
        int in = m->out_in[o - 1];
        if (edid[in] != edid_for_out[o - 1]) {
            snprintf(cmd, sizeof cmd, "SET EDID in%d %c", in, edid_for_out[o - 1]);
            insert_step(pos++, ST_SET, cmd, 0);
        }
    }
    int8_t r[N_OUT + 1] = { 0, route[1], route[2] };
    bool todo[N_OUT + 1] = { false, r[1] != m->out_in[0], r[2] != m->out_in[1] };
    for (int left = todo[1] + todo[2]; left > 0; left--) {
        int pick = 0;
        for (int o = 1; o <= N_OUT && !pick; o++) {          // new input not on the other output
            if (!todo[o]) continue;
            int other = (o == 1) ? 2 : 1;
            if (r[other] != m->out_in[o - 1]) pick = o;
        }
        if (!pick) pick = todo[1] ? 1 : 2;                   // a true swap: go direct
        snprintf(cmd, sizeof cmd, "SET SW in%d out%d", m->out_in[pick - 1], pick);
        insert_step(pos++, ST_SET, cmd, 0);
        r[pick] = (int8_t)m->out_in[pick - 1];
        todo[pick] = false;
    }
    if (pos == at) LOG("[mx] already routed for %s\n", m->name);
}

static void plan_relink(int at) {
    char cmd[24];
    relink_back = (uint8_t)route[1];
    if (!relink_back || relink_back == SPARE_IN) { LOG("[mx] relink: out1 has nothing to re-link\n"); return; }
    snprintf(cmd, sizeof cmd, "SET SW in%d out1", SPARE_IN);
    insert_step(at, ST_SET, cmd, 0);
    insert_step(at + 1, ST_DELAY, NULL, RELINK_PARK_MS);
    snprintf(cmd, sizeof cmd, "SET SW in%d out1", relink_back);
    insert_step(at + 2, ST_SET, cmd, 0);
}

// ---- reply parsing -------------------------------------------------------------
static void note_line(const char *line) {
    int in, out, n;
    char p;
    if (sscanf(line, "MP in%d out%d%n", &in, &out, &n) == 2 ||
        sscanf(line, "SW in%d out%d%n", &in, &out, &n) == 2) {      // routing (also unsolicited)
        if (in >= 1 && in <= N_IN && out >= 1 && out <= N_OUT) route[out] = (int8_t)in;
    } else if (sscanf(line, "EDID in%d %c", &in, &p) == 2) {
        if (in >= 1 && in <= N_IN) edid[in] = p;
    }
}

static void handle_line(const char *line, uint32_t now) {
    if (!*line) return;
    LOG("[mx] < %s\n", line);
    int8_t r1 = route[1], r2 = route[2];
    note_line(line);
    answering = true;
    if (cur < 0 && (route[1] != r1 || route[2] != r2)) tako_desk_changed();  // front panel, remote
    if (cur < 0 || !step_started) return;
    step_t *s = &steps[cur];
    step_got_line = true;
    step_last_line = now;
    if (s->kind == ST_SET && strcmp(line, s->cmd + 4) == 0) {        // echo = command minus "SET "
        cur++;
        step_started = false;
    }
}

static void poll_rx(uint32_t now) {
    static char line[64];
    static int  len;
    while (rx_tail != rx_head) {
        char c = rx_ring[rx_tail % RX_RING];
        rx_tail++;
        if (c == '\r') continue;
        if (c == '\n') {
            while (len && line[len - 1] == ' ') len--;
            line[len] = 0;
            handle_line(line, now);
            len = 0;
            continue;
        }
        if (len < (int)sizeof line - 1) line[len++] = c;
    }
}

// ---- the step runner -------------------------------------------------------------
// Ask again, once per step. The first command after the matrix powers up can
// land on junk in its input buffer; that line's CR/LF clears it, so the second
// try gets through.
static bool retry(uint32_t now) {
    (void)now;
    if (retried == cur) return false;
    LOG("[mx] no good answer to \"%s\"; asking again\n", steps[cur].cmd);
    retried = cur;
    step_started = false;
    return true;
}

static void probe(uint32_t now) {
    n_steps = 0;
    add_step(ST_QUERY_MP, "GET MP all", 0);
    job_is_boot = true;
    job_start(now);
}

void matrix_task(uint32_t now) {
    poll_rx(now);
    // Not answering (it was still booting when Tako started, or it's off):
    // keep asking, so it comes back on its own, and Sumi sees it.
    if (cur < 0 && !answering && (int32_t)(now - next_probe) >= 0) probe(now);
    if (cur < 0) return;
    if (cur >= n_steps) { job_end(true, NULL, now); return; }

    step_t *s = &steps[cur];
    if (!step_started) {
        step_started = true;
        step_got_line = false;
        switch (s->kind) {
        case ST_QUERY_VER:
        case ST_QUERY_MP:
        case ST_QUERY_EDID:
            if (s->kind == ST_QUERY_MP) route[1] = route[2] = 0;
            mx_send(s->cmd);
            step_deadline = now + QUERY_MS;
            break;
        case ST_SET:
            mx_send(s->cmd);
            step_deadline = now + ECHO_MS;
            break;
        case ST_DELAY:
            step_deadline = now + s->ms;
            break;
        case ST_PLAN_MODE:
            plan_mode(cur + 1);
            cur++; step_started = false;
            return;
        case ST_PLAN_RELINK:
            plan_relink(cur + 1);
            cur++; step_started = false;
            return;
        }
        return;
    }

    switch (s->kind) {
    case ST_QUERY_VER:
    case ST_QUERY_MP:
    case ST_QUERY_EDID:
        if (step_got_line && (int32_t)(now - step_last_line) >= QUIET_MS) {
            if (s->kind == ST_QUERY_MP && (!route[1] || !route[2])) {
                if (retry(now)) return;
                job_end(false, "incomplete GET MP reply", now);
                return;
            }
            if (s->kind == ST_QUERY_MP && job_is_boot)
                LOG("[mx] routing: out1=in%d out2=in%d -> mode %s\n", route[1], route[2],
                    matrix_mode_name(matrix_current_mode()));
            cur++; step_started = false;
        } else if (!step_got_line && (int32_t)(now - step_deadline) >= 0) {
            if (retry(now)) return;
            answering = false;
            job_end(false, "matrix not answering (cable, power, MAX3232?)", now);
        }
        break;
    case ST_SET:
        if ((int32_t)(now - step_deadline) >= 0) {
            static char why[48];
            snprintf(why, sizeof why, "no echo for \"%s\"", s->cmd);
            job_end(false, why, now);
        }
        break;
    case ST_DELAY:
        if ((int32_t)(now - step_deadline) >= 0) { cur++; step_started = false; }
        break;
    }
}

void matrix_init(void) {
    uart_init(MX_UART, MX_BAUD);
    uart_set_format(MX_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(MX_UART, true);
    gpio_set_function(MX_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(MX_RX_PIN, GPIO_FUNC_UART);
    gpio_pull_up(MX_RX_PIN);                // idle high if the MAX3232 is unplugged
    irq_set_exclusive_handler(UART0_IRQ, mx_rx_isr);
    irq_set_enabled(UART0_IRQ, true);
    uart_set_irq_enables(MX_UART, true, false);

    // Startup: log the version, learn the routing. No LED pattern for this.
    n_steps = 0;
    add_step(ST_QUERY_VER, "GET VER", 0);
    add_step(ST_QUERY_MP, "GET MP all", 0);
    job_is_boot = true;
    job_start(to_ms_since_boot(get_absolute_time()));
}
