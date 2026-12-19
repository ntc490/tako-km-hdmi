// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// reader.c — Tako reader Pico (the brain)
//
// Responsibilities (see docs/firmware.md):
//   - USB HOST for the real keyboard + trackball (Pico-PIO-USB)
//   - detect the switch hotkey and change the active host
//   - forward HID reports to the ACTIVE emulator over the 1-wire UART bus
//   - broadcast a periodic tick: who's selected + whether input is recent (keep-awake)
//   - Sumi link: receive app messages on the return lines (one per emulator),
//     hold the desk clipboard slot, and catch Hyper+C / Hyper+V
//
//   - HDMI matrix and desk modes (matrix.c): Hyper+H m, then w / t / m / r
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
#include "pico/bootrom.h"
#include "pico/util/queue.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"

#include "pio_usb.h"
#include "tusb.h"

#include "tako_proto.h"
#include "tako_host_proto.h"
#include "uart_rx.pio.h"
#include "matrix.h"
#include "sound.h"
#include "stats.h"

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

// Return lines, emulator -> reader, one per emulator (same baud as the bus).
// Address 0 uses UART1's RX; the rest are PIO1 receivers (PIO0 is PIO-USB's).
#define RET0_PIN           9          // GP9 = UART1 RX
static const uint ret_pin[4] = { 9, 10, 11, 15 };

#define LED_PIN            25         // off=no USB device / blink=mounted idle / solid=mounted+live
// UART0 (GP12/GP13) is the HDMI matrix link: matrix.c.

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
//          h / l -> the host on the screen to the left / right (also ← / →),
//                   in the current desk mode (matrix_screen_neighbor)
//          w     -> toggle keep-awake for the current host (its emulator stores it)
//          s     -> sound feedback on / off (sound.c)
//          m     -> desk-mode menu, then: w work, t thinkpad, m mac-mini,
//                   r re-link the central display (matrix.c)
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
    bool    mounted;        // between mount and umount (src may still be IGNORE)
    uint8_t itf_proto;      // HID_ITF_PROTOCOL_*
    uint16_t vid, pid;      // for the log and DP HID LIST
    volatile uint32_t empty, reports;   // core1 counts since mount, core0 logs (empty_task)
} hid_itf_t;

// Since-boot counters for DP diagnostics (DIAG_*). Written by core1, read by core0.
static volatile uint32_t diag_evt_drops, diag_failed_polls, diag_kbd_reports, diag_mouse_reports;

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
    uint8_t data[16];                // EV_REPORT: raw report. EV_MOUNT: vid/pid.
} evt_t;

static queue_t   evt_q;              // core1 (USB) -> core0 (app)
static int       active_host = 0;
static uint32_t  last_input_ms = 0;
static uint32_t  last_tick_ms  = 0;
static volatile int mounted_count = 0;   // HID interfaces we're listening to (for the LED)

// ----------------------------------------------------------------------- bus --
static uint8_t host_kbd[N_HOSTS][TAKO_KBD_LEN];    // last keyboard report each host got
static uint8_t input_seq[N_HOSTS];                 // next KBD/MOUSE seq per emulator

static void bus_send(uint8_t addr, uint8_t type, const uint8_t *payload, uint8_t len) {
    if (len > TAKO_MAX_PAYLOAD) len = TAKO_MAX_PAYLOAD;
    if (type == TAKO_MSG_KBD && addr < N_HOSTS) {
        memset(host_kbd[addr], 0, TAKO_KBD_LEN);
        memcpy(host_kbd[addr], payload, len < TAKO_KBD_LEN ? len : TAKO_KBD_LEN);
    }
    // KBD/MOUSE: the report at its fixed length, then a seq so the emulator can
    // count frames it missed. 0 only on the first frame after boot (the emulator
    // restarts its count); then 1..255.
    uint8_t in[TAKO_KBD_LEN + 1];
    if ((type == TAKO_MSG_KBD || type == TAKO_MSG_MOUSE) && addr < N_HOSTS) {
        uint8_t fixed = type == TAKO_MSG_KBD ? TAKO_KBD_LEN : TAKO_MOUSE_LEN;
        memset(in, 0, sizeof in);
        memcpy(in, payload, len < fixed ? len : fixed);
        in[fixed] = input_seq[addr];
        input_seq[addr] = input_seq[addr] == 255 ? 1 : (uint8_t)(input_seq[addr] + 1);
        payload = in;
        len = (uint8_t)(fixed + 1);
    }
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
static bool desk_dirty;                    // active host changed: send HM_DESK

static uint32_t switch_ms;                   // when the keyboard last changed hosts (for the log)

static void switch_to_host(int k) {
    if (k < 0 || k >= N_HOSTS) return;
    if (k == active_host) {                  // "you're already on k"
        sound_play(SND_HERE, k);
        return;
    }
    sound_play(SND_HOST, k);

    // Release any held keys/buttons on the host we're leaving, so nothing sticks.
    static const uint8_t zero_kbd[TAKO_KBD_LEN]   = {0};
    static const uint8_t zero_mouse[TAKO_MOUSE_LEN] = {0};
    bus_send((uint8_t)active_host, TAKO_MSG_KBD,   zero_kbd,   sizeof zero_kbd);
    bus_send((uint8_t)active_host, TAKO_MSG_MOUSE, zero_mouse, sizeof zero_mouse);

    LOG("[hk] switch host %d -> %d\n", active_host + 1, k + 1);
    last_host = active_host;
    active_host = k;
    switch_ms = to_ms_since_boot(get_absolute_time());
    memset(host_kbd[k], 0xFF, TAKO_KBD_LEN);  // unknown: the first report always goes through
    send_tick();   // tell emulators who's selected now — don't wait for the periodic tick
    desk_dirty = true;                       // and the apps (send_desk is defined later)
    // KM only. HDMI matrix routing is a separate, user-driven hotkey (future).
}

// ------------------------------------------------------------- return lines --
// Bytes from the emulators arrive in interrupt handlers and are parsed in the
// app loop. The PIO RX FIFOs hold only 8 bytes (80 us), and the app loop blocks
// in bus_send() for up to ~0.7 ms per frame, so nothing here may be polled.
#define RX_RING 512                                    // power of two
static volatile uint8_t  rx_ring[N_HOSTS][RX_RING];
static volatile uint16_t rx_head[N_HOSTS];
static uint16_t          rx_tail[N_HOSTS];
static volatile uint32_t rx_overflow[N_HOSTS];
static PIO  ret_pio = pio1;
static int  ret_sm[N_HOSTS] = { -1, -1, -1, -1 };      // [0] unused: UART1

static inline void rx_put(int line, uint8_t c) {
    uint16_t h = rx_head[line];
    if ((uint16_t)(h - rx_tail[line]) >= RX_RING) { rx_overflow[line]++; return; }
    rx_ring[line][h & (RX_RING - 1)] = c;
    rx_head[line] = h + 1;
}

static void uart1_rx_isr(void) {
    while (uart_is_readable(BUS_UART)) rx_put(0, (uint8_t)uart_getc(BUS_UART));
}

static void pio_rx_isr(void) {
    for (int i = 1; i < N_HOSTS; i++) {
        uint8_t c;
        if (ret_sm[i] < 0) continue;
        while (uart_rx_program_getc(ret_pio, (uint)ret_sm[i], &c)) rx_put(i, c);
    }
}

// After set_sys_clock_khz() and debug_console_init() (which shares PIO1).
static void return_lines_init(void) {
    gpio_set_function(RET0_PIN, GPIO_FUNC_UART);
    gpio_pull_up(RET0_PIN);
    irq_set_exclusive_handler(UART1_IRQ, uart1_rx_isr);
    irq_set_priority(UART1_IRQ, PICO_HIGHEST_IRQ_PRIORITY);
    irq_set_enabled(UART1_IRQ, true);
    uart_set_irq_enables(BUS_UART, true, false);

    if (!pio_can_add_program(ret_pio, &uart_rx_program)) { LOG("[ret] no PIO1 space\n"); return; }
    uint offset = pio_add_program(ret_pio, &uart_rx_program);
    uint32_t mask = 0;
    for (int i = 1; i < N_HOSTS; i++) {
        ret_sm[i] = pio_claim_unused_sm(ret_pio, false);
        if (ret_sm[i] < 0) { LOG("[ret] no PIO1 SM for host %d\n", i + 1); continue; }
        uart_rx_program_init(ret_pio, (uint)ret_sm[i], offset, ret_pin[i], BUS_BAUD);
        mask |= 1u << (pis_sm0_rx_fifo_not_empty + ret_sm[i]);
    }
    irq_set_exclusive_handler(PIO1_IRQ_1, pio_rx_isr);
    irq_set_priority(PIO1_IRQ_1, PICO_HIGHEST_IRQ_PRIORITY);
    pio_set_irq1_source_mask_enabled(ret_pio, mask, true);
    irq_set_enabled(PIO1_IRQ_1, true);
}

// ------------------------------------------------------------- Sumi link ----
// Messages to and from the Sumi app on each host (tako_host_proto.h). The reader
// holds one desk clipboard slot in RAM: Hyper+C asks the active host's app to
// upload its clipboard, Hyper+V asks it to download the slot, set its clipboard
// and request the paste chord, which the reader then types.
static uint32_t app_seen_ms[N_HOSTS];          // last HELLO from each host's app
static uint8_t  app_os[N_HOSTS];               // its OS letter from HELLO ('L', 'M', 'W')

static bool app_present(int host, uint32_t now) {
    return app_seen_ms[host] && (uint32_t)(now - app_seen_ms[host]) < HM_APP_TIMEOUT_MS;
}

// One DP message (protocol/spec.md) to one app, or TAKO_ADDR_BROADCAST.
static void dp_send(uint8_t addr, uint8_t feat, uint8_t cmd, uint8_t seq, uint8_t flags,
                    const uint8_t *pl, uint8_t len) {
    uint8_t m[DP_HDR_LEN + HM_MAX_PAYLOAD] = { feat, cmd, seq, flags, len };
    if (len > HM_MAX_PAYLOAD) return;
    if (len) memcpy(&m[DP_HDR_LEN], pl, len);
    bus_send(addr, TAKO_MSG_HOST, m, (uint8_t)(DP_HDR_LEN + len));
}

// A reply to request seq, or (seq 0) the same message as an event.
static void answer(uint8_t addr, uint8_t feat, uint8_t cmd, uint8_t seq, bool more,
                   const uint8_t *pl, uint8_t len) {
    uint8_t f = seq ? (uint8_t)(DP_F_REPLY | (more ? DP_F_MORE : 0)) : DP_F_EVENT;
    dp_send(addr, feat, cmd, seq, f, pl, len);
}

static void reply_ok(int host, uint8_t feat, uint8_t cmd, uint8_t seq) {
    if (seq) dp_send((uint8_t)host, feat, cmd, seq, DP_F_REPLY, NULL, 0);
}

static void reply_err(int host, uint8_t feat, uint8_t cmd, uint8_t seq, uint8_t code) {
    if (seq) dp_send((uint8_t)host, feat, cmd, seq, DP_F_REPLY | DP_F_ERROR, &code, 1);
}

static void send_desk(uint8_t addr, uint8_t seq);           // desk-mode section, below
static void send_hosts(uint8_t addr, uint8_t seq, uint32_t now);   // keep-awake section, below

// Bootloader on request from Sumi (DP core BOOTLOADER), for flashing without
// reaching the BOOTSEL buttons. Delayed so the reply reaches the app and the
// sound plays before the target goes quiet.
#define BOOT_DELAY_MS  400
static int      boot_target = -1;          // emulator index, HM_BOOT_READER, or -1
static uint32_t boot_at;

static void boot_task(uint32_t now) {
    if (boot_target < 0 || (int32_t)(now - boot_at) < 0) return;
    int t = boot_target;
    boot_target = -1;
    if (t != HM_BOOT_READER) {
        LOG("[boot] emulator %d -> bootloader\n", t + 1);
        bus_send((uint8_t)t, TAKO_MSG_BOOT, (const uint8_t *)TAKO_BOOT_MAGIC, 4);
        return;
    }
    LOG("[boot] reader -> bootloader\n");
    static const uint8_t zero_kbd[TAKO_KBD_LEN] = {0};   // nothing stays held on the host
    bus_send((uint8_t)active_host, TAKO_MSG_KBD, zero_kbd, sizeof zero_kbd);
    busy_wait_ms(20);                      // let the bus and the log drain
    reset_usb_boot(0, 0);                  // doesn't return
}

// The slot. Replaced by every upload; never written to flash.
static uint8_t  slot[TAKO_SLOT_MAX];
static bool     slot_valid;
static uint32_t slot_id, slot_size, slot_crc, slot_text_len, slot_ms;
static uint8_t  slot_format, slot_origin;
static int      up_host = -1;                  // upload in progress from this host
static uint8_t  up_seq;                        // its BEGIN's seq: the one reply uses it
static uint32_t up_got;

static void send_slot(uint8_t addr, uint8_t seq, uint32_t now) {
    uint8_t p[22] = {0};
    if (slot_valid) {
        dp_put32(&p[0], slot_id);
        dp_put32(&p[4], slot_size);
        dp_put32(&p[8], slot_crc);
        p[12] = slot_format;
        dp_put32(&p[13], slot_text_len);
        p[17] = slot_origin;
        dp_put32(&p[18], (now - slot_ms) / 1000u);
    }
    answer(addr, DP_FEAT_CLIP, DP_CLIP_GET, seq, false, p, sizeof p);
}

// Downloads: one chunk every DL_PERIOD_US, round-robin over hosts, so the bus
// never outruns an emulator's USB IN endpoint (one 64-byte report per ms).
#define DL_PERIOD_US 2000
static bool     dl_active[N_HOSTS];
static uint8_t  dl_seq[N_HOSTS];               // the FETCH being answered
static uint32_t dl_off[N_HOSTS];
static uint64_t dl_next_us;

static void download_task(void) {
    uint64_t t = time_us_64();
    if (t < dl_next_us) return;
    static int rr;
    for (int k = 0; k < N_HOSTS; k++) {
        int h = (rr + k) % N_HOSTS;
        if (!dl_active[h]) continue;
        if (!slot_valid) { dl_active[h] = false; continue; }   // slot replaced mid-way
        uint8_t p[4 + HM_CHUNK];
        uint32_t n = slot_size - dl_off[h];
        if (n > HM_CHUNK) n = HM_CHUNK;
        dp_put32(p, dl_off[h]);
        memcpy(&p[4], &slot[dl_off[h]], n);
        dl_off[h] += n;
        answer((uint8_t)h, DP_FEAT_CLIP, DP_CLIP_FETCH, dl_seq[h], dl_off[h] < slot_size,
               p, (uint8_t)(4 + n));
        if (dl_off[h] >= slot_size) {
            dl_active[h] = false;
            LOG("[clip] host %d downloaded %lu bytes\n", h + 1, (unsigned long)slot_size);
        }
        rr = h + 1;
        dl_next_us = t + DL_PERIOD_US;
        return;
    }
}

// ---- pedometer: STATS and paced HISTORY (stats.c) ------------------------------
static void send_stats(uint8_t host, uint8_t seq) {
    for (int first = 0; first < N_HOSTS; first += HM_STATS_PER_MSG) {
        uint8_t p[14 + HM_STATS_PER_MSG * 16];
        dp_put32(&p[0], stats_boot_id());
        dp_put32(&p[4], stats_minute());
        dp_put32(&p[8], to_ms_since_boot(get_absolute_time()) / 1000u);
        p[12] = (uint8_t)first;
        p[13] = HM_STATS_PER_MSG;
        for (int i = 0; i < HM_STATS_PER_MSG; i++) {
            const stats_totals_t *t = stats_totals(first + i);
            uint8_t *e = &p[14 + i * 16];
            dp_put32(&e[0], t->keys);
            dp_put32(&e[4], t->clicks);
            dp_put32(&e[8], t->wheel);
            dp_put32(&e[12], t->motion);
        }
        answer(host, DP_FEAT_PEDOMETER, DP_PED_STATS, seq,
               first + HM_STATS_PER_MSG < N_HOSTS, p, sizeof p);
    }
}

// One history transfer at a time; it shares the bus with clip downloads, so it
// only sends while none is running, at the same pace.
static int      hist_host = -1;
static uint8_t  hist_seq;static uint32_t hist_minute;            // next minute to look at
static int      hist_next_h;            // next host within that minute
static uint64_t hist_next_us;

static void history_task(void) {
    if (hist_host < 0) return;
    for (int h = 0; h < N_HOSTS; h++) if (dl_active[h]) return;
    uint64_t t = time_us_64();
    if (t < hist_next_us) return;
    hist_next_us = t + DL_PERIOD_US;

    uint8_t p[6 + HM_HIST_PER_MSG * HM_HIST_ENTRY];
    uint8_t n = 0;
    bool done = false;
    while (n < HM_HIST_PER_MSG) {
        uint16_t keys[STATS_HOSTS], clicks[STATS_HOSTS];
        uint32_t m = hist_minute;
        if (!stats_next_minute(&m, keys, clicks)) { done = true; break; }
        if (m != hist_minute) { hist_minute = m; hist_next_h = 0; }
        for (; hist_next_h < STATS_HOSTS && n < HM_HIST_PER_MSG; hist_next_h++) {
            if (!keys[hist_next_h] && !clicks[hist_next_h]) continue;
            uint8_t *e = &p[6 + n++ * HM_HIST_ENTRY];
            dp_put32(e, m);
            e[4] = (uint8_t)hist_next_h;
            e[5] = (uint8_t)keys[hist_next_h];   e[6] = (uint8_t)(keys[hist_next_h] >> 8);
            e[7] = (uint8_t)clicks[hist_next_h]; e[8] = (uint8_t)(clicks[hist_next_h] >> 8);
        }
        if (hist_next_h >= STATS_HOSTS) { hist_minute++; hist_next_h = 0; }
    }
    dp_put32(p, stats_boot_id());
    p[4] = done ? HIST_DONE : 0;
    p[5] = n;
    answer((uint8_t)hist_host, DP_FEAT_PEDOMETER, DP_PED_HISTORY, hist_seq, !done,
           p, (uint8_t)(6 + n * HM_HIST_ENTRY));
    if (done) hist_host = -1;
}

// Paste: Hyper+V sends PASTE_REQUEST; the app answers with INJECT once its
// clipboard is set. Only that host, only within PASTE_WINDOW_MS, only a paste
// chord: the vendor interface must never become a general keystroke injector.
// Holding Hyper and tapping V pastes once per tap: each tap grants one INJECT.
#define PASTE_WINDOW_MS 5000
#define PASTE_MAX_QUEUED 8
static int      paste_host = -1;
static uint8_t  paste_credits;                 // INJECTs still allowed for paste_host
static uint32_t paste_deadline;
static int      inj_host = -1;                 // chord(s) waiting to be typed
static uint8_t  inj_mods, inj_key, inj_count;
static uint32_t inj_deadline, inj_next;       // inj_next: spacing between chords

// Type-out: Hyper+V on a host without Sumi types the slot as keystrokes, if
// it's an HF_TEXT_ASCII clip. US layout: the host must be on a US layout with
// any IME off. Each character is a press report then a release report,
// TYPE_STEP_MS apart (~250 chars/s); a new physical key press stops it.
#define TYPE_STEP_MS 2
static const uint8_t ascii_kc[128][2] = { HID_ASCII_TO_KEYCODE };
static int      to_host = -1;                  // typing into this host
static uint32_t to_pos, to_next;
static bool     to_key_down;

static bool slot_typeable(void) {
    return slot_valid && slot_format == HF_TEXT_ASCII && slot_size <= TAKO_TYPEOUT_MAX;
}

static void typeout_stop(const char *why) {
    if (to_host < 0) return;
    if (to_key_down) {                         // never leave a key held on the host
        static const uint8_t zero[TAKO_KBD_LEN] = {0};
        bus_send((uint8_t)to_host, TAKO_MSG_KBD, zero, sizeof zero);
    }
    LOG("[clip] type-out on host %d %s at %lu/%lu\n", to_host + 1, why,
        (unsigned long)to_pos, (unsigned long)slot_size);
    to_host = -1;
    to_key_down = false;
}

static void typeout_start(int host, uint32_t now) {
    typeout_stop("restarted");
    to_host = host;
    to_pos = 0;
    to_key_down = false;
    to_next = now;
    LOG("[clip] typing %lu chars on host %d\n", (unsigned long)slot_size, host + 1);
}

static void typeout_task(uint32_t now) {
    if (to_host < 0 || (int32_t)(now - to_next) < 0) return;
    if (!slot_typeable()) { typeout_stop("stopped: slot changed"); return; }
    uint8_t k[TAKO_KBD_LEN] = {0};
    if (to_key_down) {                         // release the previous character
        bus_send((uint8_t)to_host, TAKO_MSG_KBD, k, sizeof k);
        to_key_down = false;
        to_next = now + TYPE_STEP_MS;
        if (to_pos >= slot_size) typeout_stop("done");
        return;
    }
    while (to_pos < slot_size) {
        uint8_t c = slot[to_pos++];
        bool ok = (c >= 0x20 && c < 0x7F) || c == '\n' || c == '\t';
        if (!ok || !ascii_kc[c][1]) continue;  // \r and anything unexpected: skip
        k[0] = ascii_kc[c][0] ? KEYBOARD_MODIFIER_LEFTSHIFT : 0;
        k[2] = ascii_kc[c][1];
        bus_send((uint8_t)to_host, TAKO_MSG_KBD, k, sizeof k);
        to_key_down = true;
        to_next = now + TYPE_STEP_MS;
        return;
    }
    typeout_stop("done");
}

static bool paste_chord_ok(uint8_t mods, uint8_t key) {
    switch (key) {
    case HID_KEY_V:
        return mods == KEYBOARD_MODIFIER_LEFTGUI ||                              // macOS
               mods == KEYBOARD_MODIFIER_LEFTCTRL ||                             // Linux/Windows
               mods == (KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_LEFTSHIFT); // terminals
    case HID_KEY_Y:      return mods == KEYBOARD_MODIFIER_LEFTCTRL;              // Emacs yank
    case HID_KEY_INSERT: return mods == KEYBOARD_MODIFIER_LEFTSHIFT;             // Shift+Insert
    default:             return false;
    }
}

static void send_diag(uint8_t host, uint8_t seq, uint32_t now);       // below
static void send_emulators(uint8_t host, uint8_t seq, uint32_t now);  // below
static void send_hid_list(uint8_t host, uint8_t seq);                  // below

static void send_hello(int host, uint8_t seq) {
    static const uint8_t feats[] = TAKO_FEATURES;
    uint8_t p[11 + sizeof feats] = { DP_PROTO_VERSION, HM_REPORT_LEN,
                                     TAKO_FW_MAJOR, TAKO_FW_MINOR, TAKO_FW_PATCH };
    dp_put32(&p[5], TAKO_FW_BUILD);
    p[9] = sizeof feats / 2;
    memcpy(&p[10], feats, sizeof feats);
    answer((uint8_t)host, DP_FEAT_CORE, DP_CORE_HELLO, seq, false, p, (uint8_t)(10 + sizeof feats));
}

static void core_msg(int host, uint8_t cmd, uint8_t seq, const uint8_t *p, uint8_t n, uint32_t now) {
    switch (cmd) {
    case DP_CORE_HELLO: {
        bool was = app_present(host, now);
        app_seen_ms[host] = now ? now : 1;
        app_os[host] = n > 1 ? p[1] : 0;
        if (!was) LOG("[sumi] app up on host %d (proto %u, os %c)\n", host + 1,
                      n > 0 ? p[0] : 0, n > 1 && p[1] ? p[1] : '?');
        send_hello(host, seq);
        // New to us (an app started, or this reader just booted under a running
        // one, which the app can't tell): send what it shows. A starting app
        // also asks for it.
        if (was) break;
        send_slot((uint8_t)host, 0, now);
        send_desk((uint8_t)host, 0);
        send_hosts((uint8_t)host, 0, now);
        break;
    }
    case DP_CORE_PING:                         // normally the emulator answers this
        answer((uint8_t)host, DP_FEAT_CORE, DP_CORE_PING, seq, false, p, n);
        break;
    case DP_CORE_INFO: {
        static const char name[] = "Tako";
        answer((uint8_t)host, DP_FEAT_CORE, DP_CORE_INFO, seq, false,
               (const uint8_t *)name, sizeof name - 1);
        break;
    }
    case DP_CORE_BOOTLOADER: {
        if (n < 5 || memcmp(&p[1], DP_BOOT_MAGIC, 4) ||
            !(p[0] < N_HOSTS || p[0] == HM_BOOT_READER)) {
            reply_err(host, DP_FEAT_CORE, cmd, seq, DP_E_BAD_ARGS);
            break;
        }
        if (boot_target >= 0) { reply_err(host, DP_FEAT_CORE, cmd, seq, DP_E_BUSY); break; }
        boot_target = p[0];
        boot_at = now + BOOT_DELAY_MS;
        sound_play(SND_BOOT, 0);
        LOG("[sumi] host %d asks: %s %d to the bootloader\n", host + 1,
            p[0] == HM_BOOT_READER ? "reader" : "emulator", p[0] == HM_BOOT_READER ? 0 : p[0] + 1);
        reply_ok(host, DP_FEAT_CORE, cmd, seq);
        break;
    }
    default:
        reply_err(host, DP_FEAT_CORE, cmd, seq, DP_E_UNKNOWN_COMMAND);
    }
}

static void clip_msg(int host, uint8_t cmd, uint8_t seq, const uint8_t *p, uint8_t n, uint32_t now) {
    switch (cmd) {
    case DP_CLIP_GET:
        send_slot((uint8_t)host, seq, now);
        break;
    case DP_CLIP_BEGIN: {
        if (n < 17) { reply_err(host, DP_FEAT_CLIP, cmd, seq, DP_E_BAD_ARGS); return; }
        uint32_t size = dp_get32(&p[4]);
        if (size == 0 || size > TAKO_SLOT_MAX) {
            reply_err(host, DP_FEAT_CLIP, cmd, seq, DP_E_TOO_BIG);
            sound_play(SND_COPY_FAIL, 0);
            return;
        }
        for (int h = 0; h < N_HOSTS; h++) dl_active[h] = false;
        typeout_stop("stopped: new upload");
        slot_valid    = false;
        slot_id       = dp_get32(&p[0]);
        slot_size     = size;
        slot_crc      = dp_get32(&p[8]);
        slot_format   = p[12];
        slot_text_len = dp_get32(&p[13]);
        up_host = host;
        up_seq  = seq;
        up_got  = 0;
        break;
    }
    case DP_CLIP_DATA: {                       // no reply of its own: BEGIN's comes at the end
        if (n < 4 || host != up_host) return;
        uint32_t off = dp_get32(p), cnt = n - 4u;
        if (off != up_got || up_got + cnt > slot_size) {
            LOG("[clip] upload from host %d broke at %lu\n", host + 1, (unsigned long)up_got);
            up_host = -1;
            reply_err(host, DP_FEAT_CLIP, DP_CLIP_BEGIN, up_seq, DP_E_BAD_DATA);
            sound_play(SND_COPY_FAIL, 0);
            return;
        }
        memcpy(&slot[off], &p[4], cnt);
        up_got += cnt;
        if (up_got < slot_size) return;
        up_host = -1;
        if (hm_crc32(0, slot, slot_size) != slot_crc) {
            LOG("[clip] upload from host %d: CRC mismatch\n", host + 1);
            reply_err(host, DP_FEAT_CLIP, DP_CLIP_BEGIN, up_seq, DP_E_BAD_DATA);
            sound_play(SND_COPY_FAIL, 0);
            return;
        }
        slot_valid  = true;
        slot_origin = (uint8_t)host;
        slot_ms     = now;
        LOG("[clip] slot <- host %d: %lu bytes (%lu chars)\n", host + 1,
            (unsigned long)slot_size, (unsigned long)slot_text_len);
        reply_ok(host, DP_FEAT_CLIP, DP_CLIP_BEGIN, up_seq);
        sound_play(SND_COPY_OK, 0);
        send_slot(TAKO_ADDR_BROADCAST, 0, now);
        break;
    }
    case DP_CLIP_FETCH:
        if (n < 4 || !slot_valid || dp_get32(p) != slot_id) {
            reply_err(host, DP_FEAT_CLIP, cmd, seq, DP_E_NOT_FOUND);
            return;
        }
        dl_off[host] = 0;
        dl_seq[host] = seq;
        dl_active[host] = true;
        break;
    case DP_CLIP_CLEAR:
        slot_valid = false;
        LOG("[clip] slot cleared by host %d\n", host + 1);
        reply_ok(host, DP_FEAT_CLIP, cmd, seq);
        send_slot(TAKO_ADDR_BROADCAST, 0, now);
        break;
    case DP_CLIP_INJECT:
        if (n < 2 || host != paste_host || !paste_credits ||
            (int32_t)(now - paste_deadline) >= 0 || !paste_chord_ok(p[0], p[1])) {
            LOG("[clip] inject refused from host %d\n", host + 1);
            reply_err(host, DP_FEAT_CLIP, cmd, seq, DP_E_REFUSED);
            return;
        }
        paste_credits--;
        if (inj_host == host && inj_mods == p[0] && inj_key == p[1]) {
            if (inj_count < PASTE_MAX_QUEUED) inj_count++;
        } else {
            inj_host  = host;
            inj_mods  = p[0];
            inj_key   = p[1];
            inj_count = 1;
        }
        inj_deadline = now + 3000;
        reply_ok(host, DP_FEAT_CLIP, cmd, seq);
        break;
    default:
        reply_err(host, DP_FEAT_CLIP, cmd, seq, DP_E_UNKNOWN_COMMAND);
    }
}

// One DP message from host's app (protocol/spec.md). Replies go back to it.
static void host_msg(int host, const uint8_t *m, uint8_t len, uint32_t now) {
    if (len < DP_HDR_LEN || DP_HDR_LEN + m[DP_LEN] > len) return;
    uint8_t feat = m[DP_FEATURE], cmd = m[DP_COMMAND], seq = m[DP_SEQ], n = m[DP_LEN];
    const uint8_t *p = &m[DP_HDR_LEN];
    if (m[DP_FLAGS] & (DP_F_REPLY | DP_F_EVENT)) return;   // apps only send requests

#define ARGS(k) if (n < (k)) { reply_err(host, feat, cmd, seq, DP_E_BAD_ARGS); return; }
    switch (feat) {
    case DP_FEAT_CORE:
        core_msg(host, cmd, seq, p, n, now);
        return;
    case DP_FEAT_CLIP:
        clip_msg(host, cmd, seq, p, n, now);
        return;
    case DP_FEAT_DIAG:
        if (cmd == DP_DIAG_COUNTERS) { send_diag((uint8_t)host, seq, now); return; }
        break;
    case DP_FEAT_HID:
        if (cmd == DP_HID_LIST) { send_hid_list((uint8_t)host, seq); return; }
        break;
    case DP_FEAT_TAKO:
        if (cmd == DP_TAKO_WHOAMI) {
            uint8_t r[2] = { (uint8_t)host, N_HOSTS };
            answer((uint8_t)host, feat, cmd, seq, false, r, 2);
            return;
        }
        if (cmd == DP_TAKO_EMULATORS) { send_emulators((uint8_t)host, seq, now); return; }
        break;
    case DP_FEAT_PEDOMETER:
        if (cmd == DP_PED_STATS) { send_stats((uint8_t)host, seq); return; }
        if (cmd == DP_PED_HISTORY) {
            ARGS(4);
            if (hist_host >= 0 && hist_host != host)    // the old one ends unfinished
                reply_err(hist_host, feat, cmd, hist_seq, DP_E_BUSY);
            hist_host = host;
            hist_seq = seq;
            hist_minute = dp_get32(p);
            hist_next_h = 0;
            return;
        }
        break;
    case DP_FEAT_DISPLAY:
        switch (cmd) {
        case DP_DISPLAY_GET:
            send_desk((uint8_t)host, seq);
            return;
        case DP_DISPLAY_MODE:
            ARGS(1);
            if (p[0] >= MODE_COUNT) { reply_err(host, feat, cmd, seq, DP_E_BAD_ARGS); return; }
            LOG("[sumi] host %d asks for mode %s\n", host + 1, matrix_mode_name(p[0]));
            if (matrix_apply_mode(p[0])) reply_ok(host, feat, cmd, seq);
            else reply_err(host, feat, cmd, seq, DP_E_BUSY);
            return;
        case DP_DISPLAY_RELINK:
            LOG("[sumi] host %d asks for a relink\n", host + 1);
            if (matrix_relink()) reply_ok(host, feat, cmd, seq);
            else reply_err(host, feat, cmd, seq, DP_E_BUSY);
            return;
        }
        break;
    case DP_FEAT_AWAKE:
        switch (cmd) {
        case DP_AWAKE_GET:
            send_hosts((uint8_t)host, seq, now);
            return;
        case DP_AWAKE_SET: {
            ARGS(2);
            if (p[0] >= N_HOSTS) { reply_err(host, feat, cmd, seq, DP_E_BAD_ARGS); return; }
            uint8_t on = p[1] != 0;
            LOG("[sumi] host %d asks: keep host %d awake %s\n", host + 1, p[0] + 1, on ? "on" : "off");
            bus_send(p[0], TAKO_MSG_WAKE, &on, 1);
            reply_ok(host, feat, cmd, seq);
            return;
        }
        case DP_AWAKE_LOCK_TIME:                // for the sender's own emulator
            ARGS(2);
            bus_send((uint8_t)host, TAKO_MSG_LOCK_TIME, p, 2);
            reply_ok(host, feat, cmd, seq);
            return;
        }
        break;
    case DP_FEAT_SOUND:
        if (cmd == DP_SOUND_SET) {
            ARGS(1);
            sound_set(p[0] != 0);
            reply_ok(host, feat, cmd, seq);
            return;
        }
        break;
    default:
        reply_err(host, feat, cmd, seq, DP_E_UNKNOWN_FEATURE);
        return;
    }
#undef ARGS
    reply_err(host, feat, cmd, seq, DP_E_UNKNOWN_COMMAND);   // fell out: no such command
}

// ---- keep-awake status from the emulators (TAKO_MSG_STATUS) -> awake GET ----
#define STATUS_STALE_MS (3 * TAKO_STATUS_PERIOD_MS)   // silent this long: not reporting
static tako_status_t host_status[N_HOSTS];
static uint32_t      host_status_ms[N_HOSTS];
static bool          host_status_seen[N_HOSTS];
static uint32_t      ret_bad[N_HOSTS];          // bad frames per return line (DIAG_RET_BAD)

static void note_status(int host, const uint8_t *p, uint8_t n, uint32_t now) {
    if (n < TAKO_STATUS_V1_LEN) return;        // older emulators send only the start
    memset(&host_status[host], 0, sizeof(tako_status_t));
    memcpy(&host_status[host], p, n < sizeof(tako_status_t) ? n : sizeof(tako_status_t));
    host_status_ms[host] = now;
    host_status_seen[host] = true;
}

static bool status_fresh(int i, uint32_t now) {
    return host_status_seen[i] && (uint32_t)(now - host_status_ms[i]) < STATUS_STALE_MS;
}

// Builds the keep-awake GET payload. With ages = false the time-varying fields are zeroed: that
// form is compared to decide whether anything changed.
static uint8_t hosts_payload(uint8_t *p, bool ages, uint32_t now) {
    p[0] = live_now;
    p[1] = N_HOSTS;
    for (int i = 0; i < N_HOSTS; i++) {
        uint8_t *e = &p[2 + i * HM_HOST_ENTRY];
        memset(e, 0, HM_HOST_ENTRY);
        bool fresh = status_fresh(i, now);
        const tako_status_t *s = &host_status[i];
        e[0] = (fresh ? (s->flags | HS_REPORTING) : 0) | (app_present(i, now) ? HS_SUMI : 0);
        if (!fresh) continue;
        e[1] = s->why;
        e[2] = (uint8_t)s->keepalives; e[3] = (uint8_t)(s->keepalives >> 8);
        if (!ages) continue;
        uint32_t since = (now - host_status_ms[i]) / 1000;
        uint32_t tap = s->tap_age_s == 0xFFFF ? 0xFFFF : s->tap_age_s + since;
        uint32_t leave = s->leave_in_s > since ? s->leave_in_s - since : 0;
        if (tap > 0xFFFF) tap = 0xFFFE;
        e[4] = (uint8_t)tap;   e[5] = (uint8_t)(tap >> 8);
        e[6] = (uint8_t)leave; e[7] = (uint8_t)(leave >> 8);
    }
    for (int i = 0; i < N_HOSTS; i++) {        // lock time: not an age, always included
        bool fresh = status_fresh(i, now);
        uint8_t *e = &p[2 + i * HM_HOST_ENTRY];
        e[8] = fresh ? (uint8_t)host_status[i].lock_s : 0;
        e[9] = fresh ? (uint8_t)(host_status[i].lock_s >> 8) : 0;
    }
    p[2 + N_HOSTS * HM_HOST_ENTRY] = sound_enabled();
    return (uint8_t)(3 + N_HOSTS * HM_HOST_ENTRY);
}

static void send_hosts(uint8_t addr, uint8_t seq, uint32_t now) {
    uint8_t p[3 + N_HOSTS * HM_HOST_ENTRY];
    answer(addr, DP_FEAT_AWAKE, DP_AWAKE_GET, seq, false, p, hosts_payload(p, true, now));
}


// Every 500 ms: broadcast keep-awake GET if anything but the ages changed. That
// covers emulator status, a host going silent, Sumi starting or stopping on a
// computer, and live/idle.
static void hosts_task(uint32_t now) {
    static uint32_t last_ms;
    static uint8_t  last[3 + N_HOSTS * HM_HOST_ENTRY];
    if ((uint32_t)(now - last_ms) < 500) return;
    last_ms = now;
    uint8_t cur[sizeof last];
    hosts_payload(cur, false, now);
    if (memcmp(cur, last, sizeof cur) == 0) return;
    memcpy(last, cur, sizeof cur);
    send_hosts(TAKO_ADDR_BROADCAST, 0, now);
}

// ---- DP diagnostics, HID list, emulators -------------------------------------
static void send_diag(uint8_t host, uint8_t seq, uint32_t now) {
    uint8_t ids[24], src[24];
    uint32_t val[24];
    int k = 0;
#define C(s_, id_, v_) do { src[k] = (s_); ids[k] = (id_); val[k] = (v_); k++; } while (0)
    C(DIAG_SRC_READER, DIAG_UPTIME_S, now / 1000u);
    C(DIAG_SRC_READER, DIAG_EVT_DROPS, diag_evt_drops);
    C(DIAG_SRC_READER, DIAG_FAILED_POLLS, diag_failed_polls);
    C(DIAG_SRC_READER, DIAG_KBD_REPORTS, diag_kbd_reports);
    C(DIAG_SRC_READER, DIAG_MOUSE_REPORTS, diag_mouse_reports);
    for (int i = 0; i < N_HOSTS; i++) {
        C((uint8_t)i, DIAG_RET_BAD, ret_bad[i]);
        const tako_status_t *t = &host_status[i];
        if (!status_fresh(i, now) || (!t->fw_major && !t->fw_minor && !t->fw_patch)) continue;   // pre-0.8.0: no counters
        C((uint8_t)i, DIAG_BUS_CRC_ERR, t->bus_crc_err);
        C((uint8_t)i, DIAG_BUS_FRAMES, t->bus_frames);
        C((uint8_t)i, DIAG_INPUT_GAPS, t->input_gaps);
        C((uint8_t)i, DIAG_HID_DROPS, t->hid_drops);
    }
#undef C
    for (int first = 0; first < k || first == 0; first += DIAG_PER_MSG) {
        uint8_t p[DIAG_PER_MSG * DIAG_ENTRY];
        int m = 0;
        for (; m < DIAG_PER_MSG && first + m < k; m++) {
            uint8_t *e = &p[m * DIAG_ENTRY];
            e[0] = src[first + m];
            e[1] = ids[first + m];
            dp_put32(&e[2], val[first + m]);
        }
        answer(host, DP_FEAT_DIAG, DP_DIAG_COUNTERS, seq, first + DIAG_PER_MSG < k,
               p, (uint8_t)(m * DIAG_ENTRY));
    }
}

static void send_hid_list(uint8_t host, uint8_t seq) {
    uint8_t p[HID_PER_MSG * HID_ENTRY];
    int m = 0;
    bool sent = false;
    for (uint8_t d = 0; d <= CFG_TUH_DEVICE_MAX; d++) for (uint8_t i = 0; i < CFG_TUH_HID; i++) {
        const hid_itf_t *t = &hid_itf[d][i];
        if (!t->mounted) continue;
        if (m == HID_PER_MSG) {                // full: send it, more to come
            answer(host, DP_FEAT_HID, DP_HID_LIST, seq, true, p, (uint8_t)(m * HID_ENTRY));
            m = 0;
            sent = true;
        }
        uint8_t *e = &p[m++ * HID_ENTRY];
        e[0] = d; e[1] = i;
        dp_put16(&e[2], t->vid); dp_put16(&e[4], t->pid);
        e[6] = t->src; e[7] = t->itf_proto; e[8] = t->has_report_id;
        dp_put32(&e[9], t->reports);
        dp_put32(&e[13], t->empty);
    }
    if (m || !sent) answer(host, DP_FEAT_HID, DP_HID_LIST, seq, false, p, (uint8_t)(m * HID_ENTRY));
}

static void send_emulators(uint8_t host, uint8_t seq, uint32_t now) {
    uint8_t p[1 + N_HOSTS * EMU_ENTRY] = { N_HOSTS };
    for (int i = 0; i < N_HOSTS; i++) {
        uint8_t *e = &p[1 + i * EMU_ENTRY];
        const tako_status_t *t = &host_status[i];
        bool fresh = status_fresh(i, now);
        e[0] = fresh;
        if (fresh) {
            e[1] = t->fw_major; e[2] = t->fw_minor; e[3] = t->fw_patch;
            dp_put32(&e[4], t->fw_build);
        }
        bool sumi = app_present(i, now);
        e[8] = sumi ? app_os[i] : 0;
        e[9] = (fresh && (t->flags & TAKO_ST_MOUNTED) && !(t->flags & TAKO_ST_SUSPENDED) ? EMU_ACTIVE : 0) |
               (sumi ? EMU_SUMI : 0);
    }
    answer(host, DP_FEAT_TAKO, DP_TAKO_EMULATORS, seq, false, p, sizeof p);
}

// Frame parser per return line: START addr type len payload[len] crc8.
typedef struct { uint8_t st, addr, type, len, idx, pl[TAKO_MAX_PAYLOAD]; } ret_parser_t;
static ret_parser_t ret_par[N_HOSTS];

static void ret_feed(int line, uint8_t b, uint32_t now) {
    ret_parser_t *q = &ret_par[line];
    switch (q->st) {
    case 0: if (b == TAKO_START) q->st = 1; break;
    case 1: q->addr = b; q->st = 2; break;
    case 2: q->type = b; q->st = 3; break;
    case 3: q->len = b; q->idx = 0;
            q->st = (b > TAKO_MAX_PAYLOAD) ? 0 : (b ? 4 : 5); break;
    case 4: q->pl[q->idx++] = b; if (q->idx == q->len) q->st = 5; break;
    case 5: {
        uint8_t buf[3 + TAKO_MAX_PAYLOAD] = { q->addr, q->type, q->len };
        memcpy(&buf[3], q->pl, q->len);
        q->st = 0;
        if (tako_crc8(buf, 3u + q->len) != b) { ret_bad[line]++; break; }
        // The line, not the addr byte, says who sent it: straps can be wrong.
        if (q->type == TAKO_MSG_HOST) host_msg(line, q->pl, q->len, now);
        else if (q->type == TAKO_MSG_STATUS) note_status(line, q->pl, q->len, now);
        break;
    }
    }
}

static void return_lines_task(uint32_t now) {
    for (int i = 0; i < N_HOSTS; i++)
        while (rx_tail[i] != rx_head[i]) {
            uint8_t c = rx_ring[i][rx_tail[i] & (RX_RING - 1)];
            rx_tail[i]++;
            ret_feed(i, c, now);
        }
}

// ------------------------------------------------------ desk-mode callbacks --
void tako_mode_switch_host(int host) { switch_to_host(host); }

// Desk state for the apps (display GET). Sent to every app when it changes, and
// to one app when it says HELLO or asks.
static void send_desk(uint8_t addr, uint8_t seq) {
    matrix_status_t st;
    matrix_status(&st);
    uint8_t p[8] = { (uint8_t)st.mode, (uint8_t)st.out_in[0], (uint8_t)st.out_in[1], st.job,
                     (uint8_t)st.job_mode, st.last_result, st.answering, (uint8_t)active_host };
    answer(addr, DP_FEAT_DISPLAY, DP_DISPLAY_GET, seq, false, p, sizeof p);
}

void tako_desk_changed(void) {
    static uint8_t prev_job;                 // a mode change or relink just ended: chime
    matrix_status_t st;
    matrix_status(&st);
    if (prev_job && !st.job) sound_play(st.last_result == 1 ? SND_MODE_OK : SND_MODE_FAIL, 0);
    prev_job = st.job;
    send_desk(TAKO_ADDR_BROADCAST, 0);
}

void tako_mode_leave(int host) {
    LOG("[mx] host %d is on no display: leaves the session\n", host + 1);
    bus_send((uint8_t)host, TAKO_MSG_LEAVE, NULL, 0);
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
enum { HK_IDLE, HK_PREFIX_UP, HK_AWAIT_CMD, HK_DRAIN, HK_CLIP };
static int      hk_state = HK_IDLE;
static uint32_t hk_deadline = 0;
static bool     hk_mode_menu = false;       // after Hyper+H m: the next key picks a mode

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

static void hk_mode_command(uint8_t key) {
    switch (key) {
    case HID_KEY_W: matrix_apply_mode(MODE_WORK);     break;
    case HID_KEY_T: matrix_apply_mode(MODE_THINKPAD); break;
    case HID_KEY_M: matrix_apply_mode(MODE_MINI);     break;
    case HID_KEY_R: matrix_relink();                  break;
    default:        LOG("[hk] mode menu: cancel (key %02X)\n", key); sound_play(SND_NOPE, 0); break;
    }
}

static void hk_command(uint8_t key) {
    int cur = active_host;
    switch (key) {
    case HID_KEY_SEMICOLON: switch_to_host(last_host);                                break;
    case HID_KEY_N:         switch_to_host((cur + 1) % HK_CYCLE_HOSTS);               break;
    case HID_KEY_P:         switch_to_host((cur + HK_CYCLE_HOSTS - 1) % HK_CYCLE_HOSTS); break;
    case HID_KEY_H:
    case HID_KEY_ARROW_LEFT:
    case HID_KEY_L:
    case HID_KEY_ARROW_RIGHT: {
        int dir = (key == HID_KEY_H || key == HID_KEY_ARROW_LEFT) ? -1 : 1;
        int to = matrix_screen_neighbor(cur, dir);
        if (to >= 0 && to < N_HOSTS) switch_to_host(to);
        else {
            LOG("[hk] no screen to the %s of host %d\n", dir < 0 ? "left" : "right", cur + 1);
            sound_play(SND_NOPE, 0);
        }
        break;
    }
    case HID_KEY_W: {
        LOG("[hk] toggle keep-awake on host %d\n", cur + 1);
        bus_send((uint8_t)cur, TAKO_MSG_WAKE, NULL, 0);
        uint32_t now = to_ms_since_boot(get_absolute_time());   // new state, if we know the old
        bool known = host_status_seen[cur] && (uint32_t)(now - host_status_ms[cur]) < STATUS_STALE_MS;
        bool was = host_status[cur].flags & TAKO_ST_IN_SESSION;
        sound_play(!known ? SND_TOGGLE : was ? SND_AWAKE_OFF : SND_AWAKE_ON, 0);
        break;
    }
    case HID_KEY_S:
        sound_set(!sound_enabled());
        LOG("[hk] sound %s\n", sound_enabled() ? "on" : "off");
        break;
    default:
        if (key >= HID_KEY_1 && key <= HID_KEY_9 && key - HID_KEY_1 < N_HOSTS) {
            switch_to_host(key - HID_KEY_1);             // plays the host's Morse
        } else {
            LOG("[hk] cancel (key %02X)\n", key);                 // Esc or unknown
            sound_play(SND_NOPE, 0);
        }
        break;
    }
}

// Hyper+C / Hyper+V, caught on the first press and on every new press of C or V
// while Hyper stays held (HK_CLIP).
static uint8_t clip_prev[TAKO_KBD_LEN];        // previous report in HK_CLIP

static void clip_chord(bool copy, uint32_t now) {
    if (!app_present(active_host, now)) {      // only Hyper+V gets here: type it out
        if (copy) return;
        if (slot_typeable()) { if (to_host < 0) typeout_start(active_host, now); }
        else LOG("[clip] Hyper+V on host %d: no Sumi there, and the slot %s\n", active_host + 1,
                 slot_valid ? "isn't short ASCII text, so it can't be typed" : "is empty");
        return;
    }
    if (copy) {
        LOG("[clip] Hyper+C on host %d\n", active_host + 1);
        dp_send((uint8_t)active_host, DP_FEAT_CLIP, DP_CLIP_COPY, 0, DP_F_EVENT, NULL, 0);
        return;
    }
    LOG("[clip] Hyper+V on host %d\n", active_host + 1);
    uint8_t p[4];
    dp_put32(p, slot_valid ? slot_id : 0);
    dp_send((uint8_t)active_host, DP_FEAT_CLIP, DP_CLIP_PASTE, 0, DP_F_EVENT, p, 4);
    bool fresh = paste_host != active_host || (int32_t)(now - paste_deadline) >= 0;
    if (fresh) paste_credits = 0;
    if (paste_credits < PASTE_MAX_QUEUED) paste_credits++;
    paste_host = active_host;
    paste_deadline = now + PASTE_WINDOW_MS;
}

// The prefix waits HK_TIMEOUT_MS for its command. hotkey_consume only sees
// key reports, so with no keys pressed nothing would ever end the wait: check
// it from the loop as well.
static void hk_task(uint32_t now) {
    if (hk_state != HK_PREFIX_UP && hk_state != HK_AWAIT_CMD) return;
    if ((int32_t)(now - hk_deadline) < 0) return;
    LOG("[hk] timeout\n");
    sound_play(SND_NOPE, 0);
    hk_mode_menu = false;
    // Still holding the H (or M)? Swallow it until everything is up, so it
    // doesn't reach the host as a stray letter.
    hk_state = hk_state == HK_PREFIX_UP ? HK_DRAIN : HK_IDLE;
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
            sound_play(SND_PREFIX, 0);              // ready for a command
            return true;
        }
        // Hyper+C / Hyper+V: clipboard, if the active host runs Sumi. Without
        // it nothing there can read or set the clipboard: Hyper+C passes on
        // to the host, and Hyper+V types the slot out (or passes on if the
        // slot is empty).
        bool app = app_present(active_host, now);
        bool c = kbd_has(r, HID_KEY_C), v = kbd_has(r, HID_KEY_V);
        if (mods_hyper(r[0]) && ((app && (c || v)) || (!app && v && slot_valid))) {
            mask_prefix_on_host(r[0]);
            clip_chord(c, now);
            memcpy(clip_prev, r, TAKO_KBD_LEN);
            hk_state = HK_CLIP;                     // swallow until all keys are up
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
            sound_play(SND_NOPE, 0);
            hk_mode_menu = false;
            hk_state = HK_IDLE;
            return false;                           // forward this report normally
        }
        if (kbd_no_keys(r)) return true;            // bare modifiers (home-row rolls): wait
        if (!hk_mode_menu && kbd_first_key(r) == HID_KEY_M) {
            hk_mode_menu = true;                    // two-key menu: wait for M up, then a key
            hk_state = HK_PREFIX_UP;
            hk_deadline = now + HK_TIMEOUT_MS;
            LOG("[hk] mode menu\n");
            return true;
        }
        if (hk_mode_menu) hk_mode_command(kbd_first_key(r));
        else              hk_command(kbd_first_key(r));
        hk_mode_menu = false;
        hk_state = kbd_empty(r) ? HK_IDLE : HK_DRAIN;
        return true;

    case HK_DRAIN:
        if (kbd_empty(r)) hk_state = HK_IDLE;        // all keys up -> resume
        return true;                                // swallow the command key's release

    case HK_CLIP:                                   // after Hyper+C/V, Hyper still held
        if (kbd_empty(r)) { hk_state = HK_IDLE; return true; }
        if (mods_hyper(r[0])) {
            if (kbd_has(r, HID_KEY_V) && !kbd_has(clip_prev, HID_KEY_V)) clip_chord(false, now);
            if (kbd_has(r, HID_KEY_C) && !kbd_has(clip_prev, HID_KEY_C)) clip_chord(true, now);
        }
        memcpy(clip_prev, r, TAKO_KBD_LEN);
        return true;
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
#if TAKO_DEBUG && TAKO_LOG_REPORTS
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

// Type the paste chord the app asked for, one per call (inj_count queues more).
// Right away while the Hyper+V chord is still being swallowed (HK_CLIP): the host was sent an all-released report
// when the chord was caught and sees none of the held keys, so nothing mixes
// in. Once forwarding has resumed, wait for a moment with no key held, or the
// chord's final release would also release a key the user is pressing.
static void inject_task(uint32_t now) {
    if (inj_host < 0) return;
    if ((int32_t)(now - inj_deadline) >= 0) { LOG("[clip] inject timed out\n"); inj_host = -1; return; }
    bool host_sees_nothing = ((hk_state == HK_DRAIN || hk_state == HK_CLIP) &&
                              inj_host == active_host) ||
                             (hk_state == HK_IDLE && kbd_empty(last_kbd));
    if (!host_sees_nothing || (int32_t)(now - inj_next) < 0) return;
    inj_next = now + 10;                       // 4 reports per chord; emulator queue holds 16
    uint8_t k[TAKO_KBD_LEN] = { inj_mods, 0, 0, 0, 0, 0, 0, 0 };
    bus_send((uint8_t)inj_host, TAKO_MSG_KBD, k, sizeof k);     // mods down
    k[2] = inj_key;
    bus_send((uint8_t)inj_host, TAKO_MSG_KBD, k, sizeof k);     // key down
    k[2] = 0;
    bus_send((uint8_t)inj_host, TAKO_MSG_KBD, k, sizeof k);     // key up
    memset(k, 0, sizeof k);
    bus_send((uint8_t)inj_host, TAKO_MSG_KBD, k, sizeof k);     // mods up
    LOG("[clip] pasted on host %d\n", inj_host + 1);
    if (--inj_count == 0) inj_host = -1;
}

static void handle_report(const evt_t *ev, uint32_t now) {

#if TAKO_DEBUG && TAKO_LOG_REPORTS
    bool verbose = should_log_report(ev->src, now);
    if (verbose) log_hex(ev->src == SRC_KBD ? "[kbd] raw  " : "[mse] raw  ",
                         ev->data, ev->len);
#endif

    if (ev->src == SRC_KBD) {
        uint8_t k[TAKO_KBD_LEN];
        uint8_t n = hid_normalize(ev->data, ev->len, ev->has_report_id, k, sizeof k);
        if (!n) return;
        if (to_host >= 0) {                         // a new key press stops a type-out,
            for (int i = 2; i < TAKO_KBD_LEN; i++)   // except V again with Hyper held
                if (k[i] && !kbd_has(last_kbd, k[i]) &&
                    !(k[i] == HID_KEY_V && mods_hyper(k[0]))) { typeout_stop("stopped by a key"); break; }
        }
        note_activity(SRC_KBD, k, now);
#if TAKO_DEBUG && TAKO_LOG_REPORTS
        if (verbose) log_hex("[kbd] wire ", k, n);
#endif
        bool consumed = hotkey_consume(k, n, now);
        stats_key_report(active_host, k, !consumed);   // after the hotkey: chords don't count
        if (consumed) return;
        // Only changes: a keyboard that repeats its state (idle rate, RGB/QMK
        // boards) shouldn't reach the host as a stream of "input" that keeps it
        // awake. The host already holds this state.
        if (n == TAKO_KBD_LEN && !memcmp(k, host_kbd[active_host], TAKO_KBD_LEN)) return;
        bus_send((uint8_t)active_host, TAKO_MSG_KBD, k, n);
    } else if (ev->src == SRC_MOUSE) {
        uint8_t m[TAKO_MOUSE_LEN];
        uint8_t n = hid_normalize(ev->data, ev->len, ev->has_report_id, m, sizeof m);
        if (!n) return;
        note_activity(SRC_MOUSE, m, now);
#if TAKO_DEBUG && TAKO_LOG_REPORTS
        if (verbose) log_hex("[mse] wire ", m, n);
#endif
        stats_mouse_report(active_host, m);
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
#if TAKO_LOG_REPORTS
        log_reset_burst();
#endif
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

// Empty reports (see tuh_hid_report_received_cb), per interface. Each run's
// start and end are logged with the time since boot, to line up with whatever
// was logged just before (a host switch, a computer asleep, a replug). Every
// 10 s while any run lasts, a line per interface shows whether they all went
// empty at once, and whether real reports still get through.
//
// A run is logged only once it lasts two ticks. Unplugging a device makes its
// polls fail until the hub reports the port empty (~60 ms), which shows up as a
// burst of empties that ends with the unmount: noise, not the stuck state.
#define EMPTY_TICK_MS  1000
#define EMPTY_SUM_MS   10000
#define N_DEV          (CFG_TUH_DEVICE_MAX + 1)

static void log_secs(uint32_t ms) {
    LOG("%lu.%03lu s", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000));
}

static void log_itf(uint8_t d, uint8_t i, const hid_itf_t *t) {
    static const char *name[] = { "ignored", "kbd", "mouse" };
    LOG("dev %u itf %u (%04X:%04X %s)", d, i, t->vid, t->pid, name[t->src < 3 ? t->src : 0]);
}

static void empty_task(uint32_t now) {
    static uint32_t tick_ms, sum_ms;
    static uint32_t seen[N_DEV][CFG_TUH_HID];               // empty count at the last tick
    static uint32_t sum_e[N_DEV][CFG_TUH_HID], sum_r[N_DEV][CFG_TUH_HID];
    static uint32_t run_n[N_DEV][CFG_TUH_HID], run_ms[N_DEV][CFG_TUH_HID];
    static bool     running[N_DEV][CFG_TUH_HID];            // empties seen last tick
    static bool     logged[N_DEV][CFG_TUH_HID];             // ...and lasted two ticks
    if ((uint32_t)(now - tick_ms) < EMPTY_TICK_MS) return;
    tick_ms = now;

    bool any = false;
    for (uint8_t d = 0; d < N_DEV; d++) for (uint8_t i = 0; i < CFG_TUH_HID; i++) {
        hid_itf_t *t = &hid_itf[d][i];
        uint32_t e = t->empty, r = t->reports;
        bool mounted = t->src != SRC_IGNORE;
        if (e < seen[d][i] || r < sum_r[d][i]) {            // remounted: counts restarted
            seen[d][i] = sum_e[d][i] = sum_r[d][i] = 0;
        }
        uint32_t n = e - seen[d][i];
        seen[d][i] = e;
        if (running[d][i]) {
            if (!n || !mounted) {                           // ended
                if (logged[d][i]) {
                    LOG("[usb] "); log_secs(now); LOG(": empty reports %s, ", mounted ? "stop" : "end (unplugged)");
                    log_itf(d, i, t);
                    LOG(", %lu over ", (unsigned long)(run_n[d][i] + n)); log_secs(now - run_ms[d][i]); LOG("\n");
                }
                running[d][i] = logged[d][i] = false;
            } else if (!logged[d][i]) {                     // second tick: a real run
                logged[d][i] = true;
                LOG("[usb] "); log_secs(run_ms[d][i]); LOG(": empty reports start, "); log_itf(d, i, t);
                LOG(", %lu in 1 s; host %d, switched ", (unsigned long)run_n[d][i], active_host + 1);
                log_secs(now - switch_ms); LOG(" ago\n");
            }
            run_n[d][i] += n;
        } else if (n && mounted) {
            running[d][i] = true; run_n[d][i] = n; run_ms[d][i] = now;
        }
        any |= logged[d][i];
    }

    if ((uint32_t)(now - sum_ms) < EMPTY_SUM_MS) return;
    sum_ms = now;
    for (uint8_t d = 0; d < N_DEV; d++) for (uint8_t i = 0; i < CFG_TUH_HID; i++) {
        hid_itf_t *t = &hid_itf[d][i];
        uint32_t e = t->empty, r = t->reports;
        if (any && t->src != SRC_IGNORE) {
            LOG("[usb] 10 s: "); log_itf(d, i, t);
            LOG(": %lu empty, %lu real\n", (unsigned long)(e - sum_e[d][i]),
                (unsigned long)(r - sum_r[d][i]));
        }
        sum_e[d][i] = e; sum_r[d][i] = r;
    }
}

static void app_loop(void) {
    for (;;) {
        uint32_t now = to_ms_since_boot(get_absolute_time());

        evt_t ev;
        while (queue_try_remove(&evt_q, &ev))
            handle_evt(&ev, now);
        trace_drain();
        return_lines_task(now);
        download_task();
        inject_task(now);
        typeout_task(now);
        matrix_task(now);
        hk_task(now);
        boot_task(now);
        empty_task(now);
        sound_task(now);
        history_task();
        hosts_task(now);
        if (desk_dirty) { desk_dirty = false; tako_desk_changed(); }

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
        // off = nothing enumerated on the host port; blink = mounted+idle; solid = mounted+live.
        // A mode change or relink plays its result over that: 3 short = ok, 2 long = error.
        bool led;
        if (!matrix_led(now, &led)) led = (mounted_count > 0) && (live || ((now / 300) & 1));
        gpio_put(LED_PIN, led);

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

    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev, &vid, &pid);
    hid_itf_t *slot = itf_slot(dev, inst);
    if (slot) {
        slot->src = src; slot->has_report_id = rid;
        slot->mounted = true; slot->itf_proto = itf_proto;
        slot->vid = vid; slot->pid = pid;
        slot->empty = 0; slot->reports = 0;
    }

    // NO control transfers in here (no tuh_hid_set_protocol etc.). This callback
    // runs mid-enumeration: as soon as it returns, TinyUSB configures the NEXT
    // interface over the same control pipe, and if we've grabbed it that request
    // fails silently and every later interface never mounts. (That's how a
    // Logitech receiver ends up with a working keyboard itf and no mouse.)
    // Boot protocol is requested by TinyUSB itself during configuration — see
    // tuh_hid_set_default_protocol() in core1_main.

    evt_t ev = { .ev = EV_MOUNT, .src = src, .dev = dev, .inst = inst,
                 .itf_proto = itf_proto, .has_report_id = rid, .len = 4 };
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
    if (slot) { slot->src = SRC_IGNORE; slot->has_report_id = false; slot->mounted = false; }

    evt_t ev = { .ev = EV_UMOUNT, .dev = dev, .inst = inst };
    queue_try_add(&evt_q, &ev);
}

void tuh_hid_report_received_cb(uint8_t dev, uint8_t inst,
                                uint8_t const *report, uint16_t len) {
    hid_itf_t *slot = itf_slot(dev, inst);
    // A report with no data (or just its ID). Seen streaming from every device
    // at once, every poll, until a replug: padded out, each one read as "all
    // keys / buttons released", which doubled fast-typed letters and kept the
    // hosts awake. Count them for the log (empty_task), and drop them.
    if (slot && slot->src != SRC_IGNORE && len <= (slot->has_report_id ? 1u : 0u)) {
        slot->empty++;
        diag_failed_polls++;
        tuh_hid_receive_report(dev, inst);
        return;
    }
    if (slot && slot->src != SRC_IGNORE) {
        slot->reports++;
        if (slot->src == SRC_KBD) diag_kbd_reports++; else diag_mouse_reports++;
        evt_t ev = { .ev = EV_REPORT, .src = slot->src, .dev = dev, .inst = inst,
                     .has_report_id = slot->has_report_id };
        ev.len = (len > sizeof ev.data) ? (uint8_t)sizeof ev.data : (uint8_t)len;
        memcpy(ev.data, report, ev.len);
        if (!queue_try_add(&evt_q, &ev)) diag_evt_drops++;   // never should be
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

    // Inter-Pico bus: TX to every emulator; RX is return line 0.
    uart_init(BUS_UART, BUS_BAUD);
    gpio_set_function(BUS_TX_PIN, GPIO_FUNC_UART);
    uart_set_format(BUS_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BUS_UART, true);

    return_lines_init();                                      // after the debug console (PIO1)
    matrix_init();                                            // UART0: HDMI matrix
    sound_init();                                             // GP16: piezo
    stats_init();                                             // pedometer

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
