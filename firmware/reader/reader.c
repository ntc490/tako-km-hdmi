// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// reader.c — Tako reader Pico (the brain)
//
// Responsibilities (see docs/firmware.md):
//   - USB HOST for the real keyboard + trackball (Pico-PIO-USB)
//   - detect the switch hotkey and change the active host
//   - forward HID reports to the ACTIVE emulator over the 1-wire UART bus
//   - broadcast a periodic tick: who's selected + whether input is recent (keep-awake)
//
// HDMI matrix (video) switching is deliberately NOT here — it's slow and driven
// by its own separate hotkey, decoupled from KM switching. (Future work.)
//
// Toolchain: pico-sdk + TinyUSB (host) + Pico-PIO-USB.
//   USB host runs on CORE1 (PIO-USB timing is tight); app logic on CORE0.
//   HID callbacks fire on core1 and hand events to core0 via a multicore queue.
//
//   *** Nothing on core1 may block. *** No printf, no UART writes, no sleeps in
//   the HID callbacks — PIO-USB is bit-banged and a stall corrupts the bus.
//   All logging happens on core0, fed by the same queue as the reports.
//
// Build: see firmware/CMakeLists.txt + reader/tusb_config.h (Pico-PIO-USB is
// fetched automatically). Needs PICO_SDK_PATH + arm-none-eabi toolchain.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/util/queue.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"

#include "pio_usb.h"
#include "tusb.h"

#include "tako_proto.h"

// ---------------------------------------------------------------- config ----
#define N_HOSTS            4          // computers (3 in use + 1 spare)

#define PIN_USB_DP         0          // PIO-USB port 0: D+ GP0, D- GP1
#define PIO_USB_RHPORT     1          // native USB = rhport 0, PIO-USB = 1

// Second root port (D+ GP2, D- GP3). Only port 0 is soldered on the prototype;
// until port 1 exists, plug a hub into port 0 and leave this at 0. Adding an
// unwired port is harmless (Pico-PIO-USB pulls both pins down, so it reads as
// "disconnected") but there's no reason to claim the pins before they're used.
#define USE_SECOND_PORT    0
#define PIN_USB_DP2        2

#define BUS_UART           uart1      // reader -> all emulators
#define BUS_TX_PIN         8          // GP8
#define BUS_BAUD           1000000    // 1 Mbps; HID reports are tiny

#define LED_PIN            25         // off=no USB device / blink=mounted idle / solid=mounted+live
// (UART0 / GP12-GP13 = debug console when TAKO_DEBUG — see CMakeLists.txt.)

// Boot-capable keyboards AND mice are run in BOOT protocol (see core1_main):
// fixed 8-bit layouts with no report ID, which is what lets the forwarding path
// be dumb. Interfaces with no boot support stay in report protocol and are
// classified from their report descriptor instead.

// Keep-awake timing (see docs: activity-driven, sleeps when idle).
// TODO: make these runtime-configurable later.
#define LIVE_TIMEOUT_MS    60000      // 60 s of no input -> idle: emulators stop keep-awakes
#define TICK_PERIOD_MS     10000      // tick cadence, live or idle (emulator times out at 25 s)

// Switch hotkey, tmux-style: a PREFIX chord, then one command key.
//   prefix = Hyper+H (Ctrl+Alt+GUI+Shift, either side of each, + H)
//   then:  1..N  -> that host        ;  -> last (previous) host
//          n     -> next host        p  -> previous host in order
//          w     -> toggle keep-awake for the current host (its emulator stores it)
//          Esc / anything else / timeout -> cancel
// The command key may be pressed with or without modifiers held (home-row mods
// roll), and everything from the prefix through the command is swallowed.
#define HK_PREFIX_KEY      HID_KEY_H
#define HK_TIMEOUT_MS      2000       // window for the command key after the prefix
// Tapped on the host, with the Hyper mods still down, the moment the prefix is
// recognised, so the host never sees a bare Hyper tap (a lone Win tap opens
// Start; a lone Hyper opens Office on Windows). A modifier rather than a key
// like F24: macOS beeps on unbound keys and terminals print them as escape
// junk; a lone modifier tap does neither. If it's already held (both Ctrls
// down), the next free one in HK_MASK_MODS is used.
#define HK_MASK_MODS       { KEYBOARD_MODIFIER_RIGHTCTRL, KEYBOARD_MODIFIER_LEFTCTRL, \
                             KEYBOARD_MODIFIER_RIGHTSHIFT, KEYBOARD_MODIFIER_LEFTSHIFT }

// Hosts reachable with n/p (cycling). The bus is send-only, so the reader can't
// discover which emulators exist: set this to how many are actually connected,
// or n/p will step onto an empty address.
#define HK_CYCLE_HOSTS     3

// --------------------------------------------------------------- logging ----
// TAKO_DEBUG is defined by CMake. The console is a TX-only UART on PIO1, out
// GP14 at 115200 8N1: Pico-PIO-USB owns PIO0, and hardware UART0 (GP12/GP13)
// is kept for the HDMI matrix. Core0 only.
#define DEBUG_TX_PIN       14         // GP14 (pin 19)
#define DEBUG_BAUD         115200

#if TAKO_DEBUG
#define LOG(...)   printf(__VA_ARGS__)
#include "hardware/pio.h"
#include "pico/stdio/driver.h"
#include "debug_uart_tx.pio.h"

static PIO  dbg_pio = pio1;
static int  dbg_sm  = -1;

static void dbg_out_chars(const char *buf, int len) {
    // Blocks when the 8-deep FIFO is full (~87 us per byte), like the hardware
    // UART did when its 32-byte FIFO filled.
    for (int i = 0; i < len; i++)
        pio_sm_put_blocking(dbg_pio, (uint)dbg_sm, (uint8_t)buf[i]);
}

static stdio_driver_t dbg_stdio = {
    .out_chars = dbg_out_chars,
#if PICO_STDIO_ENABLE_CRLF_SUPPORT
    .crlf_enabled = true,                       // "\n" -> "\r\n" for terminals
#endif
};

// After set_sys_clock_khz(): the bit timing is derived from clk_sys.
static void debug_console_init(void) {
    if (!pio_can_add_program(dbg_pio, &debug_uart_tx_program)) return;
    dbg_sm = pio_claim_unused_sm(dbg_pio, false);
    if (dbg_sm < 0) return;
    uint offset = pio_add_program(dbg_pio, &debug_uart_tx_program);
    debug_uart_tx_program_init(dbg_pio, (uint)dbg_sm, offset, DEBUG_TX_PIN, DEBUG_BAUD);
    stdio_set_driver_enabled(&dbg_stdio, true);
}
#else
#define LOG(...)   ((void)0)
static inline void debug_console_init(void) {}
#endif

// ---------------------------------------------------- HID interface table ---
// What each mounted HID interface is, decided once at mount. A real keyboard
// usually presents 2-3 interfaces (boot keyboard + consumer/system control +
// vendor); only the ones we understand may be forwarded. Anything else is
// IGNOREd — forwarding a media-key report as mouse data is how you get a cursor
// that jumps when you hit volume-up.
enum { SRC_IGNORE = 0, SRC_KBD, SRC_MOUSE };

typedef struct {
    uint8_t src;            // SRC_*
    bool    has_report_id;  // descriptor uses report IDs -> byte 0 is the ID
} hid_itf_t;

static hid_itf_t hid_itf[CFG_TUH_DEVICE_MAX + 1][CFG_TUH_HID];

static hid_itf_t *itf_slot(uint8_t dev, uint8_t inst) {
    if (dev > CFG_TUH_DEVICE_MAX || inst >= CFG_TUH_HID) return NULL;
    return &hid_itf[dev][inst];
}

// -------------------------------------------------------------- app state ----
enum { EV_REPORT, EV_MOUNT, EV_UMOUNT, EV_DEV_MOUNT, EV_DEV_UMOUNT };

typedef struct {
    uint8_t ev;                      // EV_*
    uint8_t src;                     // SRC_*
    uint8_t dev, inst;
    uint8_t itf_proto;               // HID_ITF_PROTOCOL_* as reported by the device
    uint8_t has_report_id;
    uint8_t len;
    uint8_t data[TAKO_MAX_PAYLOAD];  // EV_REPORT: raw report. EV_MOUNT: vid/pid.
} evt_t;

static queue_t   evt_q;              // core1 (USB) -> core0 (app)
static int       active_host = 0;
static uint32_t  last_input_ms = 0;
static uint32_t  last_tick_ms  = 0;
static volatile int mounted_count = 0;   // HID interfaces we're listening to (for the LED)

// ----------------------------------------------------------------------- bus --
static void bus_send(uint8_t addr, uint8_t type, const uint8_t *payload, uint8_t len) {
    if (len > TAKO_MAX_PAYLOAD) len = TAKO_MAX_PAYLOAD;
    uint8_t f[4 + TAKO_MAX_PAYLOAD + 1];
    f[0] = TAKO_START;
    f[1] = addr;
    f[2] = type;
    f[3] = len;
    if (len) memcpy(&f[4], payload, len);
    f[4 + len] = tako_crc8(&f[1], 3u + len);   // over addr,type,len,payload
    uart_write_blocking(BUS_UART, f, 5u + len);
}

static bool live_now = true;               // input within LIVE_TIMEOUT_MS (app_loop)

static void send_tick(void) {
    // Tick doubles as the "who's selected" announce, plus the live/idle flag.
    uint8_t pl[2] = { (uint8_t)active_host, (uint8_t)live_now };
    bus_send(TAKO_ADDR_BROADCAST, TAKO_MSG_TICK, pl, sizeof pl);
}

static int last_host = 0;                  // for ";" (toggle back)

static void switch_to_host(int k) {
    if (k < 0 || k >= N_HOSTS || k == active_host) return;

    // Release any held keys/buttons on the host we're leaving, so nothing sticks.
    static const uint8_t zero_kbd[TAKO_KBD_LEN]   = {0};
    static const uint8_t zero_mouse[TAKO_MOUSE_LEN] = {0};
    bus_send((uint8_t)active_host, TAKO_MSG_KBD,   zero_kbd,   sizeof zero_kbd);
    bus_send((uint8_t)active_host, TAKO_MSG_MOUSE, zero_mouse, sizeof zero_mouse);

    LOG("[hk] switch host %d -> %d\n", active_host + 1, k + 1);
    last_host = active_host;
    active_host = k;
    send_tick();   // tell emulators who's selected now — don't wait for the periodic tick
    // KM only. HDMI matrix routing is a separate, user-driven hotkey (future).
}

// --------------------------------------------------------- hotkey FSM (kbd) --
// Assumes boot keyboard reports: [mods][reserved][k0..k5]. We request boot
// protocol at mount (below), so this holds. Trade-off: boot = 6KRO, no NKRO.
//
//   IDLE --Hyper+H--> PREFIX_UP --H up--> AWAIT_CMD --key--> DRAIN --all up--> IDLE
//
// PREFIX_UP waits for the H to be released before listening, so a held H can't
// be mistaken for the command key. Modifiers are ignored from here until DRAIN
// ends; none of them reach any host.
enum { HK_IDLE, HK_PREFIX_UP, HK_AWAIT_CMD, HK_DRAIN };
static int      hk_state = HK_IDLE;
static uint32_t hk_deadline = 0;

static bool kbd_has(const uint8_t *r, uint8_t key) {
    for (int i = 2; i < 8; i++) if (r[i] == key) return true;
    return false;
}
static bool kbd_no_keys(const uint8_t *r) {         // no non-modifier keys
    for (int i = 2; i < 8; i++) if (r[i]) return false;
    return true;
}
static bool kbd_empty(const uint8_t *r) {           // no mods, no keys
    return r[0] == 0 && kbd_no_keys(r);
}
static uint8_t kbd_first_key(const uint8_t *r) {
    for (int i = 2; i < 8; i++) if (r[i]) return r[i];
    return 0;
}

// Hyper = Ctrl + Shift + Alt + GUI, each from either side.
static bool mods_hyper(uint8_t m) {
    bool ctrl  = m & (KEYBOARD_MODIFIER_LEFTCTRL  | KEYBOARD_MODIFIER_RIGHTCTRL);
    bool shift = m & (KEYBOARD_MODIFIER_LEFTSHIFT | KEYBOARD_MODIFIER_RIGHTSHIFT);
    bool alt   = m & (KEYBOARD_MODIFIER_LEFTALT   | KEYBOARD_MODIFIER_RIGHTALT);
    bool gui   = m & (KEYBOARD_MODIFIER_LEFTGUI   | KEYBOARD_MODIFIER_RIGHTGUI);
    return ctrl && shift && alt && gui;
}

// The active host has already seen the Hyper mods go down. Tap one more
// modifier under them, then release everything, so the host never sees a
// bare-mod tap.
static void mask_prefix_on_host(uint8_t mods) {
    static const uint8_t cand[] = HK_MASK_MODS;
    uint8_t extra = 0;
    for (unsigned i = 0; i < sizeof cand && !extra; i++)
        if (!(mods & cand[i])) extra = cand[i];
    uint8_t k[TAKO_KBD_LEN] = { (uint8_t)(mods | extra), 0, 0, 0, 0, 0, 0, 0 };
    bus_send((uint8_t)active_host, TAKO_MSG_KBD, k, sizeof k);   // mask mod down
    k[0] = mods;
    bus_send((uint8_t)active_host, TAKO_MSG_KBD, k, sizeof k);   // mask mod up
    static const uint8_t zero[TAKO_KBD_LEN] = {0};
    bus_send((uint8_t)active_host, TAKO_MSG_KBD, zero, sizeof zero);
}

static void hk_command(uint8_t key) {
    int cur = active_host;
    switch (key) {
    case HID_KEY_SEMICOLON: switch_to_host(last_host);                                break;
    case HID_KEY_N:         switch_to_host((cur + 1) % HK_CYCLE_HOSTS);               break;
    case HID_KEY_P:         switch_to_host((cur + HK_CYCLE_HOSTS - 1) % HK_CYCLE_HOSTS); break;
    case HID_KEY_W:
        LOG("[hk] toggle keep-awake on host %d\n", cur + 1);
        bus_send((uint8_t)cur, TAKO_MSG_WAKE, NULL, 0);
        break;
    default:
        if (key >= HID_KEY_1 && key <= HID_KEY_9 && key - HID_KEY_1 < N_HOSTS)
            switch_to_host(key - HID_KEY_1);
        else
            LOG("[hk] cancel (key %02X)\n", key);                 // Esc or unknown
        break;
    }
}

// Returns true if this report was consumed by the hotkey machinery (swallow).
static bool hotkey_consume(const uint8_t *r, uint8_t len, uint32_t now) {
    if (len < 8) return false;                      // not a boot report; forward as-is

    switch (hk_state) {
    case HK_IDLE:
        if (kbd_has(r, HK_PREFIX_KEY) && mods_hyper(r[0])) {
            mask_prefix_on_host(r[0]);
            hk_state = HK_PREFIX_UP;
            hk_deadline = now + HK_TIMEOUT_MS;
            LOG("[hk] prefix\n");
            return true;
        }
        return false;                               // normal typing -> forward

    case HK_PREFIX_UP:
        // Wait for the H to come up; modifiers may stay held (home-row mods
        // release late, and "hold Hyper, tap H, tap n" should work too).
        if (kbd_no_keys(r)) hk_state = HK_AWAIT_CMD;
        return true;

    case HK_AWAIT_CMD:
        if ((int32_t)(now - hk_deadline) >= 0) {    // too slow: give up
            LOG("[hk] timeout\n");
            hk_state = HK_IDLE;
            return false;                           // forward this report normally
        }
        if (kbd_no_keys(r)) return true;            // bare modifiers (home-row rolls): wait
        hk_command(kbd_first_key(r));
        hk_state = kbd_empty(r) ? HK_IDLE : HK_DRAIN;
        return true;

    case HK_DRAIN:
        if (kbd_empty(r)) hk_state = HK_IDLE;        // all keys up -> resume
        return true;                                // swallow the command key's release
    }
    return false;
}

// ------------------------------------------------------------ normalisation --
// The wire carries ONE fixed layout per message type (see tako_proto.h) so an
// emulator can replay a frame without knowing anything about the real device:
//     KBD   : [mods][reserved][k0..k5]
//     MOUSE : [buttons][dx][dy][wheel][pan]
// In boot protocol that's already the layout — we only zero-fill the bytes a
// device leaves off (plenty of mice send 3 bytes and no wheel). In report
// protocol we can at least strip the leading report ID; field widths still vary
// by device, which is why boot protocol is the default.
//
// Normalising the keyboard matters for more than the emulator: the hotkey FSM
// below indexes the boot layout directly, so a stray report ID would shift every
// keycode by one.
static uint8_t hid_normalize(const uint8_t *r, uint8_t len, bool has_report_id,
                             uint8_t *out, uint8_t out_len) {
    if (has_report_id) {                 // byte 0 is the ID, not report data
        if (len == 0) return 0;
        r++; len--;
    }
    memset(out, 0, out_len);
    if (len > out_len) len = out_len;
    memcpy(out, r, len);
    return out_len;
}

// ----------------------------------------------------------- core0 app loop --
#if TAKO_DEBUG
static void log_hex(const char *tag, const uint8_t *d, uint8_t n) {
    printf("%s", tag);
    for (uint8_t i = 0; i < n; i++) printf(" %02X", d[i]);
    printf("\n");
}
// Reports arrive faster than a 115200 console can print them, and a blocked
// core0 backs the queue up. Show the first few after every mount (that's where
// the layout bugs are), then one per half second as a liveness trace.
#define LOG_BURST  8
static uint8_t  log_burst[3];         // indexed by SRC_*
static uint32_t log_last[3];

static bool should_log_report(uint8_t src, uint32_t now) {
    if (src >= 3) return false;
    if (log_burst[src] < LOG_BURST) { log_burst[src]++; return true; }
    if ((uint32_t)(now - log_last[src]) >= 500) { log_last[src] = now; return true; }
    return false;
}
// A freshly mounted device is exactly when the raw bytes matter, so replug or
// hotplug earns a new burst.
static void log_reset_burst(void) { memset(log_burst, 0, sizeof log_burst); }
#endif

// Only a report that changes something is "input" for keep-awake. Some devices
// stream reports while untouched (repeat/idle rate, QMK, RGB boards): counting
// those would keep the reader live forever and every host awake with it.
static uint8_t last_kbd[TAKO_KBD_LEN];
static uint8_t last_buttons;

static void note_activity(uint8_t src, const uint8_t *r, uint32_t now) {
    bool changed;
    if (src == SRC_KBD) {
        changed = memcmp(r, last_kbd, TAKO_KBD_LEN) != 0;
        memcpy(last_kbd, r, TAKO_KBD_LEN);
    } else {                                        // [buttons][dx][dy][wheel][pan]
        changed = r[0] != last_buttons || r[1] || r[2] || r[3] || r[4];
        last_buttons = r[0];
    }
    if (changed) last_input_ms = now;
}

static void handle_report(const evt_t *ev, uint32_t now) {

#if TAKO_DEBUG
    bool verbose = should_log_report(ev->src, now);
    if (verbose) log_hex(ev->src == SRC_KBD ? "[kbd] raw  " : "[mse] raw  ",
                         ev->data, ev->len);
#endif

    if (ev->src == SRC_KBD) {
        uint8_t k[TAKO_KBD_LEN];
        uint8_t n = hid_normalize(ev->data, ev->len, ev->has_report_id, k, sizeof k);
        if (!n) return;
        note_activity(SRC_KBD, k, now);
#if TAKO_DEBUG
        if (verbose) log_hex("[kbd] wire ", k, n);
#endif
        if (hotkey_consume(k, n, now)) return;
        bus_send((uint8_t)active_host, TAKO_MSG_KBD, k, n);
    } else if (ev->src == SRC_MOUSE) {
        uint8_t m[TAKO_MOUSE_LEN];
        uint8_t n = hid_normalize(ev->data, ev->len, ev->has_report_id, m, sizeof m);
        if (!n) return;
        note_activity(SRC_MOUSE, m, now);
#if TAKO_DEBUG
        if (verbose) log_hex("[mse] wire ", m, n);
#endif
        bus_send((uint8_t)active_host, TAKO_MSG_MOUSE, m, n);
    }
}

static void handle_evt(const evt_t *ev, uint32_t now) {
    switch (ev->ev) {
    case EV_REPORT:
        handle_report(ev, now);
        break;
    case EV_MOUNT:
#if TAKO_DEBUG
    {
        static const char *name[] = { "IGNORED", "keyboard", "mouse" };
        LOG("[usb] mount dev=%u itf=%u vid=%04X pid=%04X itf_proto=%u -> %s%s\n",
            ev->dev, ev->inst,
            (unsigned)(ev->data[0] | (ev->data[1] << 8)),
            (unsigned)(ev->data[2] | (ev->data[3] << 8)),
            ev->itf_proto, name[ev->src < 3 ? ev->src : 0],
            ev->has_report_id ? " (report IDs)" : "");
        log_reset_burst();
    }
#endif
        break;
    case EV_UMOUNT:
        LOG("[usb] umount dev=%u itf=%u\n", ev->dev, ev->inst);
        break;
    case EV_DEV_MOUNT:
        // Whole device configured (all interfaces' drivers done). If this line
        // appears with no "[usb] mount" lines, the device has no HID interface
        // we could open; if it never appears, enumeration died before that.
        LOG("[dev] mount dev=%u vid=%04X pid=%04X\n", ev->dev,
            (unsigned)(ev->data[0] | (ev->data[1] << 8)),
            (unsigned)(ev->data[2] | (ev->data[3] << 8)));
        break;
    case EV_DEV_UMOUNT:
        LOG("[dev] umount dev=%u\n", ev->dev);
        break;
    }
}

// ------------------------------------------------- enumeration trace ring ---
// TinyUSB's debug printf (TAKO_USB_TRACE) runs on core1, which must never block.
// It formats into this single-producer (core1) / single-consumer (core0) ring;
// overflow drops text and says so, rather than stalling the USB stack.
#if TAKO_USB_TRACE
#include <stdarg.h>
#define TRACE_RING_SZ 8192u              // power of two
static char              trace_ring[TRACE_RING_SZ];
static volatile uint32_t trace_head, trace_tail;   // head: core1 writes; tail: core0
static volatile bool     trace_dropped;

int tako_trace_printf(const char *fmt, ...) {
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n <= 0) return n;
    if (n >= (int)sizeof line) n = sizeof line - 1;

    uint32_t head = trace_head;
    if (TRACE_RING_SZ - (head - trace_tail) < (uint32_t)n) { trace_dropped = true; return n; }
    for (int i = 0; i < n; i++) trace_ring[(head + i) & (TRACE_RING_SZ - 1)] = line[i];
    __mem_fence_release();
    trace_head = head + n;
    return n;
}

static void trace_drain(void) {
    uint32_t head = trace_head;
    __mem_fence_acquire();
    uint32_t tail = trace_tail;
    // Bounded per pass so the app loop (bus forwarding) keeps running.
    for (int budget = 64; tail != head && budget; budget--, tail++) {
        char c = trace_ring[tail & (TRACE_RING_SZ - 1)];
        if (c != '\r') putchar(c);
    }
    trace_tail = tail;
    if (trace_dropped) { trace_dropped = false; LOG("\n[trace] ...dropped (ring full)\n"); }
}
#else
static inline void trace_drain(void) {}
#endif

static void app_loop(void) {
    for (;;) {
        uint32_t now = to_ms_since_boot(get_absolute_time());

        evt_t ev;
        while (queue_try_remove(&evt_q, &ev))
            handle_evt(&ev, now);
        trace_drain();

        // Tick: always sent, carrying live/idle. A change is announced at once,
        // so keep-awakes stop the moment you go idle and every host falls to its
        // own sleep/lock timer; no ticks at all means the reader is gone.
        bool live = (uint32_t)(now - last_input_ms) < LIVE_TIMEOUT_MS;
        if (live != live_now || (uint32_t)(now - last_tick_ms) >= TICK_PERIOD_MS) {
            if (live != live_now) LOG("[live] %s\n", live ? "active" : "idle");
            live_now = live;
            send_tick();
            last_tick_ms = now;
        }
        // off = nothing enumerated on the host port; blink = mounted+idle; solid = mounted+live
        gpio_put(LED_PIN, (mounted_count > 0) && (live || ((now / 300) & 1)));

        sleep_us(200);
    }
}

// ---------------------------------------------------- core1: USB host stack --
void core1_main(void) {
    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp = PIN_USB_DP;
    tuh_configure(PIO_USB_RHPORT, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);
    // Every boot-capable interface (keyboard AND mouse) is put in this protocol
    // by TinyUSB while it's configured, in sequence — the safe place to do it.
    // It's TinyUSB's default already; stated explicitly because the report
    // layouts in tako_proto.h depend on it. Report protocol would need per-device
    // parsing (16-bit axes, report IDs) that the forwarding path doesn't do.
    tuh_hid_set_default_protocol(HID_PROTOCOL_BOOT);
    tuh_init(PIO_USB_RHPORT);
#if USE_SECOND_PORT
    pio_usb_host_add_port(PIN_USB_DP2, PIO_USB_PINOUT_DPDM);
#endif
    for (;;) tuh_task();
}

// TinyUSB host HID callbacks (run on core1) -----------------------------------
// NOTE: no logging here — see the header comment. Push an event to core0.

// Decide what an interface is. bInterfaceProtocol is authoritative when the
// device declares the boot subclass; plenty of mice and nearly every "gaming"
// peripheral don't, and report NONE — for those, ask the report descriptor.
static uint8_t classify(uint8_t dev, uint8_t inst, uint8_t const *desc,
                        uint16_t desc_len, bool *has_report_id) {
    *has_report_id = false;

    switch (tuh_hid_interface_protocol(dev, inst)) {
    case HID_ITF_PROTOCOL_KEYBOARD: return SRC_KBD;    // boot: no report ID
    case HID_ITF_PROTOCOL_MOUSE:    return SRC_MOUSE;  // boot: no report ID
    default: break;
    }

    tuh_hid_report_info_t info[8];
    uint8_t n = tuh_hid_parse_report_descriptor(info, 8, desc, desc_len);
    for (uint8_t i = 0; i < n; i++) {
        if (info[i].usage_page != HID_USAGE_PAGE_DESKTOP) continue;
        if (info[i].usage == HID_USAGE_DESKTOP_MOUSE ||
            info[i].usage == HID_USAGE_DESKTOP_POINTER) {
            *has_report_id = (info[i].report_id != 0);
            return SRC_MOUSE;
        }
        if (info[i].usage == HID_USAGE_DESKTOP_KEYBOARD) {
            *has_report_id = (info[i].report_id != 0);
            return SRC_KBD;
        }
    }
    return SRC_IGNORE;
}

void tuh_hid_mount_cb(uint8_t dev, uint8_t inst,
                      uint8_t const *desc, uint16_t desc_len) {
    bool rid = false;
    uint8_t src = classify(dev, inst, desc, desc_len, &rid);
    uint8_t itf_proto = tuh_hid_interface_protocol(dev, inst);

    hid_itf_t *slot = itf_slot(dev, inst);
    if (slot) { slot->src = src; slot->has_report_id = rid; }

    // NO control transfers in here (no tuh_hid_set_protocol etc.). This callback
    // runs mid-enumeration: as soon as it returns, TinyUSB configures the NEXT
    // interface over the same control pipe, and if we've grabbed it that request
    // fails silently and every later interface never mounts. (That's how a
    // Logitech receiver ends up with a working keyboard itf and no mouse.)
    // Boot protocol is requested by TinyUSB itself during configuration — see
    // tuh_hid_set_default_protocol() in core1_main.

    evt_t ev = { .ev = EV_MOUNT, .src = src, .dev = dev, .inst = inst,
                 .itf_proto = itf_proto, .has_report_id = rid, .len = 4 };
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev, &vid, &pid);
    ev.data[0] = (uint8_t)vid; ev.data[1] = (uint8_t)(vid >> 8);
    ev.data[2] = (uint8_t)pid; ev.data[3] = (uint8_t)(pid >> 8);
    queue_try_add(&evt_q, &ev);

    if (src == SRC_IGNORE) return;      // don't poll what we won't forward
    mounted_count++;
    tuh_hid_receive_report(dev, inst);  // arm first report
}

// Device-level (not per-interface) — fires once enumeration fully completes.
void tuh_mount_cb(uint8_t dev) {
    evt_t ev = { .ev = EV_DEV_MOUNT, .dev = dev, .len = 4 };
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev, &vid, &pid);
    ev.data[0] = (uint8_t)vid; ev.data[1] = (uint8_t)(vid >> 8);
    ev.data[2] = (uint8_t)pid; ev.data[3] = (uint8_t)(pid >> 8);
    queue_try_add(&evt_q, &ev);
}

void tuh_umount_cb(uint8_t dev) {
    evt_t ev = { .ev = EV_DEV_UMOUNT, .dev = dev };
    queue_try_add(&evt_q, &ev);
}

void tuh_hid_umount_cb(uint8_t dev, uint8_t inst) {
    hid_itf_t *slot = itf_slot(dev, inst);
    if (slot && slot->src != SRC_IGNORE && mounted_count > 0) mounted_count--;
    if (slot) { slot->src = SRC_IGNORE; slot->has_report_id = false; }

    evt_t ev = { .ev = EV_UMOUNT, .dev = dev, .inst = inst };
    queue_try_add(&evt_q, &ev);
}

void tuh_hid_report_received_cb(uint8_t dev, uint8_t inst,
                                uint8_t const *report, uint16_t len) {
    hid_itf_t *slot = itf_slot(dev, inst);
    if (slot && slot->src != SRC_IGNORE) {
        evt_t ev = { .ev = EV_REPORT, .src = slot->src, .dev = dev, .inst = inst,
                     .has_report_id = slot->has_report_id };
        ev.len = (len > TAKO_MAX_PAYLOAD) ? TAKO_MAX_PAYLOAD : (uint8_t)len;
        memcpy(ev.data, report, ev.len);
        queue_try_add(&evt_q, &ev);     // drop if full (never should be)
    }
    tuh_hid_receive_report(dev, inst);  // MUST re-arm or reports stop
}

// ----------------------------------------------------------------- main ------
int main(void) {
    // Pico-PIO-USB needs a multiple of 120 MHz. 240 MHz shortens the CPU path
    // between our TX EOP and arming the receiver, which matters for devices that
    // answer very fast (RP2040 hardware) — see TAKO_SYS_KHZ in CMakeLists.txt.
    // 240 MHz is an overclock: give the core a little more voltage first.
#if TAKO_SYS_KHZ > 133000
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(2);
#endif
    set_sys_clock_khz(TAKO_SYS_KHZ, true);
    stdio_init_all();
    debug_console_init();                                     // PIO1 UART TX on GP14

    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, GPIO_OUT);

    // Inter-Pico bus (TX only in v1).
    uart_init(BUS_UART, BUS_BAUD);
    gpio_set_function(BUS_TX_PIN, GPIO_FUNC_UART);
    uart_set_format(BUS_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BUS_UART, true);

    queue_init(&evt_q, sizeof(evt_t), 64);

    multicore_reset_core1();
    multicore_launch_core1(core1_main);                       // USB host on core1

    LOG("\n[tako] reader up — PIO-USB D+ GP%d%s, bus GP%d @ %d baud\n",
        PIN_USB_DP, USE_SECOND_PORT ? " + GP2" : " (single port)",
        BUS_TX_PIN, BUS_BAUD);

    last_input_ms = to_ms_since_boot(get_absolute_time());
    send_tick();                                              // announce initial active host (0)
    app_loop();                                               // never returns
}
