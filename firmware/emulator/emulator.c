// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// emulator.c — Tako emulator Pico (one per computer)
//
// Presents a composite HID keyboard+mouse to its host over the NATIVE USB port,
// and stays enumerated forever (that's what makes switching instant). Listens on
// the 1-wire bus for frames from the reader:
//   - MSG_KBD / MSG_MOUSE addressed to me  -> replay to the host (I'm the active one)
//   - MSG_TICK (broadcast)                 -> learn who's selected + live/idle
//   - MSG_WAKE addressed to me             -> toggle session membership
//   - MSG_LEAVE addressed to me            -> leave the session (off screen)
//   - STATUS on the return line: keep-awake state, on change and every 10 s
//   - MSG_HOST to me or broadcast          -> IN report to the Sumi app
// and relays the Sumi app's OUT reports to the reader on the return line (GP0).
// While live, NOT selected and in the session, taps Shift to keep this host awake.
// See "session" below for how a host joins and leaves.
//
// Powered from the shared 5 V rail (self-powered); native USB is data-only.
// Single core — native USB device needs no PIO-USB, so no 120 MHz requirement.
//
// One firmware image for all emulators: the bus address is read from strap pins.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "tusb.h"
#include "tako_proto.h"
#include "tako_host_proto.h"

// ---------------------------------------------------------------- config ----
#define BUS_UART        uart0
#define BUS_RX_PIN      1        // GP1 (UART0 RX) <- reader TX
#define BUS_BAUD        1000000  // must match the reader
#define RET_TX_PIN      0        // GP0 (UART0 TX) -> reader: the return line

#define ADDR_PIN0       2        // GP2 strap: address bit 0 (grounded = 1)
#define ADDR_PIN1       3        // GP3 strap: address bit 1  -> 4 addresses
#define LED_PIN         25       // onboard LED: on = this host is selected/active

#define ITF_KEYBOARD    0
#define ITF_MOUSE       1
#define ITF_VENDOR      2        // 64-byte vendor HID: the Sumi app link
#define VENDOR_REPORT   64

#define TICK_TIMEOUT_MS 25000    // no tick this long (reader sends every 10 s) -> reader gone
#define KEEPALIVE_MS    30000    // tap the host this often while live & non-selected
// A lone modifier tap: counts as activity on every OS, but macOS doesn't beep
// and terminals don't print anything (an unbound F13 did both).
#define KEEPALIVE_MOD   KEYBOARD_MODIFIER_LEFTSHIFT

// Session (see below). The host's own lock timer: 5 min unless its Sumi has
// sent the real value (TAKO_MSG_LOCK_TIME, read from the OS settings).
#define HOST_LOCK_MS    (5u * 60u * 1000u)   // default: host locks after this long without input
#define LOCK_MARGIN_MS  15000                // leave the session this much before it does
#define JOIN_PRESSES    3                    // real key presses that make a host join

// TAKO_DEBUG is defined by CMake. The native USB port is the HID device to the
// host, so the console is UART1 on GP4 (TX) / GP5 (RX, claimed but unused) at
// 115200 8N1. The bus owns UART0: RX on GP1, and TX on GP0 is the return line.
#if TAKO_DEBUG
#define LOG(...)   printf(__VA_ARGS__)
#else
#define LOG(...)   ((void)0)
#endif

// ------------------------------------------------------------- app state ----
static uint8_t          my_addr = 0;
static volatile bool    selected = false;
static uint32_t         last_tick_ms = 0;
static bool             reader_live = false;   // latest tick's live flag
static uint32_t         last_keepalive_ms = 0;
// ------------------------------------------------------------------ LED ------
// Normally on = this host is selected. Joining or leaving the session overrides
// it briefly: three quick flashes = joined, one long flash = left. Each pattern
// starts and ends dark so it reads clearly against a solid "selected" LED.
typedef struct { bool on; uint16_t ms; } led_step_t;
static const led_step_t LED_JOIN[]  = { {0,300}, {1,120}, {0,120}, {1,120}, {0,120}, {1,120}, {0,300} };
static const led_step_t LED_LEAVE[] = { {0,300}, {1,900}, {0,300} };
#define LED_PLAY(pat, now)  led_play(pat, sizeof pat / sizeof *pat, now)
static const led_step_t *led_pat = NULL;
static uint8_t  led_len, led_idx;
static uint32_t led_step_ms;

static void led_play(const led_step_t *pat, uint8_t len, uint32_t now) {
    led_pat = pat; led_len = len; led_idx = 0; led_step_ms = now;
}

static void led_task(uint32_t now) {
    if (led_pat && (uint32_t)(now - led_step_ms) >= led_pat[led_idx].ms) {
        led_step_ms = now;
        if (++led_idx == led_len) led_pat = NULL;   // done: back to "selected"
    }
    gpio_put(LED_PIN, led_pat ? led_pat[led_idx].on : selected);
}

// --------------------------------------------------------------- session ----
// Only hosts you're actually using get keep-awake taps, so a machine sitting at
// its login screen (or headless) isn't woken every 30 s.
//   join:  JOIN_PRESSES real key presses forwarded to it, or Hyper+H w
//   leave: host suspends (asleep) or unmounts (off/unplugged), Hyper+H w, or
//          nothing sent to it for host_lock_ms - LOCK_MARGIN_MS.
// The last rule models the host's own lock timer: every input it gets comes
// from us (forwarded reports and our Shift taps), so we know exactly how long
// it has been idle. If something else keeps it awake (its own keyboard, a
// video), it just leaves early — it is never tapped after it has locked.
// Membership is RAM only: a reboot starts with no session.
static uint32_t host_lock_ms = HOST_LOCK_MS;
static bool     lock_set = false;              // host_lock_ms came from LOCK_TIME
static bool     in_session = false;
static uint8_t  session_why = TAKO_WHY_NONE;   // reported in STATUS
static uint32_t hid_drops;                      // reports lost before the host (DIAG_HID_DROPS)
static uint16_t keepalive_count = 0;
static bool     keepalive_any = false;
static uint8_t  join_presses = 0;
static uint32_t last_sent_ms = 0;          // last report actually sent to the host
static uint8_t  prev_kbd[TAKO_KBD_LEN];    // last KBD frame from the reader

static void session_set(bool on, uint8_t why_code, const char *why) {
    join_presses = 0;
    if (on == in_session) return;
    in_session = on;
    session_why = why_code;
    LOG("[session] %s (%s)\n", on ? "joined" : "left", why);
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (on) LED_PLAY(LED_JOIN, now); else LED_PLAY(LED_LEAVE, now);
}

// Count key presses: keycodes in this report that weren't in the previous one.
// Modifier-only changes don't count (that includes the reader's Hyper mask tap).
static void session_count_presses(const uint8_t *r) {
    for (int i = 2; i < TAKO_KBD_LEN; i++) {
        if (!r[i]) continue;
        bool was_down = false;
        for (int j = 2; j < TAKO_KBD_LEN; j++) if (prev_kbd[j] == r[i]) was_down = true;
        if (!was_down && !in_session && ++join_presses >= JOIN_PRESSES)
            session_set(true, TAKO_WHY_TYPING, "typing");
    }
    memcpy(prev_kbd, r, TAKO_KBD_LEN);
}

static void session_task(uint32_t now) {
    if ((uint32_t)(now - last_sent_ms) < host_lock_ms - LOCK_MARGIN_MS) return;
    if (in_session) session_set(false, TAKO_WHY_LOCK, "host idle, about to lock");
    join_presses = 0;                       // stale presses don't add up across days
}

// ------------------------------------------------------- HID output queue ---
// KEYBOARD: every report is a full state snapshot, and each one matters — drop
// a key-up and the key sticks on the host. So they're queued in order.
#define KBD_Q_LEN 16                                   // power of two
static uint8_t  kbd_q[KBD_Q_LEN][TAKO_KBD_LEN];
static uint8_t  kbd_q_head, kbd_q_tail;                // single core; no locking

static void kbd_push(const uint8_t *r) {
    if ((uint8_t)(kbd_q_head - kbd_q_tail) == KBD_Q_LEN) {
        // Full (host not polling?). Keep the NEWEST state: overwrite the last
        // queued snapshot, so whatever is finally sent reflects reality. The
        // overwritten one is lost (a quick press can vanish): count it.
        memcpy(kbd_q[(uint8_t)(kbd_q_head - 1) & (KBD_Q_LEN - 1)], r, TAKO_KBD_LEN);
        hid_drops++;
        return;
    }
    memcpy(kbd_q[kbd_q_head & (KBD_Q_LEN - 1)], r, TAKO_KBD_LEN);
    kbd_q_head++;
}

// MOUSE: motion is relative, so reports that arrive before the host polls are
// SUMMED rather than dropped (dropping them is what made a 1 kHz trackball crawl).
// Button changes are queued separately so a quick click can't be merged away.
static int32_t  m_dx, m_dy, m_wheel, m_pan;            // pending motion
static uint8_t  m_btn_cur;                             // latest buttons seen
#define BTN_Q_LEN 8
static uint8_t  btn_q[BTN_Q_LEN], btn_q_head, btn_q_tail;

#if TAKO_DEBUG                                         // 1 s stats for log_task
static uint32_t mouse_sent, log_last_ms;
static uint32_t mouse_frames;
#endif

static void mouse_add(const uint8_t *r) {
#if TAKO_DEBUG
    mouse_frames++;
#endif
    if (r[0] != m_btn_cur) {
        m_btn_cur = r[0];
        if ((uint8_t)(btn_q_head - btn_q_tail) < BTN_Q_LEN)
            btn_q[btn_q_head++ & (BTN_Q_LEN - 1)] = r[0];
    }
    m_dx    += (int8_t)r[1];
    m_dy    += (int8_t)r[2];
    m_wheel += (int8_t)r[3];
    m_pan   += (int8_t)r[4];
}

static int8_t take(int32_t *acc) {                     // clamp to int8, keep the rest
    int32_t v = *acc;
    if (v > 127) v = 127; else if (v < -127) v = -127;
    *acc -= v;
    return (int8_t)v;
}

static void hid_flush(void) {
    if (!tud_mounted() || tud_suspended()) return;

    if (kbd_q_tail != kbd_q_head && tud_hid_n_ready(ITF_KEYBOARD)) {
        if (tud_hid_n_report(ITF_KEYBOARD, 0, kbd_q[kbd_q_tail & (KBD_Q_LEN - 1)], TAKO_KBD_LEN))
            last_sent_ms = to_ms_since_boot(get_absolute_time());
        kbd_q_tail++;
    }

    bool btn_pending = (btn_q_tail != btn_q_head);
    if ((btn_pending || m_dx || m_dy || m_wheel || m_pan) && tud_hid_n_ready(ITF_MOUSE)) {
        // One button transition per report, in order, with whatever motion has
        // built up; once the queue is drained the buttons are the latest state.
        uint8_t btn = btn_pending ? btn_q[btn_q_tail++ & (BTN_Q_LEN - 1)] : m_btn_cur;
        uint8_t m[TAKO_MOUSE_LEN] = { btn, (uint8_t)take(&m_dx), (uint8_t)take(&m_dy),
                                      (uint8_t)take(&m_wheel), (uint8_t)take(&m_pan) };
        if (tud_hid_n_report(ITF_MOUSE, 0, m, TAKO_MOUSE_LEN))
            last_sent_ms = to_ms_since_boot(get_absolute_time());
#if TAKO_DEBUG
        mouse_sent++;
#endif
    }
}

// ----------------------------------------------------------- return line ----
// Emulator -> reader, GP0 (UART0 TX). Writes go through a ring drained by
// ret_task(): a blocking write of a 69-byte frame would stall the main loop for
// ~0.4 ms, long enough for the bus RX FIFO (32 bytes, ~0.3 ms) to overflow.
#define RET_RING 1024                                  // power of two
static uint8_t  ret_ring[RET_RING];
static uint16_t ret_head, ret_tail;
static uint32_t ret_dropped;                           // frames that didn't fit

static void ret_frame(uint8_t type, const uint8_t *pl, uint8_t len) {
    if (len > TAKO_MAX_PAYLOAD) len = TAKO_MAX_PAYLOAD;
    uint8_t f[4 + TAKO_MAX_PAYLOAD + 1];
    f[0] = TAKO_START; f[1] = my_addr; f[2] = type; f[3] = len;
    memcpy(&f[4], pl, len);
    f[4 + len] = tako_crc8(&f[1], 3u + len);
    uint16_t n = 5u + len;
    if ((uint16_t)(RET_RING - (uint16_t)(ret_head - ret_tail)) < n) { ret_dropped++; return; }
    for (uint16_t i = 0; i < n; i++) ret_ring[(uint16_t)(ret_head + i) & (RET_RING - 1)] = f[i];
    ret_head += n;
}

static void ret_task(void) {
    while (ret_tail != ret_head && uart_is_writable(BUS_UART))
        uart_putc_raw(BUS_UART, (char)ret_ring[ret_tail++ & (RET_RING - 1)]);
}

// ------------------------------------------------------------- Sumi link ----
// Vendor HID interface (64-byte reports, tako_host_proto.h). OUT reports from
// the app go to the reader as MSG_HOST frames on the return line; MSG_HOST
// frames from the reader become IN reports. DP core PING is answered here, for
// tools/hid_loopback.py. A full queue drops (and counts) reports: the app
// retries what matters (uploads are CRC-checked end to end).
#define VQ_LEN 16                                      // power of two
static uint8_t  vq[VQ_LEN][VENDOR_REPORT];             // IN reports waiting for the host
static uint8_t  vq_head, vq_tail;
static uint32_t v_out, v_in, v_dropped;                // stats for log_task

static void vendor_in_push(const uint8_t *buf, uint16_t len) {
    if ((uint8_t)(vq_head - vq_tail) == VQ_LEN) { v_dropped++; return; }
    uint8_t *slot = vq[vq_head & (VQ_LEN - 1)];
    memset(slot, 0, VENDOR_REPORT);
    memcpy(slot, buf, len > VENDOR_REPORT ? VENDOR_REPORT : len);
    vq_head++;
}

static void vendor_out(const uint8_t *buf, uint16_t len) {     // from the app
    if (len < DP_HDR_LEN) return;
    v_out++;
    uint8_t n = buf[DP_LEN];
    if (n > HM_MAX_PAYLOAD || DP_HDR_LEN + n > len) return;     // malformed
    if (buf[DP_FEATURE] == DP_FEAT_CORE && buf[DP_COMMAND] == DP_CORE_PING &&
        !(buf[DP_FLAGS] & DP_F_REPLY)) {                        // answered here
        uint8_t r[VENDOR_REPORT];
        memcpy(r, buf, DP_HDR_LEN + n);
        r[DP_FLAGS] = DP_F_REPLY;
        vendor_in_push(r, (uint16_t)(DP_HDR_LEN + n));
        return;
    }
    ret_frame(TAKO_MSG_HOST, buf, (uint8_t)(DP_HDR_LEN + n));
}

static void vendor_flush(void) {
    if (vq_tail == vq_head || !tud_mounted() || tud_suspended()) return;
    if (!tud_hid_n_ready(ITF_VENDOR)) return;
    if (tud_hid_n_report(ITF_VENDOR, 0, vq[vq_tail & (VQ_LEN - 1)], VENDOR_REPORT)) {
        vq_tail++;
        v_in++;
    }
}

// Mouse stats, at most once a second. Logging every report is NOT an option:
// one line at 115200 takes ~4 ms, longer than the gap between 1 kHz reports, and
// the bus UART's 32-byte FIFO overflows while printf blocks.
static void log_task(uint32_t now) {
#if TAKO_DEBUG
    if ((uint32_t)(now - log_last_ms) < 1000) return;
    log_last_ms = now;
    if (mouse_frames)
        LOG("[mse] %lu frames/s -> %lu reports/s\n",
            (unsigned long)mouse_frames, (unsigned long)mouse_sent);
    mouse_frames = mouse_sent = 0;
    static uint32_t v_logged;
    if (v_out + v_in != v_logged) {
        LOG("[sumi] %lu from app, %lu to app, %lu dropped, %lu return-line drops\n",
            (unsigned long)v_out, (unsigned long)v_in, (unsigned long)v_dropped,
            (unsigned long)ret_dropped);
        v_logged = v_out + v_in;
    }
#else
    (void)now;
#endif
}

static uint8_t read_addr(void) {
    gpio_init(ADDR_PIN0); gpio_set_dir(ADDR_PIN0, GPIO_IN); gpio_pull_up(ADDR_PIN0);
    gpio_init(ADDR_PIN1); gpio_set_dir(ADDR_PIN1, GPIO_IN); gpio_pull_up(ADDR_PIN1);
    sleep_ms(1);                                   // let pull-ups settle
    // strap grounded = 1, floating (pulled up) = 0
    return (uint8_t)((!gpio_get(ADDR_PIN0)) | ((!gpio_get(ADDR_PIN1)) << 1));
}

// ------------------------------------------------------------- link test ----
static uint32_t bus_crc_err, bus_frames_ok;        // bus RX quality: PONGs and STATUS
static uint32_t input_gaps;                        // for STATUS (DIAG_INPUT_GAPS)
static uint8_t  input_seq;                         // the last KBD/MOUSE seq seen
static bool     input_seq_seen;

// KBD/MOUSE frames carry a trailing seq, counting frames to this emulator:
// 0 on the reader's first after it boots, then 1..255 round and round. A jump
// means frames lost on the bus (or dropped by our parser).
static void input_seq_check(uint8_t seq) {
    if (seq != 0 && input_seq_seen) {
        uint8_t want = input_seq == 255 ? 1 : (uint8_t)(input_seq + 1);
        uint32_t missed = ((uint32_t)seq + 255u - want) % 255u;   // over the 1..255 cycle
        if (missed) {
            input_gaps += missed;
            LOG("[bus] %lu input frame(s) missed\n", (unsigned long)missed);
        }
    }
    input_seq = seq;
    input_seq_seen = true;
}

static void bus_pong(const uint8_t *pl, uint8_t len) {
    if (len > TAKO_PING_MAX) len = TAKO_PING_MAX;
    uint8_t p[TAKO_PING_MAX + 4];
    memcpy(p, pl, len);
    p[len + 0] = (uint8_t)bus_crc_err;   p[len + 1] = (uint8_t)(bus_crc_err >> 8);
    p[len + 2] = (uint8_t)bus_frames_ok; p[len + 3] = (uint8_t)(bus_frames_ok >> 8);
    ret_frame(TAKO_MSG_PONG, p, (uint8_t)(len + 4));
}

// -------------------------------------------------------- frame dispatch ----
static void handle_frame(uint8_t addr, uint8_t type, const uint8_t *pl, uint8_t len) {
    uint32_t now = to_ms_since_boot(get_absolute_time());

    if (type == TAKO_MSG_TICK) {                   // broadcast heartbeat + selection
        last_tick_ms = now;
        bool sel  = (len >= 1) ? (pl[0] == my_addr) : selected;
        bool live = (len < 2) || pl[1];
        if (sel != selected || live != reader_live)
            LOG("[tick] active=%u selected=%d live=%d\n", len ? pl[0] : 0xFF, sel, live);
        selected = sel;
        reader_live = live;
        return;
    }

    if (type == TAKO_MSG_HOST) {                   // for the Sumi app on this host
        if (addr == my_addr || addr == TAKO_ADDR_BROADCAST) vendor_in_push(pl, len);
        return;
    }

    if (addr != my_addr) return;                   // KBD/MOUSE only reach the active host

    if (type == TAKO_MSG_PING) {                   // link test: answer on the return line
        bus_pong(pl, len);
        return;
    }

    if (type == TAKO_MSG_WAKE) {
        if (len >= 1) session_set(pl[0] != 0, TAKO_WHY_SUMI, "Sumi");
        else          session_set(!in_session, TAKO_WHY_HOTKEY, "Hyper+H w");
        return;
    }

    if (type == TAKO_MSG_LOCK_TIME) {              // from this computer's Sumi
        if (len < 2) return;
        uint32_t s = pl[0] | (uint32_t)pl[1] << 8;
        if (s < TAKO_LOCK_MIN_S) s = TAKO_LOCK_MIN_S;
        if (s > TAKO_LOCK_MAX_S) s = TAKO_LOCK_MAX_S;
        if (!lock_set || host_lock_ms != s * 1000) LOG("[session] lock time %lu s\n", (unsigned long)s);
        host_lock_ms = s * 1000;
        lock_set = true;
        return;
    }

    if (type == TAKO_MSG_BOOT) {                   // Sumi asked: reboot for flashing
        if (len < 4 || memcmp(pl, TAKO_BOOT_MAGIC, 4)) return;
        LOG("[boot] -> bootloader\n");
#ifdef PICO_DEFAULT_LED_PIN
        reset_usb_boot(1u << PICO_DEFAULT_LED_PIN, 0);   // LED shows bootloader activity
#else
        reset_usb_boot(0, 0);
#endif
    }

    if (type == TAKO_MSG_LEAVE) {                  // desk mode: this host is off screen
        session_set(false, TAKO_WHY_NO_DISPLAY, "on no display");
        return;
    }

    if (type == TAKO_MSG_KBD && len > TAKO_KBD_LEN) input_seq_check(pl[TAKO_KBD_LEN]);
    if (type == TAKO_MSG_MOUSE && len > TAKO_MOUSE_LEN) input_seq_check(pl[TAKO_MOUSE_LEN]);

    // If the host is suspended, wake it first; this report will follow shortly.
    if (tud_suspended()) {
        if (type == TAKO_MSG_KBD || type == TAKO_MSG_MOUSE) hid_drops++;
        tud_remote_wakeup(); LOG("[usb] wake\n"); return;
    }

    // The reader normalises both layouts (see tako_proto.h). Frames can arrive
    // faster than the host polls us (a 1 kHz mouse vs. our 1 ms endpoint, with
    // any jitter), so nothing is sent from here: frames are queued/accumulated
    // and hid_flush() sends them whenever an endpoint is free. A short frame
    // means a reader-side bug, not a device quirk to paper over — drop it loudly.
    // Accepted frames count as input to the host now, not when hid_flush sends
    // them: otherwise the press that makes a long-idle host join would be seen
    // by session_task as "still idle" and it would leave again at once.
    if (type == TAKO_MSG_KBD) {
        if (len < TAKO_KBD_LEN) { LOG("[bus] short kbd frame: %u\n", len); return; }
        last_sent_ms = now;
        session_count_presses(pl);
        kbd_push(pl);
    } else if (type == TAKO_MSG_MOUSE) {
        if (len < TAKO_MOUSE_LEN) { LOG("[bus] short mouse frame: %u\n", len); return; }
        last_sent_ms = now;
        mouse_add(pl);
    }
}

// ----------------------------------------------------------- bus RX parser --
// frame: START addr type len payload[len] crc8
static void bus_feed(uint8_t b) {
    static enum { S_START, S_ADDR, S_TYPE, S_LEN, S_PAYLOAD, S_CRC } st = S_START;
    static uint8_t addr, type, len, idx, pl[TAKO_MAX_PAYLOAD];

    switch (st) {
    case S_START:   if (b == TAKO_START) st = S_ADDR;                       break;
    case S_ADDR:    addr = b; st = S_TYPE;                                  break;
    case S_TYPE:    type = b; st = S_LEN;                                   break;
    case S_LEN:
        len = b; idx = 0;
        if (len > TAKO_MAX_PAYLOAD) { st = S_START; }                       // desync guard
        else st = len ? S_PAYLOAD : S_CRC;
        break;
    case S_PAYLOAD: pl[idx++] = b; if (idx == len) st = S_CRC;              break;
    case S_CRC: {
        uint8_t buf[3 + TAKO_MAX_PAYLOAD];
        buf[0] = addr; buf[1] = type; buf[2] = len;
        memcpy(&buf[3], pl, len);
        if (tako_crc8(buf, 3u + len) == b) { bus_frames_ok++; handle_frame(addr, type, pl, len); }
        else bus_crc_err++;
        st = S_START;
        break;
    }
    }
}

// ------------------------------------------------------------- keepalive ----
static void keepalive_task(uint32_t now) {
    bool live = reader_live && (uint32_t)(now - last_tick_ms) < TICK_TIMEOUT_MS;
    if (selected || !live || !in_session) return;  // active host stays awake via real input
    if ((uint32_t)(now - last_keepalive_ms) < KEEPALIVE_MS) return;
    if (kbd_q_tail != kbd_q_head) return;          // let queued reports go first

    // Shift tap: press + release, through the same queue as real reports.
    uint8_t press[TAKO_KBD_LEN] = { KEEPALIVE_MOD, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t release[TAKO_KBD_LEN] = { 0 };
    kbd_push(press);
    kbd_push(release);
    last_keepalive_ms = now;
    keepalive_count++;
    keepalive_any = true;
    LOG("[ka] shift tap\n");
}

// ---------------------------------------------------------------- status ----
// Keep-awake status to the reader (and through it every Sumi), on any change
// and every TAKO_STATUS_PERIOD_MS: the reader takes silence as "not reporting".
static void status_task(uint32_t now) {
    static uint32_t last_ms;
    static uint8_t  last_flags = 0xFF, last_why = 0xFF;
    static uint16_t last_count;
    static uint32_t last_lock;
    bool live = reader_live && (uint32_t)(now - last_tick_ms) < TICK_TIMEOUT_MS;
    uint8_t flags = (in_session ? TAKO_ST_IN_SESSION : 0) | (tud_mounted() ? TAKO_ST_MOUNTED : 0) |
                    (tud_suspended() ? TAKO_ST_SUSPENDED : 0) | (selected ? TAKO_ST_SELECTED : 0) |
                    (live ? TAKO_ST_LIVE : 0) | (lock_set ? TAKO_ST_LOCK_SET : 0);
    if (flags == last_flags && session_why == last_why && keepalive_count == last_count &&
        host_lock_ms == last_lock && (uint32_t)(now - last_ms) < TAKO_STATUS_PERIOD_MS) return;
    last_ms = now; last_flags = flags; last_why = session_why; last_count = keepalive_count;
    last_lock = host_lock_ms;

    uint32_t idle = now - last_sent_ms, limit = host_lock_ms - LOCK_MARGIN_MS;
    uint32_t tap_age = (now - last_keepalive_ms) / 1000;
    tako_status_t st = {
        .flags = flags,
        .why = session_why,
        .keepalives = keepalive_count,
        .tap_age_s = !keepalive_any ? 0xFFFF : (uint16_t)(tap_age > 0xFFFE ? 0xFFFE : tap_age),
        .leave_in_s = (uint16_t)(in_session && idle < limit ? (limit - idle) / 1000 : 0),
        .lock_s = (uint16_t)(host_lock_ms / 1000),
        .fw_major = TAKO_FW_MAJOR, .fw_minor = TAKO_FW_MINOR, .fw_patch = TAKO_FW_PATCH,
        .fw_build = TAKO_FW_BUILD,
        .bus_crc_err = bus_crc_err, .bus_frames = bus_frames_ok,
        .input_gaps = input_gaps, .hid_drops = hid_drops,
    };
    ret_frame(TAKO_MSG_STATUS, (const uint8_t *)&st, sizeof st);
}

// ----------------------------------------------------------------- main ------
int main(void) {
    my_addr = read_addr();

    stdio_init_all();                              // debug UART on GP4 (TX only)
    gpio_init(LED_PIN); gpio_set_dir(LED_PIN, GPIO_OUT);

    uart_init(BUS_UART, BUS_BAUD);
    gpio_set_function(BUS_RX_PIN, GPIO_FUNC_UART);
    gpio_set_function(RET_TX_PIN, GPIO_FUNC_UART); // return line to the reader, idles high
    uart_set_format(BUS_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BUS_UART, true);

    tud_init(BOARD_TUD_RHPORT);
    last_tick_ms = to_ms_since_boot(get_absolute_time());

    LOG("\n[tako] emulator up — addr %u, bus RX GP%d @ %d baud\n",
        my_addr, BUS_RX_PIN, BUS_BAUD);

    for (;;) {
        tud_task();
        while (uart_is_readable(BUS_UART)) bus_feed(uart_getc(BUS_UART));
        hid_flush();
        vendor_flush();
        ret_task();
        uint32_t now = to_ms_since_boot(get_absolute_time());
        keepalive_task(now);
        log_task(now);
        session_task(now);
        status_task(now);
        led_task(now);
    }
}

// ---- TinyUSB device state: asleep or gone ends the session ------------------
void tud_suspend_cb(bool remote_wakeup_en) {
    (void)remote_wakeup_en;
    session_set(false, TAKO_WHY_ASLEEP, "host asleep");
}
void tud_umount_cb(void) {
    session_set(false, TAKO_WHY_UNPLUGGED, "host off or unplugged");
}

// ---- required TinyUSB HID device callbacks (stubs for now) ------------------
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}
// Vendor interface: OUT reports from the Sumi app (interrupt OUT, or SET_REPORT
// on hosts that use the control pipe). Keyboard: host LED state (Caps/Num/
// Scroll) — ignored for now, cached for a future return path.
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize) {
    (void)report_id;
    if (instance == ITF_VENDOR && report_type == HID_REPORT_TYPE_OUTPUT)
        vendor_out(buffer, bufsize);
}
