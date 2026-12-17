# Plan: enclosure (WIP)

> **WIP: not ready to build.** Drafted 2026-12-16 from a design discussion, so
> the direction isn't lost. Details in [Open questions](#open-questions) need
> settling first, and the layout may change before anything is printed.

## Goals

- **Cheap DIY is the reference build:** a handful of Picos, a 3D-printed box,
  hand soldering on perfboard. A PCB may come later, but it has to stay
  optional, and both builds go in the same enclosure.
- **All cables on one side.** Every connector comes out of the back. In a rack,
  the cabling stays hidden behind it. On a desk, the back faces away or into a
  cable tray. The same box works both ways.
- **The front is for people:** status lights, buttons and the speaker. There
  are no cables in front unless you add one on purpose.
- **Not tied to a rack standard.** The box is sized around its contents.
  Mounting ears for a particular rack (the author's own format, or anyone
  else's) are separate printed parts.
- **Fits a partial build.** Not every desk has an HDMI matrix, four
  computers, or wants sound. See [Build variants](#build-variants).

## Build variants

Only the reader, one emulator and the rail are required
([hardware.md](hardware.md#whats-optional)). The box has to suit every mix of:

| Part | Choices | What the box does without it |
|---|---|---|
| Emulators | 1 to 4 | an unused emulator position: an empty cut-out, or a blanking plug |
| HDMI matrix link | MAX3232 + DB9, or none | the DB9 hole is blanked, or a back panel without it |
| Piezo | fitted or not | the grille is harmless left open |
| Front USB-A | fitted or not | blanked, or a front panel without it |
| Carrier | perfboard or PCB | the same Pico positions and cut-outs, so the same shell |

Two ways to cover that, to decide later:

- **One shell, swappable panels:** the body is the same for every build, and
  the back and front are separate printed panels (or knock-outs) per variant.
  Fewer STL files to print the main part, and a build can grow without
  reprinting it.
- **Separate STL files per variant:** e.g. PCB vs perfboard, with or without
  the DB9. Simpler parts, but more files to maintain.

Buttons and lights follow the emulator count: a build with two computers
fits two computer buttons and lights. The desk light and mode cycling only
matter with a matrix; without one, the desk button still plays the status
report.

## Back panel

| Connector | Goes to | Notes |
|---|---|---|
| Power in | always-on 5 V charger | today this is the reader's own USB port: its VBUS is the shared rail ([hardware.md](hardware.md#power-architecture)) |
| Emulator 1–4 | each computer, or its dock | fit 1 to 4; unused positions stay empty |
| USB-A | keyboard, mouse, receivers | one port and a hub is the normal build; hubs work |
| DB9 (RS-232) | HDMI matrix | from the MAX3232 module; only with an RS-232 matrix |
| Debug serial | USB-serial adapter | 2-pin header (reader GP14 TX + GND), optional |

The reader's own USB port is both the power input and its flashing port, so
both live on the back.

With two of the three computers on docks, every permanent cable runs inside
the rack: dock → Tako, Mac mini → Tako, Tako → HDMI matrix. Unplugging a laptop
means pulling only its one Thunderbolt cable; Tako's cables stay put.

## Front panel

- **Status lights:** one per computer, plus one for the desk. See
  [Lights](#lights).
- **Buttons:** one per computer, plus one for the desk. See
  [Buttons](#buttons).
- **Piezo opening:** a grille or hole. A piezo sealed inside a printed box is
  nearly silent.
- **Reset:** a recessed hole for the reader's RUN pin. It's an escape hatch,
  not something you should need.
- **Optional:** a second USB-A on the front, for a device you swap often.
  The reader has a second USB host port's pins assigned (GP2/GP3,
  `USE_SECOND_PORT`); otherwise a short extension from the hub does it.

The Picos' onboard LEDs aren't visible once the box is closed. The front lights
replace them.

## Lights

| Light | Off | Dim | Bright | Breathing | Other |
|---|---|---|---|---|---|
| Computer 1–4 | unplugged or asleep | connected | has the keyboard and mouse | Tako is keeping it awake | |
| Desk | | | | | a color per mode, flashing during a change, red when the HDMI matrix isn't answering |

All lights go dark after Tako has been idle a while, so the desk isn't lit up
at night. A key press brings them back.

Two ways to build them:

| | Discrete LEDs | Addressable RGB strip (SK9822 / APA102) |
|---|---|---|
| Reader pins | one per LED (5), PWM for dimming and breathing | 2 (hardware SPI: GP18 clock, GP19 data) |
| Colors | one color each (the desk light can't show the mode) | any color, per LED |
| Extra parts | a resistor per LED | a 74AHCT125 level shifter (the strip wants 5 V logic) |
| Cost | lowest | a little more |

WS2812-type LEDs (one data pin, strict timing) would need a PIO state machine,
and the reader has none free: USB host, the debug console and the return lines
use them all.

## Buttons

All of them wire to the reader, not to the emulators. The reader makes every
decision anyway; it's a few wires to one board; and the buttons still work when
the keyboard is unplugged or misbehaving. Each one goes to a free GPIO with the
internal pull-up, switching to ground.

| Button | Tap | Hold (~1 s) |
|---|---|---|
| Computer 1–4 | move the keyboard and mouse there (like Hyper+H 1–4) | toggle keep-awake for it (like Hyper+H w) |
| Desk | play the status report: host and mode in Morse (the planned Hyper+H i) | cycle the desk mode (held, so it can't happen by accident) |

Buttons use the same sounds as the hotkeys.

## Flashing without opening the box

The BOOTSEL buttons can't be reached once the box is closed, so the reader and
emulators should be able to jump into their USB bootloader on command
(`reset_usb_boot()`):

- **An emulator:** Sumi on that computer sends "reboot to bootloader". The
  emulator reappears as a USB drive on the same cable, and you copy the
  `.uf2` file onto it.
- **The reader:** a hotkey, a long button combination, or a Sumi command. A
  computer connected to its back-panel USB port gets the drive.

This is a firmware change, and it should come before the box is closed up.

## Inside

- **Carrier:** the Picos sit side by side on perfboard at a fixed spacing,
  each with its USB connector at the back wall. The future PCB uses the same
  Pico positions and connector cut-outs, so one enclosure fits both builds.
- **Emulator connectors, two levels:**
  - *Cheapest:* the cable plugs straight into the Pico's micro-USB through a
    hole in the back wall, with a printed clamp so plugging and unplugging
    doesn't stress the Pico.
  - *Nicer:* panel-mount USB-C extensions. A USB-C socket on a device needs
    5.1 kΩ pull-downs on both CC pins, or a C-to-C cable from a Mac won't see
    the device. Cheap C-to-micro panel adapters often leave them out. Plain
    extensions are fine for power: an emulator ignores its computer's 5 V
    (the D1 isolation in [hardware.md](hardware.md#power-architecture)).
- **Rail and bus:** a 5 V / GND / bus harness along the carrier to every
  emulator's VSYS, GND and GP1, plus each emulator's return line.
- **MAX3232 (optional):** a module mounted so its DB9 lines up with the back panel.
- **Reader pins used:** about 7–10 of its 13 free pins (GP4–7, GP17–22,
  GP26–28), depending on the light option. That covers 5 buttons and either
  2 LED-strip pins or 5 discrete-LED pins; the piezo is already on GP16. See
  [pinout.md](pinout.md).

## Parts and rough cost (DIY build)

Hobby-store prices; a charger, a hub and cables are assumed to be on hand.

| Part | Qty | Rough cost |
|---|---|---|
| Raspberry Pi Pico (genuine) | 2–5 (1–4 computers + the reader) | $8–20 |
| MAX3232 module with DB9 (optional) | 0–1 | $1–2 |
| USB-A breakout | 1 | $1 |
| Tactile buttons | 5 | $1 |
| LEDs: discrete + resistors, or an SK9822 strip + 74AHCT125 | 5 | $1–3 |
| Passive piezo + ~100 Ω (optional) | 0–1 | $0.50 |
| Perfboard, headers, wire | | $3 |
| PLA for the box | ~100 g | $2 |
| **Total** | | **about $25–35 for a full build** |

Panel-mount USB-C extensions add about $3–5 each.

## Open questions

1. **Lights:** discrete LEDs (cheapest, one color) or an RGB strip (a color per
   mode)? How many: 4 computers + 1 desk?
2. **Power input:** keep the reader's USB port as the power input, or add a
   separate 5 V input? A separate input changes the rail design: the rail
   would have to feed the reader's VSYS rather than its VBUS, so that a
   computer plugged into the reader's USB port never connects to the rail
   directly.
3. **Box size and shape:** set by four or five Picos side by side plus the
   MAX3232 and the USB-A socket. Roughly 170–200 × 80 × 35 mm? This depends
   on the rack format and the ears.
4. **Button behavior:** are the tap/hold assignments above right? Is a desk
   button that cycles modes too easy to trigger by accident?
5. **Front USB-A:** a second root port (more wiring, no hub needed) or an
   extension from the hub?
6. **Emulator connectors:** micro-USB through the wall, or USB-C panel mounts
   as the default?
7. **Debug access:** is a back-panel header worth it, or is it fine to open
   the box for debugging?
8. **PCB:** when it happens, what's on it? Just a carrier with connectors, or
   also the MAX3232, the LED driver and the buttons? Optional parts on a PCB
   are just unpopulated footprints.
9. **Variants:** one shell with swappable panels, or separate STL files per
   build (PCB vs perfboard, with or without the matrix link)? See
   [Build variants](#build-variants).

## Firmware this implies

- **Reader:** button scanning (tap/hold), the LED driver (PWM or SPI) with
  idle dimming, bootloader entry, and the status report (shared with Hyper+H i).
- **Emulators:** bootloader entry on command from Sumi.
- **Sumi:** a "reboot to bootloader" command for its own emulator, and for the
  reader.
