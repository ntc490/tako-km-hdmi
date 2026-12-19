# Tako — Firmware

RP2040 firmware for the Tako KM switch. See [`../docs`](../docs) for the design.

```
firmware/
├── CMakeLists.txt           # builds both targets
├── pico_sdk_import.cmake    # standard SDK locator
├── common/
│   ├── tako_proto.h         # inter-Pico bus frame + canonical HID payloads
│   └── tako_host_proto.h    # Sumi app <-> reader messages (mirrored by sumi/src/sumi/proto.py)
├── reader/
│   ├── reader.c             # reader main loop (USB host, hotkey, bus, keep-awake)
│   ├── debug_uart_tx.pio    # debug console TX on GP14 (PIO1)
│   ├── uart_rx.pio          # return-line receivers (PIO1)
│   ├── matrix.c / matrix.h  # HDMI matrix link and desk modes (UART0, GP12/GP13)
│   ├── sound.c / sound.h    # piezo feedback (PWM, GP16)
│   ├── stats.c / stats.h    # pedometer: key / click counts, 24 h per-minute ring
│   └── tusb_config.h        # TinyUSB host config (PIO-USB on rhport 1)
├── emulator/
│   ├── emulator.c           # emulator main loop (bus RX, HID replay, keepalive, Sumi relay)
│   ├── usb_descriptors.c    # composite HID keyboard + mouse + vendor (Sumi link)
│   └── tusb_config.h        # TinyUSB device config (native USB on rhport 0)
├── tests/matrix_sim/        # runs matrix.c on the PC against a fake matrix
├── tests/stats_sim/         # checks the pedometer counters (stats.c) on the PC
├── tools/                   # bench-test firmware, flashed onto the reader temporarily
│   ├── rs232_test.c         # HDMI matrix port (GP12/GP13 via MAX3232)
│   └── link_test.c          # bus + return lines (PING/PONG)
└── qmk/
    └── tako_keymap_snippet.c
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

Output: `build/reader.uf2` and `build/emulator.uf2`.

**First flash:** hold **BOOTSEL**, plug the Pico into a computer, and copy the
`.uf2` onto the `RPI-RP2` drive.

**After that, from Sumi:** **Firmware ▾** in the Sumi window, or `sumi bootloader`,
reboots any Pico into its bootloader, no buttons or unplugging needed:
- **An emulator:** it stays powered from the rail, so its `RPI-RP2` drive appears
  on the computer it's plugged into. Copy `emulator.uf2` onto it there, or plug a
  different computer into that emulator if this one can't mount USB drives.
- **The reader:** the keyboard and mouse stop everywhere. Unplug the reader's power
  and plug a computer into that port instead (the other computers keep the rail
  up through their emulators). Copy `reader.uf2`, then put the power back.

**Versions.** Both images carry the version in `CMakeLists.txt` (`project(tako
VERSION ...)`) and the git commit, read when cmake runs: re-run `cmake ..`
after committing so the build number is right. `sumi emulators` shows them.

**Moving to 0.8.0 (DP).** 0.8.0 changed the Sumi protocol from Tako's own (7)
to DP. An older emulator can't relay DP, and older Sumi can't speak it, so go
in this order, with the **old** Sumi still running:
1. From one computer (A), send every *other* emulator to its bootloader and
   flash `emulator.uf2` on it.
2. From A, send the reader to its bootloader and flash `reader.uf2`.
3. Update Sumi on another computer and restart its daemon. From there,
   `sumi bootloader 1` (A's emulator number) and flash it on A. Then update
   Sumi everywhere.

Or flash any of them with BOOTSEL.

The piezo plays three falling notes as the Pico goes. `picotool load -x
<file>.uf2` works too, without mounting the drive.

> The reader is powered from the shared 5 V rail in the real rig; the native USB
> port is used only for flashing/BOOTSEL, not for the host function.

## What builds today

- **reader** — the brain: PIO-USB host for the keyboard/trackball, hotkey → active
  host, HID forwarding over the 1-wire bus, and the keep-awake "live" tick.
- **emulator** — one per computer: composite HID keyboard+mouse on the native USB
  port, replays bus frames addressed to it, taps Shift to keep a non-selected host
  awake. `build/emulator.uf2`.

Not yet: any HDMI-matrix hotkey.

## Switching hosts

tmux-style: press the prefix **Hyper+H** (Ctrl+Alt+GUI+Shift+H), then one key:

| Key | Action |
|---|---|
| `;` | last host (toggle back and forth) |
| `1`–`4` | that host |
| `n` / `p` | next / previous host (cycles through `HK_CYCLE_HOSTS`) |
| `h` / `l` (or `←` / `→`) | the computer on the screen to the left / right, in the current desk mode |
| `w` | add/remove the current host from the keep-awake session (see below) |
| `s` | sound feedback on / off (a piezo on GP16; back on after a reader power cycle) |
| `m`, then `w` / `t` / `m` / `r` | desk mode: work / thinkpad / mac-mini, or re-link the central display ([plan](../docs/plan-hdmi-modes.md)) |
| `Esc`, anything else, or 2 s | cancel |

`h` / `l` walk the screens left to right: the ThinkPad's built-in screen, the
central display, the secondary display. Screens showing the computer you're
already on are skipped (in thinkpad mode, `l` from the ThinkPad goes straight to
the Mac mini). Nothing happens at either edge. From a computer on no screen
(the MacBook in thinkpad mode), either key goes to the central display's.

**Sounds** (with a piezo on GP16, [pinout](../docs/pinout.md)): a short low tick
when Hyper+H is ready for a command; on every switch, the host number in Morse:
host 1 `.` (E), 2 `..` (I), 3 `...` (S), 4 `.-` (A), an octave lower if you were
already there; a low buzz for an edge, an unknown key or a timeout; rising / falling notes for keep-awake on / off; a chime when a desk
mode finishes (two low notes if it failed); a tick when Hyper+C is stored.

Works on any keyboard — no keyboard firmware changes. The command key can be
pressed with or without the modifiers still held (home-row mods), and nothing
from the prefix through the command reaches any host, apart from an extra
Right Ctrl tap under Hyper that stops Windows acting on a bare Hyper/Win tap
(a lone modifier: macOS doesn't beep and terminals print nothing).

### Keep-awake session

Only hosts you're using are kept awake while you work on another one. A host
**joins** when you type on it (3 key presses) and **leaves** when it sleeps,
turns off, or has had no input for just under its lock time (5 min for now:
`HOST_LOCK_MS` in `emulator/emulator.c`). `Hyper+H w` adds or removes the
host you're on by hand. Its emulator's LED shows **three quick flashes =
joined**, **one long flash = left**. Nothing is saved; a reboot starts empty.
See [docs/firmware.md](../docs/firmware.md) for the reasoning.

## Config knobs (top of `reader/reader.c`)

| Macro | Default | Meaning |
|---|---|---|
| `N_HOSTS` | 4 | computers on the bus |
| `PIN_USB_DP` | 0 | PIO-USB host port 0: D+ GP0, D− GP1 |
| `USE_SECOND_PORT` | 0 | add a second root port on GP2/GP3. **Off**: one port with a hub is the normal build |
| `BUS_TX_PIN` / `BUS_BAUD` | 8 / 1 Mbps | reader→emulator bus |
| `HK_PREFIX_KEY` | `HID_KEY_H` | switch prefix: **Hyper** (Ctrl+Alt+GUI+Shift) + this key |
| `HK_TIMEOUT_MS` | 2000 | window for the command key after the prefix |
| `HK_CYCLE_HOSTS` | 3 | hosts that `n`/`p` cycle through — set to how many emulators are connected |
| `HK_MASK_MODS` | Right Ctrl, then Left Ctrl, Right/Left Shift | first one not already held is tapped under Hyper so the host never sees a bare modifier tap |
| `LIVE_TIMEOUT_MS` | 60 000 | 60 s of no input → idle: emulators stop keep-awakes at once |
| `TICK_PERIOD_MS` | 10 000 | tick cadence, live or idle; emulators treat 25 s of silence as "reader gone" |

## Bring-up: the debug console

Both targets log over a spare TX pin. You need a 3.3 V USB-serial adapter (GND to
Pico GND, adapter RX to the Pico TX below); **115200 8N1**, TX only.

| Target | UART | TX pin | Why there |
|---|---|---|---|
| reader | PIO1 (software UART) | **GP14** (pin 19) | PIO-USB owns PIO0 and GP0–GP3; UART1 is the bus; UART0 (GP12/GP13) is for the HDMI matrix |
| emulator | UART1 | **GP4** (pin 6) | UART0 RX (GP1) is the bus receiver |

> The reader must not use the SDK's stdio UART: its default pins are GP0/GP1,
> the PIO-USB data lines. `CMakeLists.txt` keeps it off and the console is a
> PIO program (`reader/debug_uart_tx.pio`).

```
screen /dev/ttyUSB0 115200      # or: picocom -b 115200 /dev/ttyUSB0
```

Logging is on by default. For a final build: `cmake -B build -DPICO_BOARD=pico -DTAKO_DEBUG=OFF`.

**Device never mounts?** `cmake -B build -DTAKO_USB_TRACE=ON` adds TinyUSB's own
enumeration log (level 2) to the reader console — every reset, descriptor
request and error. It's buffered on core1 and printed from core0, so it doesn't
disturb PIO-USB timing, but it's verbose; turn it back off afterwards. A
`[dev] mount` line means the whole device configured; if it never appears, the
trace shows the last step that ran.

**New keyboard or mouse acting oddly?** `cmake -B build -DTAKO_LOG_REPORTS=ON`
adds the `[kbd]`/`[mse]` lines below: each report as the device sent it (`raw`)
and as forwarded (`wire`), the first 8 after each mount, then one per 500 ms so
the console can keep up. It logs what you type, so turn it back off afterwards.

What the reader prints — one line per HID interface at mount, then (with
`TAKO_LOG_REPORTS`) reports:

```
[tako] reader up — PIO-USB D+ GP0 (single port), bus GP8 @ 1000000 baud
[usb] mount dev=1 itf=0 vid=046D pid=C52B itf_proto=1 -> keyboard
[usb] mount dev=1 itf=1 vid=046D pid=C52B itf_proto=0 -> IGNORED
[usb] mount dev=2 itf=0 vid=046D pid=4082 itf_proto=2 -> mouse
[mse] raw   00 03 FE 00
[mse] wire  00 03 FE 00 00
```

`itf_proto` is the device's own `bInterfaceProtocol`: 1 = boot keyboard,
2 = boot mouse, 0 = neither (then the report descriptor decides). `IGNORED` is
normal and expected — a keyboard's consumer-control/vendor interfaces show up
that way, and forwarding them would inject junk.

### Keyboard and mouse on one port

Port 0 (GP0/GP1) is the only one soldered, and that's the normal build: a USB
hub on it carries the keyboard, the mouse and any wireless receiver. Hub
support is compiled in (`CFG_TUH_HUB`) and the device budget is a hub plus four
devices; expect a `mount` line for each. Hubs have worked reliably (several
tested). Without a hub, one device plugs in directly; a second root port on
GP2/GP3 (`USE_SECOND_PORT`) is there for a build that wants two sockets.

## Notes / known trade-offs

- **Resolved: hub hot-swap used to wedge the reader** (once, swapping one hub
  for another left it accepting nothing until a power cycle). It hasn't happened
  since the later USB-host fixes. If it ever recurs: run the `TAKO_USB_TRACE`
  build and note whether the LED and console still respond before
  power-cycling.
- **The reader runs at 240 MHz** (`TAKO_SYS_KHZ`, CMake). RP2040-based devices
  (QMK/KMK boards, the Ploopy) answer handshakes in hardware, very fast; at
  120 MHz the PIO-USB host intermittently misses them (and they miss its
  acknowledgements), so enumeration dies at a random step — `on EP 00 with
  0 bytes: FAILED` in the `TAKO_USB_TRACE` log. Slower devices (NIZ Plum,
  Logitech receiver) work either way. 240 MHz is a mild overclock; the reader
  raises the core voltage to 1.15 V before switching.
- **Pico-PIO-USB is pinned** to commit `506fd82` (2026-12-16) in `CMakeLists.txt`.
  It used to track `main`, which silently pulled in 0.7.3's RX-timing rework;
  that got the blame for the RP2040-device failures above, so it was pinned
  back to `5a37a66` (2026-07-22). The real fix was 240 MHz. The current pin
  brings back 0.7.3's fix for the receiver getting stuck after an unanswered
  transaction, which caused floods of empty HID reports until the hub was
  replugged. Re-test a QMK device and the Ploopy through the hub before
  bumping it.
- Keyboard is put in **boot protocol** (8-byte reports) for simple, reliable
  hotkey detection — 6KRO, no NKRO. Fine for typing/Emacs; revisit with
  report-protocol parsing if you ever need NKRO.
- **The mouse is put in boot protocol too.** A mouse's
  *report*-protocol layout is device-specific — it may lead with a report ID and
  may use 16-bit axes — so it cannot be forwarded verbatim to a fixed descriptor.
  Boot protocol gives a guaranteed `[buttons][dx][dy]` (+ wheel on most devices),
  which is what `tako_proto.h` defines as the wire format. The cost: on a mouse
  that only reports the wheel in report protocol, scroll is lost — check the
  `[mse] raw` bytes (`TAKO_LOG_REPORTS`) before deciding that's your device.
  - This is done via `tuh_hid_set_default_protocol()` before `tuh_init()`, so
    TinyUSB sends SET_PROTOCOL itself while configuring each interface. **Never
    issue a control transfer from `tuh_hid_mount_cb`**: it runs mid-enumeration,
    the next interface's setup then finds the control pipe busy and fails
    silently, and every later interface never mounts. (Symptom: a Logitech
    receiver's keyboard interface mounts — LED lights — but its mouse never does.)
- A device that declares no boot interface (`itf_proto=0`) stays in report
  protocol; the reader classifies it from its report descriptor and strips a
  leading report ID, but assumes 8-bit axes. If such a mouse misbehaves, the
  `[mse] raw` line (`TAKO_LOG_REPORTS`) is the place to start.
- `CFG_TUH_ENUMERATION_BUFSIZE` is **512**. The whole config descriptor must fit
  or TinyUSB aborts enumeration *silently* — the 256-byte default is not enough
  for some multi-interface keyboards and gaming mice. Symptom: no `mount` line
  at all.
- The SDK's `tinyusb_host` provides the host *stack* but no host-controller
  *driver*, so `CMakeLists.txt` explicitly adds TinyUSB's `hcd_pio_usb.c` glue —
  otherwise you get undefined `hcd_*` at link time. (Already handled.)

**Verified:** both targets build clean with pico-sdk (rp2040) +
`arm-none-eabi-gcc` 16.1.0, with `TAKO_DEBUG` on and off →
`reader.uf2` (~56 KB flash / ~12 KB RAM), `emulator.uf2` (~35 KB / ~3 KB).
Not yet tested on hardware.
