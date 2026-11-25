// emulator.c — Tako emulator Pico (one per computer)
//
// Presents a composite HID keyboard+mouse to its host over the NATIVE USB port,
// and stays enumerated forever (that's what makes switching instant). Listens on
// the 1-wire bus for frames from the reader:
//   - MSG_KBD / MSG_MOUSE addressed to me  -> replay to the host (I'm the active one)
//   - MSG_TICK (broadcast)                 -> learn who's selected + live/idle
//   - MSG_WAKE addressed to me             -> toggle keep-awake (saved in flash)
// While live, NOT selected and keep-awake is on, taps Shift to keep this host awake.
//
// Powered from the shared 5 V rail (self-powered); native USB is data-only.
// Single core — native USB device needs no PIO-USB, so no 120 MHz requirement.
//
// One firmware image for all emulators: the bus address is read from strap pins.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "tusb.h"
#include "tako_proto.h"

// ---------------------------------------------------------------- config ----
#define BUS_UART        uart0
#define BUS_RX_PIN      1        // GP1 (UART0 RX) <- reader TX
#define BUS_BAUD        1000000  // must match the reader

#define ADDR_PIN0       2        // GP2 strap: address bit 0 (grounded = 1)
#define ADDR_PIN1       3        // GP3 strap: address bit 1  -> 4 addresses
#define LED_PIN         25       // onboard LED: on = this host is selected/active

#define ITF_KEYBOARD    0
#define ITF_MOUSE       1

#define TICK_TIMEOUT_MS 25000    // no tick this long (reader sends every 10 s) -> reader gone
#define KEEPALIVE_MS    30000    // tap the host this often while live & non-selected
// A lone modifier tap: counts as activity on every OS, but macOS doesn't beep
// and terminals don't print anything (an unbound F13 did both).
#define KEEPALIVE_MOD   KEYBOARD_MODIFIER_LEFTSHIFT

// TAKO_DEBUG is defined by CMake. The native USB port is the HID device to the
// host, so the console is UART1 on GP4 (TX) / GP5 (RX, claimed but unused) at
// 115200 8N1. GP0 stays reserved for the future LED-status return, and the bus
// owns UART0 RX on GP1.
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
static uint32_t         last_input_ms = 0;     // last KBD/MOUSE frame for this host

// ------------------------------------------------- keep-awake setting -------
// Whether this host is kept awake while you're on another one. Toggled with
// Hyper+H w and kept in the last flash sector, so it survives power cycles.
// Erasing a sector stops the CPU for ~50 ms; the USB hardware NAKs the host
// meanwhile (harmless), but bus frames arriving then are lost. So the save
// waits until no KBD/MOUSE frame has arrived for WAKE_SAVE_QUIET_MS — a lost
// key-up would stick a key.
#define WAKE_FLASH_OFS      (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)
#define WAKE_MAGIC          0x54414B57u            // "TAKW"
#define WAKE_SAVE_QUIET_MS  1000

typedef struct { uint32_t magic; uint32_t on; } wake_rec_t;

static bool wake_on = true;                         // default: kept awake (old behaviour)
static bool wake_dirty = false;

static void wake_load(void) {
    const wake_rec_t *r = (const wake_rec_t *)(XIP_BASE + WAKE_FLASH_OFS);
    if (r->magic == WAKE_MAGIC) wake_on = (r->on != 0);
}

static void wake_save(void) {
    const wake_rec_t *r = (const wake_rec_t *)(XIP_BASE + WAKE_FLASH_OFS);
    if (r->magic == WAKE_MAGIC && (r->on != 0) == wake_on) return;   // no wear
    static uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof page);
    wake_rec_t rec = { WAKE_MAGIC, wake_on };
    memcpy(page, &rec, sizeof rec);
    uint32_t irq = save_and_disable_interrupts();   // single core: nothing else runs
    flash_range_erase(WAKE_FLASH_OFS, FLASH_SECTOR_SIZE);
    flash_range_program(WAKE_FLASH_OFS, page, FLASH_PAGE_SIZE);
    restore_interrupts(irq);
    LOG("[wake] saved: %s\n", wake_on ? "on" : "off");
}

// ------------------------------------------------------------------ LED ------
// Normally on = this host is selected. A toggle overrides it briefly:
// three quick flashes = keep-awake on, one long flash = off. Each pattern
// starts and ends dark so it reads clearly against a solid "selected" LED.
typedef struct { bool on; uint16_t ms; } led_step_t;
static const led_step_t LED_WAKE_ON[]  = { {0,300}, {1,120}, {0,120}, {1,120}, {0,120}, {1,120}, {0,300} };
static const led_step_t LED_WAKE_OFF[] = { {0,300}, {1,900}, {0,300} };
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

// ------------------------------------------------------- HID output queue ---
// KEYBOARD: every report is a full state snapshot, and each one matters — drop
// a key-up and the key sticks on the host. So they're queued in order.
#define KBD_Q_LEN 16                                   // power of two
static uint8_t  kbd_q[KBD_Q_LEN][TAKO_KBD_LEN];
static uint8_t  kbd_q_head, kbd_q_tail;                // single core; no locking

static void kbd_push(const uint8_t *r) {
    if ((uint8_t)(kbd_q_head - kbd_q_tail) == KBD_Q_LEN) {
        // Full (host not polling?). Keep the NEWEST state: overwrite the last
        // queued snapshot, so whatever is finally sent reflects reality.
        memcpy(kbd_q[(uint8_t)(kbd_q_head - 1) & (KBD_Q_LEN - 1)], r, TAKO_KBD_LEN);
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
        tud_hid_n_report(ITF_KEYBOARD, 0, kbd_q[kbd_q_tail & (KBD_Q_LEN - 1)], TAKO_KBD_LEN);
        kbd_q_tail++;
    }

    bool btn_pending = (btn_q_tail != btn_q_head);
    if ((btn_pending || m_dx || m_dy || m_wheel || m_pan) && tud_hid_n_ready(ITF_MOUSE)) {
        // One button transition per report, in order, with whatever motion has
        // built up; once the queue is drained the buttons are the latest state.
        uint8_t btn = btn_pending ? btn_q[btn_q_tail++ & (BTN_Q_LEN - 1)] : m_btn_cur;
        uint8_t m[TAKO_MOUSE_LEN] = { btn, (uint8_t)take(&m_dx), (uint8_t)take(&m_dy),
                                      (uint8_t)take(&m_wheel), (uint8_t)take(&m_pan) };
        tud_hid_n_report(ITF_MOUSE, 0, m, TAKO_MOUSE_LEN);
#if TAKO_DEBUG
        mouse_sent++;
#endif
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

    if (addr != my_addr) return;                   // KBD/MOUSE only reach the active host

    if (type == TAKO_MSG_WAKE) {
        wake_on = !wake_on;
        wake_dirty = true;
        LOG("[wake] keep-awake %s\n", wake_on ? "on" : "off");
        if (wake_on) led_play(LED_WAKE_ON,  sizeof LED_WAKE_ON  / sizeof *LED_WAKE_ON,  now);
        else         led_play(LED_WAKE_OFF, sizeof LED_WAKE_OFF / sizeof *LED_WAKE_OFF, now);
        return;
    }
    last_input_ms = now;

    // If the host is suspended, wake it first; this report will follow shortly.
    if (tud_suspended()) { tud_remote_wakeup(); LOG("[usb] wake\n"); return; }

    // The reader normalises both layouts (see tako_proto.h). Frames can arrive
    // faster than the host polls us (a 1 kHz mouse vs. our 1 ms endpoint, with
    // any jitter), so nothing is sent from here: frames are queued/accumulated
    // and hid_flush() sends them whenever an endpoint is free. A short frame
    // means a reader-side bug, not a device quirk to paper over — drop it loudly.
    if (type == TAKO_MSG_KBD) {
        if (len < TAKO_KBD_LEN) { LOG("[bus] short kbd frame: %u\n", len); return; }
        kbd_push(pl);
    } else if (type == TAKO_MSG_MOUSE) {
        if (len < TAKO_MOUSE_LEN) { LOG("[bus] short mouse frame: %u\n", len); return; }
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
        if (tako_crc8(buf, 3u + len) == b) handle_frame(addr, type, pl, len);
        st = S_START;
        break;
    }
    }
}

// ------------------------------------------------------------- keepalive ----
static void keepalive_task(uint32_t now) {
    bool live = reader_live && (uint32_t)(now - last_tick_ms) < TICK_TIMEOUT_MS;
    if (selected || !live || !wake_on) return;     // active host stays awake via real input
    if ((uint32_t)(now - last_keepalive_ms) < KEEPALIVE_MS) return;
    if (kbd_q_tail != kbd_q_head) return;          // let queued reports go first

    // Shift tap: press + release, through the same queue as real reports.
    uint8_t press[TAKO_KBD_LEN] = { KEEPALIVE_MOD, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t release[TAKO_KBD_LEN] = { 0 };
    kbd_push(press);
    kbd_push(release);
    last_keepalive_ms = now;
    LOG("[ka] shift tap\n");
}

// ----------------------------------------------------------------- main ------
int main(void) {
    my_addr = read_addr();

    stdio_init_all();                              // debug UART on GP4 (TX only)
    gpio_init(LED_PIN); gpio_set_dir(LED_PIN, GPIO_OUT);

    uart_init(BUS_UART, BUS_BAUD);
    gpio_set_function(BUS_RX_PIN, GPIO_FUNC_UART);
    uart_set_format(BUS_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BUS_UART, true);

    wake_load();
    tud_init(BOARD_TUD_RHPORT);
    last_tick_ms = to_ms_since_boot(get_absolute_time());

    LOG("\n[tako] emulator up — addr %u, bus RX GP%d @ %d baud, keep-awake %s\n",
        my_addr, BUS_RX_PIN, BUS_BAUD, wake_on ? "on" : "off");

    for (;;) {
        tud_task();
        while (uart_is_readable(BUS_UART)) bus_feed(uart_getc(BUS_UART));
        hid_flush();
        uint32_t now = to_ms_since_boot(get_absolute_time());
        keepalive_task(now);
        log_task(now);
        if (wake_dirty && (uint32_t)(now - last_input_ms) >= WAKE_SAVE_QUIET_MS) {
            wake_dirty = false;
            wake_save();
        }
        led_task(now);
    }
}

// ---- required TinyUSB HID device callbacks (stubs for now) ------------------
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}
// Host LED state (Caps/Num/Scroll) arrives here — cached for a future return path.
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)bufsize;
}
