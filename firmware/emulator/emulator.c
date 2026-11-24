// emulator.c — Tako emulator Pico (one per computer)
//
// Presents a composite HID keyboard+mouse to its host over the NATIVE USB port,
// and stays enumerated forever (that's what makes switching instant). Listens on
// the 1-wire bus for frames from the reader:
//   - MSG_KBD / MSG_MOUSE addressed to me  -> replay to the host (I'm the active one)
//   - MSG_TICK (broadcast)                 -> refresh "live" + learn who's selected
// While live and NOT selected, taps an inert key (F13) to keep this host awake.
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

#define TICK_TIMEOUT_MS 90000    // no tick this long -> reader idle/gone -> stop keepalive
#define KEEPALIVE_MS    30000    // tap the host this often while live & non-selected
#define KEEPALIVE_KEY   HID_KEY_F13   // inert; never bind it on a host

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
static uint32_t         last_keepalive_ms = 0;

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
        if (len >= 1) selected = (pl[0] == my_addr);
        return;
    }

    if (addr != my_addr) return;                   // KBD/MOUSE only reach the active host

    // If the host is suspended, wake it first; this report will follow shortly.
    if (tud_suspended()) { tud_remote_wakeup(); LOG("[usb] wake\n"); return; }

    // The reader normalises both layouts (see tako_proto.h), so these are
    // replayed verbatim. A short frame means a reader-side bug, not a device
    // quirk to paper over here — drop it loudly.
    if (type == TAKO_MSG_KBD) {
        if (len < TAKO_KBD_LEN) { LOG("[bus] short kbd frame: %u\n", len); return; }
        if (!tud_hid_n_ready(ITF_KEYBOARD)) { LOG("[usb] kbd EP busy\n"); return; }
        tud_hid_n_report(ITF_KEYBOARD, 0, pl, TAKO_KBD_LEN);
    } else if (type == TAKO_MSG_MOUSE) {
        if (len < TAKO_MOUSE_LEN) { LOG("[bus] short mouse frame: %u\n", len); return; }
        if (!tud_hid_n_ready(ITF_MOUSE)) { LOG("[usb] mouse EP busy\n"); return; }
        tud_hid_n_report(ITF_MOUSE, 0, pl, TAKO_MOUSE_LEN);
        LOG("[mse] %02X %02X %02X %02X %02X\n", pl[0], pl[1], pl[2], pl[3], pl[4]);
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
    bool live = (uint32_t)(now - last_tick_ms) < TICK_TIMEOUT_MS;
    if (selected || !live) return;                 // active host stays awake via real input
    if ((uint32_t)(now - last_keepalive_ms) < KEEPALIVE_MS) return;
    if (!tud_hid_n_ready(ITF_KEYBOARD)) return;

    // Inert F13 tap: press one call, release the next (both need a free EP).
    static bool down = false;
    if (!down) {
        uint8_t k[6] = { KEEPALIVE_KEY, 0, 0, 0, 0, 0 };
        tud_hid_n_keyboard_report(ITF_KEYBOARD, 0, 0, k);
        down = true;
    } else {
        tud_hid_n_keyboard_report(ITF_KEYBOARD, 0, 0, NULL);   // release
        down = false;
        last_keepalive_ms = now;
    }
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

    tud_init(BOARD_TUD_RHPORT);
    last_tick_ms = to_ms_since_boot(get_absolute_time());

    LOG("\n[tako] emulator up — addr %u, bus RX GP%d @ %d baud\n",
        my_addr, BUS_RX_PIN, BUS_BAUD);

    for (;;) {
        tud_task();
        while (uart_is_readable(BUS_UART)) bus_feed(uart_getc(BUS_UART));
        keepalive_task(to_ms_since_boot(get_absolute_time()));
        gpio_put(LED_PIN, selected);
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
