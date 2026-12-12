// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// link_test.c — bench test for the reader <-> emulator wiring.
//
// Flash onto the READER Pico in place of reader.uf2 (reflash reader.uf2 after).
// Emulators run their normal firmware (it answers PINGs). The reader's native USB
// is a serial console (/dev/ttyACM*).
//
// Ten times a second the reader PINGs addresses 0-3 in turn on the bus (GP8), and
// listens on all four return lines at once:
//   addr 0 -> GP9  (pin 12, UART1 RX)      addr 2 -> GP11 (pin 15, PIO1)
//   addr 1 -> GP10 (pin 14, PIO1)          addr 3 -> GP15 (pin 20, PIO1)
// A PONG proves the bus reached that emulator AND its return wire works. A PONG
// on the wrong pin means the straps and the return wires disagree.
//
// Console keys: f = fast (back-to-back pings, a stress test), s = slow (default),
//               r = reset the counters.
// No KBD/MOUSE/TICK frames are sent: the computers see nothing typed.
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/pio.h"
#include "hardware/irq.h"
#include "tako_proto.h"
#include "uart_rx.pio.h"

#define BUS_UART   uart1
#define BUS_TX_PIN 8
#define RET0_PIN   9          // UART1 RX
#define BUS_BAUD   1000000
#define LED_PIN    25
#define N_ADDR     4
#define PONG_WAIT_US 2000     // a PONG takes ~0.4 ms on the wire after the PING

static const uint ret_pin[N_ADDR] = { 9, 10, 11, 15 };
static PIO pio = pio1;

typedef struct {               // per return line: frame parser
    int st; uint8_t addr, type, len, idx, pl[TAKO_MAX_PAYLOAD];
} parser_t;
static parser_t par[N_ADDR];

typedef struct {               // per address
    uint32_t pings, pongs, bad_payload, lost, lat_sum_us, lat_max_us;
    int wrong_line;            // last line index a PONG for this addr arrived on, if wrong
    uint16_t emu_crc_err, emu_frames_ok;
} stats_t;
static stats_t st[N_ADDR];
static uint32_t line_crc_err[N_ADDR], line_bytes[N_ADDR];

static uint32_t ping_seq;
static int      waiting = -1;        // addr of the outstanding ping
static uint64_t ping_t0;
static uint8_t  ping_pl[TAKO_PING_MAX];

static void send_ping(int addr) {
    ping_seq++;
    memcpy(ping_pl, &ping_seq, 4);
    for (int i = 4; i < TAKO_PING_MAX; i++)       // includes 0xAA sometimes: tests resync
        ping_pl[i] = (uint8_t)(ping_seq * 37 + i * 0x55);
    uint8_t f[4 + TAKO_PING_MAX + 1];
    f[0] = TAKO_START; f[1] = (uint8_t)addr; f[2] = TAKO_MSG_PING; f[3] = TAKO_PING_MAX;
    memcpy(&f[4], ping_pl, TAKO_PING_MAX);
    f[4 + TAKO_PING_MAX] = tako_crc8(&f[1], 3 + TAKO_PING_MAX);
    uart_write_blocking(BUS_UART, f, sizeof f);
    st[addr].pings++;
    waiting = addr;
    ping_t0 = time_us_64();
}

static void got_frame(int line, const parser_t *p) {
    if (p->type != TAKO_MSG_PONG || p->addr >= N_ADDR) return;
    stats_t *s = &st[p->addr];
    if (line != p->addr) s->wrong_line = line;
    if (p->len != TAKO_PING_MAX + 4 || memcmp(p->pl, ping_pl, TAKO_PING_MAX) != 0
        || waiting != p->addr) {
        s->bad_payload++;
        return;
    }
    uint32_t lat = (uint32_t)(time_us_64() - ping_t0);
    s->pongs++;
    s->lat_sum_us += lat;
    if (lat > s->lat_max_us) s->lat_max_us = lat;
    s->emu_crc_err   = p->pl[TAKO_PING_MAX]     | (p->pl[TAKO_PING_MAX + 1] << 8);
    s->emu_frames_ok = p->pl[TAKO_PING_MAX + 2] | (p->pl[TAKO_PING_MAX + 3] << 8);
    waiting = -1;
    gpio_put(LED_PIN, 1);
}

static void feed(int line, uint8_t b) {
    parser_t *p = &par[line];
    line_bytes[line]++;
    switch (p->st) {
    case 0: if (b == TAKO_START) p->st = 1; break;
    case 1: p->addr = b; p->st = 2; break;
    case 2: p->type = b; p->st = 3; break;
    case 3: p->len = b; p->idx = 0;
            p->st = (b > TAKO_MAX_PAYLOAD) ? 0 : (b ? 4 : 5); break;
    case 4: p->pl[p->idx++] = b; if (p->idx == p->len) p->st = 5; break;
    case 5: {
        uint8_t buf[3 + TAKO_MAX_PAYLOAD] = { p->addr, p->type, p->len };
        memcpy(&buf[3], p->pl, p->len);
        if (tako_crc8(buf, 3u + p->len) == b) got_frame(line, p);
        else line_crc_err[line]++;
        p->st = 0;
        break;
    }
    }
}

// PIO RX FIFOs hold only 8 bytes (80 us at 1 Mbaud), and the main loop can stall
// for much longer (USB console). So an interrupt drains them into ring buffers.
// The hardware UART's 32-byte FIFO holds a whole PONG, so GP9 is polled.
#define RING 256
static volatile uint8_t  ring[N_ADDR][RING];
static volatile uint16_t ring_head[N_ADDR];
static uint16_t          ring_tail[N_ADDR];
static volatile uint32_t ring_overflow[N_ADDR];

static void pio_rx_isr(void) {
    for (int i = 1; i < N_ADDR; i++) {
        uint8_t c;
        while (uart_rx_program_getc(pio, (uint)(i - 1), &c)) {
            uint16_t h = ring_head[i];
            if ((uint16_t)(h - ring_tail[i]) >= RING) { ring_overflow[i]++; continue; }
            ring[i][h % RING] = c;
            ring_head[i] = h + 1;
        }
    }
}

static void poll_lines(void) {
    while (uart_is_readable(BUS_UART)) feed(0, (uint8_t)uart_getc(BUS_UART));
    for (int i = 1; i < N_ADDR; i++)
        while (ring_tail[i] != ring_head[i]) {
            feed(i, ring[i][ring_tail[i] % RING]);
            ring_tail[i]++;
        }
}

static void report(bool fast) {
    printf("\n%s  addr  return-pin  pings   pongs    lost  bad  lat avg/max us  emu bus crc-err/ok  line crc-err\n",
           fast ? "[fast]" : "[slow]");
    for (int a = 0; a < N_ADDR; a++) {
        stats_t *s = &st[a];
        const char *verdict = s->pongs ? "OK" : (line_bytes[a] ? "noise?" : "no reply");
        printf("        %d     GP%-2u     %7lu %7lu %7lu %4lu   %5lu/%-5lu       %5u/%-5u        %lu   %s\n",
               a, ret_pin[a], (unsigned long)s->pings, (unsigned long)s->pongs,
               (unsigned long)s->lost, (unsigned long)s->bad_payload,
               (unsigned long)(s->pongs ? s->lat_sum_us / s->pongs : 0),
               (unsigned long)s->lat_max_us, s->emu_crc_err, s->emu_frames_ok,
               (unsigned long)line_crc_err[a], verdict);
        if (ring_overflow[a])
            printf("        ^ %lu bytes lost to ring overflow on GP%u\n",
                   (unsigned long)ring_overflow[a], ret_pin[a]);
        if (s->wrong_line >= 0)
            printf("        ^ addr %d answered on GP%u (expected GP%u): strap or return wire swapped\n",
                   a, ret_pin[s->wrong_line], ret_pin[a]);
    }
}

static void reset_stats(void) {
    memset(st, 0, sizeof st);
    for (int a = 0; a < N_ADDR; a++) st[a].wrong_line = -1;
    memset(line_crc_err, 0, sizeof line_crc_err);
    memset(line_bytes, 0, sizeof line_bytes);
}

int main(void) {
    stdio_init_all();
    gpio_init(LED_PIN); gpio_set_dir(LED_PIN, GPIO_OUT);

    uart_init(BUS_UART, BUS_BAUD);
    uart_set_format(BUS_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BUS_UART, true);
    gpio_set_function(BUS_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(RET0_PIN, GPIO_FUNC_UART);
    gpio_pull_up(RET0_PIN);

    uint offset = pio_add_program(pio, &uart_rx_program);
    for (int i = 1; i < N_ADDR; i++)
        uart_rx_program_init(pio, (uint)(i - 1), offset, ret_pin[i], BUS_BAUD);
    irq_set_exclusive_handler(PIO1_IRQ_0, pio_rx_isr);
    irq_set_priority(PIO1_IRQ_0, PICO_HIGHEST_IRQ_PRIORITY);   // above USB stdio
    pio_set_irq0_source_mask_enabled(pio, (1u << pis_sm0_rx_fifo_not_empty) |
                                          (1u << pis_sm1_rx_fifo_not_empty) |
                                          (1u << pis_sm2_rx_fifo_not_empty), true);
    irq_set_enabled(PIO1_IRQ_0, true);

    reset_stats();
    bool fast = false;
    int next_addr = 0;
    uint64_t next_round = 0, next_report = time_us_64() + 2000000;

    while (true) {
        uint64_t now = time_us_64();
        poll_lines();

        if (waiting >= 0 && now - ping_t0 > PONG_WAIT_US) {
            st[waiting].lost++;
            waiting = -1;
        }
        if (waiting < 0 && (fast || now >= next_round)) {
            send_ping(next_addr);
            next_addr = (next_addr + 1) % N_ADDR;
            if (next_addr == 0) next_round = now + 100000;      // 10 rounds/s when slow
        }
        if (now >= next_report) {
            report(fast);
            next_report = now + 2000000;
            gpio_put(LED_PIN, 0);
        }

        int k = getchar_timeout_us(0);
        if (k == 'f') { fast = true;  reset_stats(); printf("\n[fast: back-to-back pings]\n"); }
        if (k == 's') { fast = false; reset_stats(); printf("\n[slow: 10 rounds/s]\n"); }
        if (k == 'r') { reset_stats(); printf("\n[counters reset]\n"); }
    }
}
