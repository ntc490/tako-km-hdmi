# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo

cmake_minimum_required(VERSION 3.13)

# Pulls in the Pico SDK. Expects PICO_SDK_PATH in the environment (or -DPICO_SDK_PATH=...).
include(pico_sdk_import.cmake)

# The firmware version, reported over DP (HELLO, and the emulators' status).
# Bump it with any change worth telling apart; both images share it.
project(tako VERSION 0.8.0 LANGUAGES C CXX ASM)
set(CMAKE_C_STANDARD   11)
set(CMAKE_CXX_STANDARD 17)

# The git commit, as the build number (low 32 bits of the hash; 0 outside git).
# Read at configure time: re-run cmake (or `make rebuild_cache`) after a commit.
execute_process(COMMAND git rev-parse --short=8 HEAD
                WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
                OUTPUT_VARIABLE TAKO_GIT_HASH OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET RESULT_VARIABLE TAKO_GIT_RC)
if(NOT TAKO_GIT_RC EQUAL 0 OR TAKO_GIT_HASH STREQUAL "")
    set(TAKO_GIT_HASH "0")
endif()
set(TAKO_VERSION_DEFS
    TAKO_FW_MAJOR=${PROJECT_VERSION_MAJOR}
    TAKO_FW_MINOR=${PROJECT_VERSION_MINOR}
    TAKO_FW_PATCH=${PROJECT_VERSION_PATCH}
    TAKO_FW_BUILD=0x${TAKO_GIT_HASH}u)

pico_sdk_init()

# Bring-up logging over a spare UART (see firmware/README.md). Costs a little
# flash and a blocking printf on the app core, so turn it off for a final build:
#   cmake -B build -DPICO_BOARD=pico -DTAKO_DEBUG=OFF
option(TAKO_DEBUG "Enable the bring-up debug console on a spare UART" ON)
# Reader only: TinyUSB's own enumeration log (level 2) on the same console.
# Verbose; for chasing devices that never mount. Needs TAKO_DEBUG.
#   cmake -B build -DTAKO_USB_TRACE=ON
option(TAKO_USB_TRACE "Reader: trace TinyUSB host enumeration to the debug console" OFF)
# Reader only: print raw and forwarded keyboard/mouse reports (the first few
# after each mount, then two a second). For layout bugs with a new device; it
# logs what you type, so leave it off otherwise. Needs TAKO_DEBUG.
#   cmake -B build -DTAKO_LOG_REPORTS=ON
option(TAKO_LOG_REPORTS "Reader: log keyboard/mouse reports to the debug console" OFF)
# Reader system clock (kHz). Pico-PIO-USB needs 120000 or 240000. 240 MHz is
# REQUIRED for RP2040-based devices (QMK/KMK keyboards, Ploopy): they answer so
# fast that at 120 MHz the host misses handshakes and enumeration fails at random.
set(TAKO_SYS_KHZ 240000 CACHE STRING "Reader sys clock in kHz (120000 or 240000)")

# --- Pico-PIO-USB: USB host over PIO (fetched automatically) -----------------
include(FetchContent)
FetchContent_Declare(
    Pico-PIO-USB
    GIT_REPOSITORY https://github.com/sekigon-gonnoc/Pico-PIO-USB.git
    # Pinned, so upstream changes arrive only on purpose. 0.7.3's RX-timing
    # rework (PR #216, Oct 2026) once looked like it broke RP2040 devices
    # (QMK/KMK boards, Ploopy); the real cause was handshake timing, fixed by
    # running at 240 MHz. This commit (2026-12-16) includes #216's fix for the
    # receiver getting stuck after an unanswered transaction (empty-report
    # floods) and Nov 2026's faster full-speed ACKs. Re-test those devices
    # through the hub before bumping.
    GIT_TAG        506fd828d181c16af4ac8a1255d9d244746c2220
)
FetchContent_MakeAvailable(Pico-PIO-USB)

# --- reader ------------------------------------------------------------------
add_executable(reader
    reader/reader.c
    reader/matrix.c
    reader/sound.c
    reader/stats.c
)

# The SDK's tinyusb_host provides the host stack (usbh.c) but NOT a host-
# controller driver. Pull in TinyUSB's PIO-USB HCD glue so the hcd_* symbols
# resolve (it's guarded by CFG_TUH_RPI_PIO_USB, which we set in tusb_config.h).
target_sources(reader PRIVATE
    ${PICO_SDK_PATH}/lib/tinyusb/src/portable/raspberrypi/pio_usb/hcd_pio_usb.c
)

target_include_directories(reader PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/reader     # tusb_config.h lives here
    ${CMAKE_CURRENT_LIST_DIR}/common     # tako_proto.h
    ${CMAKE_CURRENT_LIST_DIR}/../protocol  # dp.h
)
target_compile_definitions(reader PRIVATE ${TAKO_VERSION_DEFS})

target_link_libraries(reader PRIVATE
    pico_stdlib
    hardware_pwm
    pico_rand
    pico_multicore
    hardware_uart
    hardware_gpio
    hardware_clocks
    hardware_pio
    hardware_dma
    tinyusb_host
    tinyusb_board
    pico_pio_usb
)

# Native USB port stays free (host stack only) — no USB-CDC stdio, and the device
# stack isn't even compiled in. Neither hardware UART carries stdio either: UART1
# is the emulator bus and UART0 (GP12/GP13) is for the HDMI matrix. The debug
# console is a TX-only PIO UART on PIO1, out GP14 (reader/debug_uart_tx.pio);
# Pico-PIO-USB uses only PIO0.
#
# Don't enable stdio_uart here: the SDK's default UART pins are GP0/GP1, which
# ARE the PIO-USB port, and nothing would enumerate.
pico_generate_pio_header(reader ${CMAKE_CURRENT_LIST_DIR}/reader/debug_uart_tx.pio)
pico_generate_pio_header(reader ${CMAKE_CURRENT_LIST_DIR}/reader/uart_rx.pio)
pico_enable_stdio_usb(reader 0)
pico_enable_stdio_uart(reader 0)
target_compile_definitions(reader PRIVATE TAKO_SYS_KHZ=${TAKO_SYS_KHZ})
if(TAKO_DEBUG)
    target_compile_definitions(reader PRIVATE
        TAKO_DEBUG=1
    )
    if(TAKO_USB_TRACE)
        target_compile_definitions(reader PRIVATE TAKO_USB_TRACE=1)
    endif()
    if(TAKO_LOG_REPORTS)
        target_compile_definitions(reader PRIVATE TAKO_LOG_REPORTS=1)
    endif()
endif()

pico_add_extra_outputs(reader)           # reader.uf2 + .elf/.bin/.map

# --- emulator (one firmware for all; address via strap pins) -----------------
add_executable(emulator
    emulator/emulator.c
    emulator/usb_descriptors.c
)

target_include_directories(emulator PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/emulator   # tusb_config.h
    ${CMAKE_CURRENT_LIST_DIR}/common     # tako_proto.h
    ${CMAKE_CURRENT_LIST_DIR}/../protocol  # dp.h
)
target_compile_definitions(emulator PRIVATE ${TAKO_VERSION_DEFS})

target_link_libraries(emulator PRIVATE
    pico_stdlib
    hardware_uart
    hardware_gpio
    tinyusb_device
    tinyusb_board
)

# Native USB is the HID device to the host — not for stdio. Debug goes out UART1
# on GP4/GP5 (UART0 is the inter-Pico bus receiver on GP1).
pico_enable_stdio_usb(emulator 0)
pico_enable_stdio_uart(emulator ${TAKO_DEBUG})
if(TAKO_DEBUG)
    target_compile_definitions(emulator PRIVATE
        TAKO_DEBUG=1
        PICO_DEFAULT_UART=1
        PICO_DEFAULT_UART_TX_PIN=4
        PICO_DEFAULT_UART_RX_PIN=5
        PICO_DEFAULT_UART_BAUD_RATE=115200
    )
endif()

pico_add_extra_outputs(emulator)         # emulator.uf2

# --- rs232_test: bench test for the reader's matrix port (tools/rs232_test.c) --
# Flash onto the reader temporarily. Native USB is a CDC console here.
add_executable(rs232_test tools/rs232_test.c)
target_link_libraries(rs232_test PRIVATE pico_stdlib hardware_uart)
pico_enable_stdio_usb(rs232_test 1)
pico_enable_stdio_uart(rs232_test 0)
pico_add_extra_outputs(rs232_test)

# --- link_test: reader <-> emulator bus + return-line test (tools/link_test.c) --
# Flash onto the reader temporarily; emulators keep their normal firmware.
add_executable(link_test tools/link_test.c)
target_include_directories(link_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/common)
pico_generate_pio_header(link_test ${CMAKE_CURRENT_LIST_DIR}/reader/uart_rx.pio)
target_link_libraries(link_test PRIVATE pico_stdlib hardware_uart hardware_pio)
pico_enable_stdio_usb(link_test 1)
pico_enable_stdio_uart(link_test 0)
pico_add_extra_outputs(link_test)
