// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Nathan Crapo
// tusb_config.h — TinyUSB config for the Tako reader (USB HOST via Pico-PIO-USB)
//
// The reader is host-only. The PIO-USB controller is rhport 1; the native USB
// (rhport 0) is unused (board is powered from the shared 5 V rail).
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

// ---- Host, on the PIO-USB controller (rhport 1) ----------------------------
#define CFG_TUH_ENABLED           1
#define CFG_TUH_RPI_PIO_USB       1        // use Pico-PIO-USB as a host controller
#define BOARD_TUH_RHPORT          1
#define CFG_TUH_MAX_SPEED         OPT_MODE_FULL_SPEED

// Keyboard + trackball, either on two root ports or behind one hub (the hub is
// itself a device, so: hub + kbd + mouse = 3).
#define CFG_TUH_HUB               1
#define CFG_TUH_DEVICE_MAX        (4 * CFG_TUH_HUB + 1)   // hub + up to 3-4 devices

// Whole config descriptor must fit here or enumeration silently aborts
// (usbh.c: TU_ASSERT(total_len <= CFG_TUH_ENUMERATION_BUFSIZE)). Gaming mice and
// multi-interface keyboards routinely blow past the 256-byte default.
#define CFG_TUH_ENUMERATION_BUFSIZE 512

// HID host interfaces, summed over EVERY attached device. Keyboards often have
// 3-4 (boot kbd, NKRO, consumer, vendor/RGB) and QMK mice 2-3; once these run
// out, later interfaces are silently skipped, so plug-in order decides which
// device works. ~128 bytes each, so be generous.
#define CFG_TUH_HID               8
#define CFG_TUH_HID_EPIN_BUFSIZE  64
#define CFG_TUH_HID_EPOUT_BUFSIZE 64

// ---- Enumeration trace (TAKO_USB_TRACE, see CMakeLists.txt) -----------------
// TinyUSB's own debug log, level 2 = every enumeration step. Its printf runs on
// core1 inside tuh_task, so it's routed to tako_trace_printf (reader.c), which
// only formats into a ring buffer; core0 drains that to the debug UART.
#if TAKO_USB_TRACE
#undef  CFG_TUSB_DEBUG                   // the SDK sets 0 on the command line
#define CFG_TUSB_DEBUG            2
#define CFG_TUSB_DEBUG_PRINTF     tako_trace_printf
#endif

#endif // _TUSB_CONFIG_H_
