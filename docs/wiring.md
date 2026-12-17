# Tako — Wiring

The whole system on one page. Power comes from a single always-on USB source into
the **reader's** native USB; the reader's 5 V (pin 40, VBUS) becomes the shared
rail that also powers every emulator. Pin numbers are Raspberry Pi Pico physical
pins.

## System schematic

```
  ┌─────────────────────────────┐
  │  Wall charger / powered hub  │   1–2 A, ALWAYS ON — not a host PC!
  │  (5 V, dedicated)            │
  └──────────────┬──────────────┘
                 │ USB cable (5 V in, + flashing when needed)
                 ▼
  ╔═════════════════════════ READER PICO ═════════════════════════╗
  ║  native USB connector ─► pin 40 VBUS ═══════╗  ← this node IS  ║
  ║                                             ║    the 5 V RAIL  ║
  ║   ONE soldered USB-A HOST SOCKET (+ hub):   ║                  ║
  ║   port0: D+→GP0(pin1) D−→GP1(pin2)           ║                  ║
  ║   [optional port1: D+→GP2(pin4) D−→GP3(pin5)]║                  ║
  ║      VBUS ◄══════════════════════════════════╣ 5V              ║
  ║      GND  ───────────────────► GND (pin 38) ──╫──╗ COMMON GND    ║
  ║                                             ║  ║               ║
  ║   GP8 (pin 11) ── BUS TX ────────────────────╫──╫──╗           ║
  ║   GP25 = LED (live)                          ║  ║  ║           ║
  ╚══════════════════════════════════════════════╬══╬══╬═══════════╝
                                        5V RAIL ══╝  ║  ║ BUS
                                        COMMON GND ══╝  ║ (1 wire)
                                                        ║
        3-wire fan-out to EACH emulator:  +5V , GND , BUS
        ┌───────────────┬───────────────┬───────────────┐
        ▼               ▼               ▼               ▼
   ┌─────────┐     ┌─────────┐     ┌─────────┐     ┌─────────┐
   │  EMU 0  │     │  EMU 1  │     │  EMU 2  │     │  EMU 3  │
   │ strap 0 │     │ strap 1 │     │ strap 2 │     │ strap 3 │
   └────┬────┘     └────┬────┘     └────┬────┘     └────┬────┘
        │ native USB    │ native USB    │ native USB    │ native USB
        ▼               ▼               ▼               ▼
    Computer 1      Computer 2      Computer 3        spare

  One host port; keyboard, mouse and any wireless receiver share it through a
  USB hub (hubs work; several tested):
      USB-A port0 (GP0/GP1) ─► hub ─► keyboard, mouse, receiver   ← built
      USB-A port1 (GP2/GP3)        optional second socket (USE_SECOND_PORT)
```

## Reader node

Two kinds of USB connector: the Pico's **native** one (power in / flashing) and
**one soldered USB-A host socket**. Keyboard and mouse share it through a hub, or
plug in directly if there's only one device. A second socket on GP2/GP3 is
optional (`USE_SECOND_PORT` in the reader firmware).

```
  charger ─► [native USB] ─► pin 40 VBUS ──┬── 5 V RAIL (out to emulators)
                                           ├── USB-A socket VBUS (powers the hub/devices)
                                           └── (onboard D1 → VSYS: reader self-powers)

  USB-A socket        D+ (grn)→     D− (wht)→   VBUS(red)→   GND(blk)→
  ─────────────       ──────────    ─────────   ──────────   ─────────
  port0               GP0 (pin 1)   GP1 (pin2)  pin40 (5V)   pin38
  port1 (optional)    GP2 (pin 4)   GP3 (pin5)  pin40 (5V)   pin38
                      ↑ D+ on the LOWER GPIO of each pair — swapping = no enumerate

  GP8  (pin 11)  →  BUS TX  → every emulator's GP1
  GP25           →  status LED (off=no USB device / blink=mounted idle / solid=mounted+live)
  GP14 (pin 19)  →  DEBUG console TX (PIO1 software UART, 115200 8N1) → USB-serial adapter RX
  GP12 / GP13    →  UART0 TX/RX, reserved for the HDMI matrix (MAX3232)
```

> **Prototype status:** only **port0** is soldered. The firmware ships with the
> second root port disabled (`USE_SECOND_PORT 0`); until port1 exists, run both
> devices through a USB hub on port0, or test them one at a time. See the
> [firmware README](../firmware/README.md) for the bring-up procedure.

> The debug console is a TX-only PIO UART on PIO1 (Pico-PIO-USB uses only PIO0),
> so GP12/GP13 stay free for the HDMI matrix. Don't enable the SDK's stdio UART
> on the reader: its default pins are GP0/GP1, the PIO-USB data lines.

Optional: 22 Ω in series on D+ and D− for signal integrity (short runs usually
fine without). PIO-USB is full-speed and bit-banged — short, tidy D+/D− leads.

## Emulator node (identical firmware; address set by straps)

```
  RAIL +5 V   ──►  VSYS (pin 39)
  COMMON GND  ──►  GND  (pin 38)
  BUS signal  ──►  GP1  (pin 2, UART0 RX)   ← from reader GP8
  ADDR strap0 ──   GP2  (pin 4)             ground to set bit 0
  ADDR strap1 ──   GP3  (pin 5)             ground to set bit 1
  native USB connector ──► its Computer     (D+/D−/GND; host VBUS blocked by D1)
  GP0 (pin 1)  →  FREE (reserved: future open-drain LED-status return)
  GP4 (pin 6)  →  DEBUG console TX (UART1, 115200 8N1) → USB-serial adapter RX
  GP5 (pin 7)  →  claimed by the debug UART (RX, unused)
  GP25         →  status LED (on = this host is selected)
```

**Address straps** (internal pull-ups; grounded = 1):

| GP3 | GP2 | address | which computer |
|:---:|:---:|:---:|---|
| — (float) | — (float) | 0 | Computer 1 |
| — | GND | 1 | Computer 2 |
| GND | — | 2 | Computer 3 |
| GND | GND | 3 | spare |

Each emulator's **native USB plugs into its computer** and is powered from the
**rail** (VSYS), *not* the computer — the onboard D1 schottky blocks the host's
VBUS, so the emulator stays alive even when its computer sleeps.

## Inter-node cable (reader → each emulator)

Just **three conductors** per emulator, run alongside each other:

| Wire | From (reader) | To (emulator) |
|---|---|---|
| +5 V rail | pin 40 (VBUS) | pin 39 (VSYS) |
| GND | pin 38 | pin 38 |
| BUS | GP8 (pin 11) | GP1 (pin 2) |

## Power rules (don't skip these)

1. **Source = dedicated, always-on.** Feed the reader's native USB from a wall
   charger or powered hub — **never a host computer**. A sleeping/off host would
   drop the rail and kill every emulator (which then can't keep their hosts
   awake — the whole point).
2. **Current:** reader + hub + keyboard + trackball + 4 emulators ≈ 400–550 mA.
   Use **1–2 A** of headroom, not a 500 mA PC port. If the load grows, inject 5 V
   onto the rail directly instead of through the reader's USB connector.
3. **Keep the rail ≳ 5 V at the far emulators.** Decent wire, sane lengths. If it
   sags below ~4.7 V, a host's VBUS (via that emulator's D1) can start back-feeding
   the rail — the cross-feed the diode design is meant to prevent.
4. **Common ground everywhere** — rail GND ties the reader, all emulators, and
   (through each USB cable) all the host computers together. Normal for USB; only
   a concern across very different power circuits.

## Flashing

The reader's native USB doubles as the flash port: hold **BOOTSEL**, plug it into
a PC, drop the `.uf2`. Same for each emulator via its own native USB. In normal
operation the reader's native USB goes back to the charger.
