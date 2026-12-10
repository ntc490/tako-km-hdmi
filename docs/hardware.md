# Tako — Hardware

## System architecture

```
   real keyboard (Kubocho, QMK) ──► port0 (GP0/GP1) ┐
   real trackball (Ploopy Adept) ─► port1 (GP2/GP3) ┴► [ READER Pico ]
                                                    │  │
                                    UART bus (1 wire)│  │ UART0 → MAX3232 → HDMI matrix (RS-232)
                                     reader TX → all │  │
                        ┌──────────────┬─────────────┼──┴──────────┐
                   [Emu Pico]     [Emu Pico]    [Emu Pico]     [Emu Pico]
                    → Computer 1   → Computer 2  → Computer 3    → spare
                   (native USB HID, always enumerated to its host)

   All Picos share one external 5 V rail + common ground.
```

- **Reader Pico** — USB *host* for the real keyboard/trackball, hotkey brain,
  bus master, and RS-232 driver for the matrix.
- **Emulator Pico ×N** — each presents a keyboard+mouse to one computer and
  stays enumerated forever (that's what makes switching instant).
- **Bus** — a single UART wire (reader → all emulators), address-framed.
- Total: **N + 1 Picos** for N computers.

## Power architecture

The hard rule: **never drive the inter-Pico bus into an unpowered MCU**
(current back-feeds through the ESD clamp diodes → latch-up). So every Pico must
be powered whenever the bus is active — which means power cannot come from the
hosts (host USB VBUS is unreliable in S3 sleep and gone at S5/off).

**Solution: one external 5 V rail powers all Picos**, independent of every host.

- Use a solid **5.0–5.1 V** supply (a decent brick or powered hub).
- Feed it to every Pico's **VSYS** (pin 39) and common **GND**.
- Each emulator is a **self-powered USB device**: the host connects only for
  data; the Pico is powered by the rail.
- The Pico's **on-board VBUS→VSYS schottky (D1)** does the isolation for free:
  with the rail holding VSYS at ~5 V, host VBUS (which reaches VSYS only through
  D1, dropping to ~4.7 V) is out-competed and contributes nothing, so **no host
  cross-feeds the rail**. D1's orientation also blocks any reverse flow, so you
  **never back-feed a host** either. → *plain, unmodified USB cables; no VBUS
  cut, no divider.*
- **Common ground** ties the rail GND to every host's USB GND (exactly what a
  hub does). Watch for ground loops only if machines sit on very different power
  circuits; USB isolators are available if ever needed.
- **Budget:** ~20–50 mA per Pico + keyboard/trackball → ~400–550 mA total. Use a
  1–2 A source, not a 500 mA PC port.
- **Sourcing the rail (practical):** feed it from the **reader's native USB**
  (pin 40, VBUS) plugged into a **dedicated always-on charger** — that 5 V node
  becomes the rail and fans out to the USB-A host socket and every emulator's
  VSYS. **Never** power it from a host computer (a sleeping host would drop the
  rail and kill all emulators). Full wiring + schematic in [wiring.md](wiring.md).

> ⚠️ **Use genuine Raspberry Pi Pico boards — or a clone you have *verified*.**
> This whole scheme depends on the on-board **VBUS→VSYS schottky (D1)**. Cheap
> clones frequently omit it, substitute an inferior diode, or tie VBUS straight
> to VSYS — any of which defeats the isolation and lets host VBUS cross-feed the
> shared rail and other hosts. At ~$4 for a real Pico this is not the place to
> economize. Using a clone? Confirm D1 is present and correctly oriented before
> trusting the plain-cable wiring.

*Optional bulletproofing:* if your supply might sag below 5 V, add one schottky
per Pico between the shared rail and that Pico's VSYS. Not needed with a decent
brick.

## Emulator node (one per computer)

```
   EXTERNAL 5V RAIL ──┬──────────────── +5V
   COMMON GND ────────┼──┬───────────── GND
                      │  │
   ┌───────────────────┼──┼──────────────────────────────┐
   │  EMULATOR PICO     │  │                               │
   │   pin 39 VSYS ◄────┘  │      ← external 5 V           │
   │   pin 38 GND  ◄───────┘      ← common ground          │
   │                                                       │
   │   micro-USB ═══════► HOST  (plain cable: VBUS,D+,D−,GND)
   │      host VBUS → onboard D1 → VSYS (blocked by rail;   │
   │      no cross-feed, no back-feed)                      │
   │                                                        │
   │   GP1 (pin 2, UART0 RX) ◄── reader TX (bus)            │
   │   [GP0 (pin 1) reserved: future open-drain return TX]  │
   └────────────────────────────────────────────────────────┘
```

| Pico pin | Net | Function |
|---|---|---|
| 39 VSYS / 38 GND | external 5 V / common GND | power |
| micro-USB D+/D−/GND | to host (plain cable) | USB HID device |
| GP1 (pin 2) | reader TX | bus in (listen) |
| GP0 (pin 1) | — | *reserved* future return |

**On the stock Pico (free):** USB device PHY + connector, software-gated D+
pull-up (no external 1.5 kΩ needed), 5 V→3.3 V regulator, **D1 schottky (does the
power isolation)**.
**Extra per emulator:** a plain USB cable + one bus wire. *That's it — no
resistors, no cable mods.*

Host on/asleep/off state is learned in firmware from TinyUSB bus callbacks
(`tud_mount_cb` / `tud_suspend_cb` / `tud_resume_cb`) — no VBUS-sense wiring.

## Reader node (one total)

```
   EXTERNAL 5V RAIL ──┬────────────────────────────── +5V
   COMMON GND ────────┼──┬─────────────────────────── GND
   ┌───────────────────┼──┼───────────────────────────────────┐
   │  READER PICO       │  │                                    │
   │   pin 39 VSYS ◄────┘  │   pin 38 GND ◄─┘                   │
   │                                                            │
   │   PIO-USB port0: GP0(D+)/GP1(D−) ─► USB-A ─► Kubocho kbd    │
   │   PIO-USB port1: GP2(D+)/GP3(D−) ─► USB-A ─► Ploopy ball    │
   │        (both sockets VBUS=+5V, GND — NO hub)                │
   │                                                            │
   │   UART1 TX  GP8 ─────────────► ALL emulator RX (bus)        │
   │   [UART1 RX GP9 reserved: future open-drain return in]      │
   │                                                            │
   │   UART0 TX  GP12 ─► MAX3232 T1IN ┐  MAX3232 module          │
   │   UART0 RX  GP13 ◄─ MAX3232 R1OUT│  (RS-232, 115200 8N1)    │
   │   3V3(pin36) ─► VCC ; GND ─► GND  │                         │
   │                    MAX3232 T1OUT ─┴─► matrix "RX" pin        │
   │                    MAX3232 R1IN  ◄───  matrix "TX" pin       │
   │                    GND ───────────────► matrix "G"  pin      │
   │                                                            │
   │   GP25 ── onboard LED (status / active-host indicator)      │
   └──────────────────────────────────────────────────────────────┘
```

| Pico pin | Net | Function |
|---|---|---|
| 39 VSYS / 38 GND | external 5 V / common GND | power |
| GP0 / GP1 | PIO-USB port0 D+/D− → keyboard | USB **host** |
| GP2 / GP3 | PIO-USB port1 D+/D− → trackball | USB **host** |
| GP8 | UART1 TX → emulator bus | bus master out |
| GP9 | — | *reserved* future return in |
| GP12 / GP13 | UART0 TX/RX ↔ MAX3232 | matrix RS-232 |
| GP14 | PIO1 software UART TX | debug console (115200 8N1) |
| 3V3 (pin 36) | MAX3232 VCC | shifter logic supply |
| GP25 | onboard LED | status |

**USB allocation:** two PIO-USB **root ports** — keyboard on GP0/GP1, trackball
on GP2/GP3 (`pio_usb_host_add_port()`, `PIO_USB_ROOT_PORT_CNT` = 2). **No hub** —
three hubs failed to enumerate with Pico-PIO-USB, and direct ports are the tested
path. Native USB stays for power/flashing.

**Matrix side** (crossover, from the matrix's own labels): T1OUT → **RX**,
R1IN ← **TX**, GND → **G**. Reading back (R1IN) is optional — only needed if the
reader should `GET MP all` to stay stateless. See [hdmi-matrix.md](hdmi-matrix.md).

**On the stock Pico (free):** native + PIO-USB host capability, two hardware
UARTs, 3.3 V (pin 36) for the shifter logic, GPIOs.
**Extra for the reader:**
- 2× USB-A socket/breakout — keyboard on GP0/GP1, trackball on GP2/GP3;
  optional ~22 Ω series on D+/D−. No hub.
- 1× MAX3232 breakout module (charge-pump caps included)

## Bill of materials

| Scope | Item | Qty | Notes |
|---|---|---|---|
| Shared | **Genuine** RP2040 board (Pico, or verified clone) | N+1 | must have the VBUS→VSYS schottky D1 — see Power architecture |
| Shared | 5.0–5.1 V supply | 1 | ≥500 mA brick / powered hub |
| Shared | +5 V / GND bus, optional bulk cap | 1 | — |
| Per emulator | plain USB cable to host | 1 | unmodified |
| Per emulator | bus wire | 1 | — |
| Reader | USB-A socket (+ optional 2× ~22 Ω) | 2 | keyboard GP0/1, trackball GP2/3 — no hub |
| Reader | MAX3232 breakout | 1 | caps included |

## Firmware-relevant hardware notes

- **Pico-PIO-USB requires the system clock at 120 or 240 MHz** — set it early
  (`set_sys_clock_khz(120000, true)`). Hard requirement for PIO USB timing.
- The Kubocho is a composite QMK HID (NKRO + consumer/media keys); the emulator's
  HID descriptor must match to preserve those — a boot-keyboard descriptor drops
  NKRO/media. See [firmware.md](firmware.md).
