// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef uint64_t absolute_time_t;
extern uint32_t sim_ms;
static inline absolute_time_t get_absolute_time(void) { return sim_ms; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return (uint32_t)t; }
