# Tako — Pinout (master)

The one place for every pin assignment. Pin numbers are Raspberry Pi Pico
**physical** pins: pin 1 is GP0, at the USB-connector end. GND pins: **3, 8, 13,
18, 23, 28, 33, 38**. If the firmware's pin `#define`s and this file disagree,
fix one of them.

Status: **wired** = soldered; **tested** = verified with a test firmware
(`tools/rs232_test.c`, `tools/link_test.c`); **planned** = not yet soldered;
**free** = unassigned. The reader firmware uses the return
lines (Sumi clipboard) and the matrix port (desk modes).

## Reader Pico

| Pin | GPIO | Function | Status |
|---:|---|---|---|
| 1 | GP0 | PIO-USB port 0 **D+** → USB-A socket (hub: keyboard, mouse) | wired |
| 2 | GP1 | PIO-USB port 0 **D−** | wired |
| 4 | GP2 | PIO-USB port 1 **D+** → optional second USB-A socket | optional (`USE_SECOND_PORT 0`) |
| 5 | GP3 | PIO-USB port 1 **D−** | optional |
| 11 | GP8 | **BUS TX** (UART1, 1 Mbaud) → every emulator's GP1 | wired |
| 12 | GP9 | **RETURN RX** from emulator 0 (UART1 RX) | wired, tested |
| 14 | GP10 | **RETURN RX** from emulator 1 (PIO1 UART) | wired, tested |
| 15 | GP11 | **RETURN RX** from emulator 2 (PIO1 UART) | wired, tested |
| 16 | GP12 | **Matrix TX** (UART0) → MAX3232 TTL in | wired, tested |
| 17 | GP13 | **Matrix RX** (UART0) ← MAX3232 TTL out | wired, tested |
| 18 | GND | debug-header GND | — |
| 19 | GP14 | **DEBUG TX** (PIO1 UART, 115200 8N1) → USB-serial RX | wired |
| 20 | GP15 | **RETURN RX** from emulator 3 (PIO1 UART) | planned |
| 21 | GP16 | **Piezo** (PWM): GP16 → ~100 Ω → passive piezo → GND (optional: only for sound) | wired, tested |
| 36 | 3V3 OUT | MAX3232 module **VCC** (never 5 V) | wired |
| 38 | GND | common ground: rail, USB-A sockets, emulators | wired |
| 40 | VBUS | **+5 V rail** in from the charger → USB-A VBUS, emulators | wired |
| — | GP25 | onboard LED: off = no device, blink = idle, solid = live | wired |

Free: GP4–7, GP17–22, GP26–28. **Keep GP4 / GP5 free** (I2C0 SDA / SCL): the
spot for an optional settings EEPROM / FRAM (`plan-device-config.md`).

- D+ must be on the **lower** GPIO of each USB pair, or the device won't enumerate.
- Return lines 1–3 use PIO1 receivers (`reader/uart_rx.pio`). Drain them from an
  interrupt: their 8-byte FIFO overflows if a main loop stalls.
- PIO0 belongs to PIO-USB. PIO1 runs the debug TX and has three free state
  machines for the return receivers.
- Don't enable the SDK stdio UART on the reader: its default pins are GP0/GP1.

**Suggested headers:** pins 18–19 = debug port (GND, TX). MAX3232 on pins 16–17
plus GND from pin 13 or 23 and 3V3 from pin 36.

## Emulator Pico (identical on every emulator)

| Pin | GPIO | Function | Status |
|---:|---|---|---|
| 1 | GP0 | **RETURN TX** (UART0) → reader (GP9/10/11/15 by address) | wired (emu 0–2); answers PINGs |
| 2 | GP1 | **BUS RX** (UART0) ← reader GP8 | wired |
| 3 | GND | handy ground for the address straps | — |
| 4 | GP2 | address strap bit 0 (grounded = 1) | wired |
| 5 | GP3 | address strap bit 1 (grounded = 1) | wired |
| 6 | GP4 | **DEBUG TX** (UART1, 115200 8N1) → USB-serial RX | wired |
| 7 | GP5 | claimed by the debug UART (RX, unused) | — |
| 8 | GND | debug-header GND | — |
| 38 | GND | common ground | wired |
| 39 | VSYS | **+5 V rail** in (onboard D1 blocks the host's VBUS) | wired |
| — | GP25 | onboard LED: on = this host is selected | wired |
| — | micro-USB | to its computer (plain cable) | wired |

**Suggested header:** pins 6–8 = debug port (TX, unused, GND).

### Address straps

| GP3 | GP2 | Address | Return wire to reader |
|:---:|:---:|:---:|---|
| float | float | 0 | GP9 (pin 12) |
| float | GND | 1 | GP10 (pin 14) |
| GND | float | 2 | GP11 (pin 15) |
| GND | GND | 3 | GP15 (pin 20) |

## Reader ↔ emulator cable (one per emulator)

| Wire | Reader | Emulator |
|---|---|---|
| +5 V rail | pin 40 (VBUS) | pin 39 (VSYS) |
| GND | pin 38 | pin 38 |
| BUS (shared by all emulators) | GP8, pin 11 | GP1, pin 2 |
| RETURN (one per emulator) | see the strap table | GP0, pin 1 |

Use thicker wire for +5 V and GND: the rail has sagged before under RGB keyboard
load.

## MAX3232 module (reader ↔ HDMI matrix)

Optional: only for an RS-232 HDMI matrix. Without it, leave GP12/GP13 unconnected.

| Module pin | Connects to |
|---|---|
| VCC | reader 3V3 OUT, pin 36 |
| GND | reader GND (pin 13 or 23) and matrix **G** |
| TTL in (T1IN) | reader GP12, pin 16 |
| TTL out (R1OUT) | reader GP13, pin 17 |
| RS-232 out (T1OUT) | matrix **RX** (crossover) |
| RS-232 in (R1IN) | matrix **TX** |

- Module TX/RX labels vary between vendors. Mount it on Dupont headers and run
  the bench test in [plan-hdmi-modes.md](plan-hdmi-modes.md) first; swap the two
  wires if `GET VER` gets no answer.
- With power on, T1OUT idles at about −5 to −6 V; so does the matrix's TX.
- Matrix serial: 115200 8N1, see [hdmi-matrix.md](hdmi-matrix.md).
