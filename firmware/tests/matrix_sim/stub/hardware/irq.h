// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
#pragma once
typedef void (*irq_handler_t)(void);
extern irq_handler_t sim_isr;
static inline void irq_set_exclusive_handler(int n, irq_handler_t h) { (void)n; sim_isr = h; }
static inline void irq_set_enabled(int n, int e) { (void)n; (void)e; }
