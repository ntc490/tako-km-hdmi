// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// sim.c — runs reader/matrix.c on the PC against a fake HDMI matrix.
//
//   cc -std=c11 -Wall -I stub -I ../../reader -o sim sim.c ../../reader/matrix.c && ./sim
//
// Fake matrix for matrix.c: answers GET MP/EDID/VER, echoes SET commands after
// a delay, applies them, and records what was sent.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "matrix.h"

uint32_t sim_now; uart_inst_t sim_uart; irq_handler_t sim_isr;
static int mroute[3], skip_echo; static char medid[5];
// mx_off: powered down, commands vanish but leave junk in its buffer; the next
// command then fails (junk_reply: with an error line, else silently).
static int mx_off, junk, junk_reply, cmds;
static char txline[64]; static int txlen;
static char rxq[4096]; static int rxh, rxt;
static struct { uint32_t at; char s[64]; } pend[32]; static int npend;
static char sent[16][32]; static int nsent;
static int switched = -1, left[4], overlaps;

int  sim_rx_ready(void) { return rxt != rxh; }
char sim_rx_get(void) { char c = rxq[rxt]; rxt = (rxt + 1) % (int)sizeof rxq; return c; }
static void reply(uint32_t delay, const char *s) { pend[npend].at = sim_now + delay; snprintf(pend[npend].s, 64, "%s\r\n", s); npend++; }

static void command(const char *c) {
    char buf[64]; int in, out; char p;
    cmds++;
    if (mx_off) { junk = 1; return; }
    if (junk) { junk = 0; if (junk_reply) reply(50, "Command error"); return; }
    if (!strcmp(c, "GET VER")) reply(50, "MX0402_N210_B60 V1.0.2");
    else if (!strcmp(c, "GET MP all")) { for (int o = 1; o <= 2; o++) { snprintf(buf, 64, "MP in%d out%d", mroute[o], o); reply(80, buf); } }
    else if (!strcmp(c, "GET EDID all")) { for (int i = 1; i <= 4; i++) { snprintf(buf, 64, "EDID in%d %c", i, medid[i]); reply(80, buf); } }
    else if (sscanf(c, "SET SW in%d out%d", &in, &out) == 2) { if (nsent < 16) strcpy(sent[nsent++], c + 4); mroute[out] = in; if (mroute[1] == mroute[2]) overlaps++; if (!skip_echo) reply(350, c + 4); }
    else if (sscanf(c, "SET EDID in%d %c", &in, &p) == 2) { if (nsent < 16) strcpy(sent[nsent++], c + 4); medid[in] = p; if (!skip_echo) reply(350, c + 4); }
}
void sim_tx(const char *s) {
    for (; *s; s++) {
        if (*s == '\r') continue;
        if (*s == '\n') { txline[txlen] = 0; command(txline); txlen = 0; } else txline[txlen++] = *s;
    }
}
void tako_mode_switch_host(int h) { switched = h; }
void tako_mode_leave(int h) { left[h] = 1; }
static int desk_events;
void tako_desk_changed(void) { desk_events++; }

static void run(uint32_t ms) {
    for (uint32_t end = sim_now + ms; sim_now < end; sim_now++) {
        for (int i = 0; i < npend; i++) if (pend[i].at <= sim_now) {
            for (char *q = pend[i].s; *q; q++) { rxq[rxh] = *q; rxh = (rxh + 1) % (int)sizeof rxq; }
            pend[i--] = pend[--npend];
            sim_isr();
        }
        matrix_task(sim_now);
    }
}
static void set_state(int o1, int o2, const char *e) { mroute[1] = o1; mroute[2] = o2; memcpy(medid + 1, e, 4); }
static const char *joined(void) { static char b[256]; b[0] = 0; for (int i = 0; i < nsent; i++) { strcat(b, sent[i]); if (i < nsent - 1) strcat(b, "; "); } return nsent ? b : "(nothing)"; }
static int fails;
static void expect(const char *what, int mode, int o1, int o2, const char *e, const char *want, int km, const char *leaves, int want_overlaps) {
    set_state(o1, o2, e); nsent = 0; switched = -1; overlaps = 0; memset(left, 0, sizeof left);
    matrix_apply_mode(mode); run(8000);
    char lv[8] = ""; for (int h = 0; h < 4; h++) if (left[h]) { char t[3] = { (char)('1' + h), 0 }; strcat(lv, t); }
    int ok = !strcmp(joined(), want) && switched == km && !strcmp(lv, leaves) && overlaps == want_overlaps && mroute[1] == (mode==0?1:mode==1?3:2) && mroute[2] == (mode==2?1:2);
    printf("%s %-28s %s | km->host %d | leave [%s] | overlaps %d\n", ok ? "ok  " : "FAIL", what, joined(), switched + 1, lv, overlaps);
    if (!ok) { printf("      wanted: %s | km->host %d | leave [%s]\n", want, km + 1, leaves); fails++; }
}
int main(void) {
    set_state(1, 2, "2322"); matrix_init(); run(3000);
    printf("boot: mode %s\n", matrix_mode_name(matrix_current_mode()));
    // EDIDs as they'd be after each mode: in1 MBP, in2 mini, in3 ThinkPad, in4 spare
    expect("work -> work (no-op)",          0, 1, 2, "2322", "(nothing)", 0, "", 0);
    expect("work -> thinkpad",              1, 1, 2, "2322", "SW in3 out1", 2, "1", 0);
    expect("work -> thinkpad, EDID stale",  1, 1, 2, "2332", "EDID in3 2; SW in3 out1", 2, "1", 0);
    expect("thinkpad -> work",              0, 3, 2, "2322", "SW in1 out1", 0, "", 0);
    expect("work -> mac-mini (swap)",       2, 1, 2, "2322", "EDID in2 2; EDID in1 3; SW in2 out1; SW in1 out2", 1, "", 1);
    expect("mac-mini -> work (swap)",       0, 2, 1, "3222", "EDID in1 2; EDID in2 3; SW in1 out1; SW in2 out2", 0, "", 1);
    expect("thinkpad -> mac-mini",          2, 3, 2, "2322", "EDID in2 2; EDID in1 3; SW in1 out2; SW in2 out1", 1, "", 0);
    expect("mac-mini -> thinkpad",          1, 2, 1, "3222", "EDID in2 3; SW in3 out1; SW in2 out2", 2, "1", 0);
    expect("custom (in4 on out1) -> work",  0, 4, 2, "2322", "SW in1 out1", 0, "", 0);
    expect("custom (in2 on both) -> work",  0, 2, 2, "2322", "SW in1 out1", 0, "", 0);
    // never leave one input on both outputs: check the end state of each case above
    // relink
    set_state(1, 2, "2322"); nsent = 0; matrix_relink(); run(10000);
    printf("%s relink: %s\n", !strcmp(joined(), "SW in4 out1; SW in1 out1") && mroute[1] == 1 ? "ok  " : "FAIL", joined());
    // missing echo -> error, and no KM switch
    set_state(1, 2, "2322"); nsent = 0; switched = -1; skip_echo = 1; matrix_apply_mode(1); run(5000); skip_echo = 0;
    printf("%s missing echo aborts (km switched: %s)\n", switched < 0 ? "ok  " : "FAIL", switched < 0 ? "no" : "yes");
    if (switched >= 0) fails++;
    // busy rejects a second request
    set_state(1, 2, "2322"); matrix_apply_mode(1);
    printf("%s busy rejects a second request\n", !matrix_apply_mode(0) ? "ok  " : "FAIL");
    run(8000);
    // status: a mode change reports start and end, with the result
    set_state(1, 2, "2322"); desk_events = 0; matrix_apply_mode(1);
    matrix_status_t st; matrix_status(&st);
    int during = st.job == 1 && st.job_mode == 1;
    run(8000); matrix_status(&st);
    int after = st.job == 0 && st.mode == 1 && st.last_result == 1 && st.answering && st.out_in[0] == 3;
    printf("%s status: busy during (%d), thinkpad + ok after (%d), %d change events\n",
           during && after && desk_events >= 2 ? "ok  " : "FAIL", during, after, desk_events);
    if (!(during && after && desk_events >= 2)) fails++;
    // focus by screen: hosts 0 MBP, 1 mini, 2 ThinkPad; screens = ThinkPad | out1 | out2
    static const struct { int o1, o2, host, dir, want; const char *what; } nb[] = {
        { 1, 2, 2, +1,  0, "work: ThinkPad -> right = MacBook" },
        { 1, 2, 0, +1,  1, "work: MacBook -> right = mini" },
        { 1, 2, 1, +1, -1, "work: mini -> right = edge" },
        { 1, 2, 1, -1,  0, "work: mini -> left = MacBook" },
        { 1, 2, 0, -1,  2, "work: MacBook -> left = ThinkPad" },
        { 1, 2, 2, -1, -1, "work: ThinkPad -> left = edge" },
        { 3, 2, 2, +1,  1, "thinkpad: ThinkPad -> right skips central = mini" },
        { 3, 2, 1, -1,  2, "thinkpad: mini -> left = ThinkPad" },
        { 3, 2, 0, +1,  2, "thinkpad: MacBook off screen -> central = ThinkPad" },
        { 2, 1, 2, +1,  1, "mac-mini: ThinkPad -> right = mini" },
        { 2, 1, 1, +1,  0, "mac-mini: mini -> right = MacBook" },
        { 4, 2, 2, +1,  1, "custom spare on out1: ThinkPad -> right skips blank = mini" },
    };
    for (unsigned i = 0; i < sizeof nb / sizeof *nb; i++) {
        set_state(nb[i].o1, nb[i].o2, "2322"); nsent = 0; matrix_relink(); run(10000);   // learn the routing
        set_state(nb[i].o1, nb[i].o2, "2322");
        int got = matrix_screen_neighbor(nb[i].host, nb[i].dir);
        printf("%s %-58s got %d\n", got == nb[i].want ? "ok  " : "FAIL", nb[i].what, got);
        if (got != nb[i].want) fails++;
    }
    // the matrix powered down: not answering, probed every 5 s, back on its own
    // when it powers up; the first command after power-up is lost to junk.
    for (int jr = 0; jr <= 1; jr++) {
        set_state(1, 2, "2322"); mx_off = 1; junk_reply = jr; desk_events = 0;
        matrix_relink(); run(20000);
        matrix_status(&st);
        int down = !st.answering && st.mode == -2;
        mx_off = 0; run(12000);
        matrix_status(&st);
        int back = st.answering && st.mode == 0 && st.job == 0;
        printf("%s matrix off -> not answering (%d), probes bring it back (%d)%s\n",
               down && back ? "ok  " : "FAIL", down, back, jr ? ", junk answered with an error" : ", junk silent");
        if (!(down && back)) fails++;
    }
    // first request after power-up: a retry gets it through
    for (int jr = 0; jr <= 1; jr++) {
        set_state(1, 2, "2322"); junk = 1; junk_reply = jr; nsent = 0; switched = -1;
        matrix_apply_mode(1); run(10000);
        matrix_status(&st);
        int ok = st.mode == 1 && st.last_result == 1 && switched == 2;
        printf("%s first command after power-up is retried (%s)\n", ok ? "ok  " : "FAIL", jr ? "error line" : "silent");
        if (!ok) fails++;
    }
    // a request preempts a probe in flight: call it the moment a probe has asked
    set_state(1, 2, "2322"); mx_off = 1; matrix_relink(); run(12000);
    int c0 = cmds;
    for (int t = 0; t < 6000 && cmds == c0; t++) run(1);
    mx_off = 0; junk = 0;
    int took = cmds > c0 && matrix_apply_mode(2);
    run(10000); matrix_status(&st);
    printf("%s a request isn't refused while a probe runs (mode now %d)\n", took && st.mode == 2 ? "ok  " : "FAIL", st.mode);
    if (!(took && st.mode == 2)) fails++;
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
