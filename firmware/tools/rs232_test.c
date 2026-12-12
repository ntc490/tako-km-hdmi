// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// rs232_test.c — bench test for the reader's HDMI-matrix serial port.
//
// Flash onto the READER Pico in place of reader.uf2 (reflash reader.uf2 after).
// Uses the same pins the reader will: UART0, TX GP12 (pin 16), RX GP13 (pin 17),
// 115200 8N1, through the MAX3232 module.
//
// The reader's native USB becomes a serial console (/dev/ttyACM*):
//   - BEACON mode (at power-up): sends "Tako RS232 test #N  0123...XYZ\r\n" out
//     the port every 500 ms. Anything received on GP13 is shown on the console.
//   - BRIDGE mode: press any key in the console. Beacon stops; what you type goes
//     out GP12, what comes back is shown. With the matrix connected, type
//     GET VER and Enter (Enter sends CRLF). Ctrl-B goes back to beacon mode.
// LED: short blink per beacon line, solid flash while bytes are arriving.
//
// Test setups:
//   1. Loopback: jumper the module's RS-232 out to its RS-232 in (DB9 pins 2-3).
//      Every beacon line comes straight back: shows the whole chain works.
//   2. Null modem to the laptop's USB-RS232 cable: watch the beacon in
//      `picocom -b 115200 /dev/ttyUSB2`, and type there to send bytes back.
//   3. The matrix itself: bridge mode, GET VER.
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"

#define MX_UART   uart0
#define MX_TX_PIN 12
#define MX_RX_PIN 13
#define MX_BAUD   115200
#define LED_PIN   25

int main(void) {
    stdio_init_all();                       // USB CDC console
    gpio_init(LED_PIN); gpio_set_dir(LED_PIN, GPIO_OUT);
    uart_init(MX_UART, MX_BAUD);
    gpio_set_function(MX_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(MX_RX_PIN, GPIO_FUNC_UART);
    gpio_pull_up(MX_RX_PIN);                // idle high if the module isn't connected

    bool beacon = true, at_line_start = true;
    uint32_t n = 0, rx_total = 0, next_beacon = 0, led_off = 0, next_status = 5000;

    while (true) {
        uint32_t now = to_ms_since_boot(get_absolute_time());

        if (beacon && now >= next_beacon) {
            char line[64];
            int len = snprintf(line, sizeof line,
                               "Tako RS232 test #%lu  0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\r\n",
                               (unsigned long)n++);
            uart_write_blocking(MX_UART, (const uint8_t *)line, len);
            gpio_put(LED_PIN, 1); led_off = now + 30;
            next_beacon = now + 500;
        }

        // Received from the RS-232 side: show it, making control chars visible.
        while (uart_is_readable(MX_UART)) {
            uint8_t c = uart_getc(MX_UART);
            rx_total++;
            gpio_put(LED_PIN, 1); led_off = now + 30;
            if (at_line_start) { printf("RX< "); at_line_start = false; }
            if (c == '\n')       { printf("\\n\n"); at_line_start = true; }
            else if (c == '\r')  printf("\\r");
            else if (c >= 0x20 && c < 0x7F) putchar(c);
            else printf("<%02X>", c);
        }

        // Typed in the console.
        int k = getchar_timeout_us(0);
        if (k != PICO_ERROR_TIMEOUT) {
            if (k == 0x02) {                                  // Ctrl-B
                beacon = true;
                printf("\n[beacon mode: line every 500 ms]\n");
            } else {
                if (beacon) {
                    beacon = false;
                    printf("\n[bridge mode: typing goes out GP12; Enter = CRLF; Ctrl-B = beacon]\n");
                }
                if (k == '\r' || k == '\n') uart_puts(MX_UART, "\r\n");
                else uart_putc_raw(MX_UART, (char)k);
                putchar(k == '\r' ? '\n' : k);                // local echo
            }
        }

        if (beacon && now >= next_status) {
            printf("%s[beacon: %lu lines sent, %lu bytes received]\n",
                   at_line_start ? "" : "\n", (unsigned long)n, (unsigned long)rx_total);
            at_line_start = true;
            next_status = now + 5000;
        }
        if (led_off && now >= led_off) { gpio_put(LED_PIN, 0); led_off = 0; }
    }
}
