cmake_minimum_required(VERSION 3.13)

# Pulls in the Pico SDK. Expects PICO_SDK_PATH in the environment (or -DPICO_SDK_PATH=...).
include(pico_sdk_import.cmake)

project(tako C CXX ASM)
set(CMAKE_C_STANDARD   11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# Bring-up logging over a spare UART (see firmware/README.md). Costs a little
# flash and a blocking printf on the app core, so turn it off for a final build:
#   cmake -B build -DPICO_BOARD=pico -DTAKO_DEBUG=OFF
option(TAKO_DEBUG "Enable the bring-up debug console on a spare UART" ON)
# Reader only: TinyUSB's own enumeration log (level 2) on the same console.
# Verbose; for chasing devices that never mount. Needs TAKO_DEBUG.
#   cmake -B build -DTAKO_USB_TRACE=ON
option(TAKO_USB_TRACE "Reader: trace TinyUSB host enumeration to the debug console" OFF)
# Reader system clock (kHz). Pico-PIO-USB needs 120000 or 240000. 240 MHz is
# REQUIRED for RP2040-based devices (QMK/KMK keyboards, Ploopy): they answer so
# fast that at 120 MHz the host misses handshakes and enumeration fails at random.
set(TAKO_SYS_KHZ 240000 CACHE STRING "Reader sys clock in kHz (120000 or 240000)")

# --- Pico-PIO-USB: USB host over PIO (fetched automatically) -----------------
include(FetchContent)
FetchContent_Declare(
    Pico-PIO-USB
    GIT_REPOSITORY https://github.com/sekigon-gonnoc/Pico-PIO-USB.git
    # Pinned. Tracking `main` once pulled in 0.7.3's RX-timing rework (PR #216,
    # Oct 2026) without anyone noticing, and RP2040 devices (QMK/KMK boards,
    # Ploopy) then failed enumeration. This commit (2026-07-22) + 240 MHz is the
    # combination verified on hardware. Re-test those devices before bumping.
    GIT_TAG        5a37a66dc5d3fbe0ef3cdbeda923a757440f984f
)
FetchContent_MakeAvailable(Pico-PIO-USB)

# --- reader ------------------------------------------------------------------
add_executable(reader
    reader/reader.c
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
)

target_link_libraries(reader PRIVATE
    pico_stdlib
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
# stack isn't even compiled in. Debug goes out UART0 on GP12/GP13 instead.
#
# The SDK's default UART pins are GP0/GP1 — which ARE the PIO-USB port. Leaving
# that default in place would hand the USB data lines to the UART peripheral and
# nothing would ever enumerate, so the pins are overridden explicitly.
pico_enable_stdio_usb(reader 0)
pico_enable_stdio_uart(reader ${TAKO_DEBUG})
target_compile_definitions(reader PRIVATE TAKO_SYS_KHZ=${TAKO_SYS_KHZ})
if(TAKO_DEBUG)
    target_compile_definitions(reader PRIVATE
        TAKO_DEBUG=1
        PICO_DEFAULT_UART=0
        PICO_DEFAULT_UART_TX_PIN=12
        PICO_DEFAULT_UART_RX_PIN=13
        PICO_DEFAULT_UART_BAUD_RATE=115200
    )
    if(TAKO_USB_TRACE)
        target_compile_definitions(reader PRIVATE TAKO_USB_TRACE=1)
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
)

target_link_libraries(emulator PRIVATE
    pico_stdlib
    hardware_uart
    hardware_gpio
    hardware_flash
    hardware_sync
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
