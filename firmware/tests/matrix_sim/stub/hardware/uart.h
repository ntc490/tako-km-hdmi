// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
#pragma once
typedef struct { int dummy; } uart_inst_t;
extern uart_inst_t sim_uart;
#define uart0 (&sim_uart)
#define UART_PARITY_NONE 0
#define UART0_IRQ 20
void sim_tx(const char *s);
int  sim_rx_ready(void);
char sim_rx_get(void);
static inline void uart_init(uart_inst_t *u, int b) { (void)u; (void)b; }
static inline void uart_set_format(uart_inst_t *u, int a, int b, int c) { (void)u;(void)a;(void)b;(void)c; }
static inline void uart_set_fifo_enabled(uart_inst_t *u, int e) { (void)u; (void)e; }
static inline void uart_set_irq_enables(uart_inst_t *u, int a, int b) { (void)u;(void)a;(void)b; }
static inline void uart_puts(uart_inst_t *u, const char *s) { (void)u; sim_tx(s); }
static inline int  uart_is_readable(uart_inst_t *u) { (void)u; return sim_rx_ready(); }
static inline char uart_getc(uart_inst_t *u) { (void)u; return sim_rx_get(); }
