cmake_minimum_required(VERSION 3.13)

# Pulls in the Pico SDK. Expects PICO_SDK_PATH in the environment (or -DPICO_SDK_PATH=...).
include(pico_sdk_import.cmake)

project(tako C CXX ASM)
set(CMAKE_C_STANDARD   11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# --- Pico-PIO-USB: USB host over PIO (fetched automatically) -----------------
include(FetchContent)
FetchContent_Declare(
    Pico-PIO-USB
    GIT_REPOSITORY https://github.com/sekigon-gonnoc/Pico-PIO-USB.git
    GIT_TAG        main          # pin to a release tag once you're happy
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

# Native USB port stays free (host stack only) — no USB-CDC stdio.
# For debug prints later, enable a UART on the now-free GP12/13.
pico_enable_stdio_usb(reader 0)
pico_enable_stdio_uart(reader 0)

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
    tinyusb_device
    tinyusb_board
)

# Native USB is the HID device to the host — not for stdio.
pico_enable_stdio_usb(emulator 0)
pico_enable_stdio_uart(emulator 0)

pico_add_extra_outputs(emulator)         # emulator.uf2
