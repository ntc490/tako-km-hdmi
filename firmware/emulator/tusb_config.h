// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// tusb_config.h — TinyUSB config for a Tako emulator (USB DEVICE)
//
// Composite HID device: keyboard (itf 0) + mouse (itf 1), on the native USB port
// (rhport 0). Host-controller / PIO-USB is not used here.
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#include "tusb_option.h"

#define CFG_TUSB_MCU              OPT_MCU_RP2040
#define CFG_TUSB_OS               OPT_OS_PICO
#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif
#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN        __attribute__((aligned(4)))
#endif

// ---- Device on the native controller (rhport 0) ----------------------------
#define CFG_TUD_ENABLED           1
#define BOARD_TUD_RHPORT          0
#define CFG_TUD_MAX_SPEED         OPT_MODE_FULL_SPEED
#define CFG_TUD_ENDPOINT0_SIZE    64

// Two HID interfaces (keyboard + mouse); nothing else.
#define CFG_TUD_HID               3   // keyboard, mouse, vendor (Sumi link)
#define CFG_TUD_CDC               0
#define CFG_TUD_MSC               0
#define CFG_TUD_MIDI              0
#define CFG_TUD_VENDOR            0

#define CFG_TUD_HID_EP_BUFSIZE    64  // vendor reports are 64 bytes; kbd/mouse EPs stay 16

#endif // _TUSB_CONFIG_H_
