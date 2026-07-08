# Tako — Firmware

RP2040 firmware for the Tako KM switch. See [`../docs`](../docs) for the design.

```
firmware/
├── CMakeLists.txt          # builds the reader (emulator target added later)
├── pico_sdk_import.cmake    # standard SDK locator
├── common/
│   └── tako_proto.h         # inter-Pico bus frame (shared reader/emulator)
└── reader/
    ├── reader.c             # reader main loop (USB host, hotkey, bus, keep-awake)
    └── tusb_config.h        # TinyUSB host config (PIO-USB on rhport 1)
```

## Prerequisites

- **Raspberry Pi Pico SDK** — clone it and set `PICO_SDK_PATH`:
  ```
  git clone -b master --recurse-submodules https://github.com/raspberrypi/pico-sdk
  export PICO_SDK_PATH=$PWD/pico-sdk
  ```
- **Toolchain:** `cmake`, `arm-none-eabi-gcc` (gcc-arm-none-eabi), `make` (or Ninja).
- **Pico-PIO-USB** is fetched automatically by CMake (FetchContent) — no manual step.

## Build

```
cd firmware
cmake -B build -DPICO_BOARD=pico
cmake --build build -j
```

Output: `build/reader.uf2`. Hold **BOOTSEL**, plug the reader Pico into a PC, and
copy `reader.uf2` onto the `RPI-RP2` drive.

> The reader is powered from the shared 5 V rail in the real rig; the native USB
> port is used only for flashing/BOOTSEL, not for the host function.

## What builds today

- **reader** — the brain: PIO-USB host for the keyboard/trackball, hotkey → active
  host, HID forwarding over the 1-wire bus, and the keep-awake "live" tick.

Not yet: the **emulator** target (one per computer) and any HDMI-matrix hotkey.

## Config knobs (top of `reader/reader.c`)

| Macro | Default | Meaning |
|---|---|---|
| `N_HOSTS` | 4 | computers on the bus |
| `PIN_USB_DP` | 0 | PIO-USB D+ (D− = next pin) |
| `BUS_TX_PIN` / `BUS_BAUD` | 8 / 1 Mbps | reader→emulator bus |
| `HK_LEADER` | `HID_KEY_F24` | hotkey leader (map it in QMK); then digit 1..N |
| `LIVE_TIMEOUT_MS` | 300 000 | 5 min of no input → go idle / stop ticks |
| `TICK_PERIOD_MS` | 30 000 | "live" tick cadence (30 s) |

## Notes / known trade-offs

- Keyboard is put in **boot protocol** (8-byte reports) for simple, reliable
  hotkey detection — 6KRO, no NKRO. Fine for typing/Emacs; revisit with
  report-protocol parsing if you ever need NKRO.
- The mouse/trackball is forwarded **raw** (report protocol) to preserve the
  scroll wheel; the emulator's HID descriptor must match the trackball.
- The SDK's `tinyusb_host` provides the host *stack* but no host-controller
  *driver*, so `CMakeLists.txt` explicitly adds TinyUSB's `hcd_pio_usb.c` glue —
  otherwise you get undefined `hcd_*` at link time. (Already handled.)

**Verified:** builds clean with pico-sdk (rp2040) + `arm-none-eabi-gcc` 16.1.0 →
`reader.uf2`, ~51 KB flash / ~12 KB RAM.
