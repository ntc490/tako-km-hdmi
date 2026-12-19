# Plan: Tako's settings, on the device and in Sumi (WIP)

> **WIP: not ready to build.** Drafted 2026-12-18. Today the desk modes, their
> hotkeys and the host order are compiled into the reader
> (`firmware/reader/matrix.c`, `reader.c`). See
> [Open questions](#open-questions) for what's still undecided.

## The rule

**If it must be the same whichever computer you're at, or must work with no
Sumi running, it lives in Tako. If it's one computer's preference, it lives in
that computer's `~/.config/sumi/config.toml`.**

- **In Tako:** the layouts (below), and Tako-wide settings: sound on/off,
  idle timeout, hotkey prefix.
- **In Sumi's config.toml:** theme, tray icon, paste chord per app,
  keep-awake `lock_minutes`, clipboard-history settings.

**Hosts have no names on the device.** They're host 1 to host 4, by emulator
address. (Sumi's optional `[hosts]` labels stay what they are today: a local
nicety on one computer, not part of Tako's config.)

**The active layout isn't saved.** At power-up the reader picks one (see
[At power-up](#at-power-up)), so nothing is written to flash when you switch.

## Layouts

A layout is what a "desk mode" is today, made configurable. There can be `n`
of them; you switch with a hotkey (a menu key after Hyper+H, then the layout's
letter: today that's m, see [open question 1](#open-questions)) or from Sumi.

| Field | Required | Meaning |
|---|---|---|
| name | yes | shown in Sumi and the log |
| hotkey | yes | the letter after the layout-menu key |
| order | yes | hosts left to right (up to 4), for Hyper+H h/l |
| default host | no | where the keyboard goes when the layout is picked; unset = stays put |
| HDMI | no | its own section: the matrix routing and EDID for this layout (up to 4 × 4) |

**The factory default** is one layout, order 1, 2, 3, 4, no HDMI section. Your
current desk becomes overrides, for example:

| Layout | Hotkey | Order | Default host | HDMI |
|---|---|---|---|---|
| work | w | 1, 2 | 1 | out1 = in1, out2 = in2 |
| thinkpad | t | 3, 2, 1 | 3 | out1 = in3, out2 = in2 |
| mac-mini | m | 2, 1 | 2 | out1 = in2, out2 = in1 |

(Work's and mac-mini's orders are guesses: [open question 2](#open-questions).)

A layout without an HDMI section only changes the h/l order. That's useful on
a desk with no matrix at all, which the build allows (RS-232 is optional).

### The HDMI section

Separate from the layout core, and optional. Holds what `matrix.c` hard-codes
now: which input goes to each output, and the EDID preset per output. Sized for
a **4 × 4 matrix**: a list of up to 4 outputs, each with an input (or none) and
an EDID preset. Tako never has more than 4 emulators, so 4 inputs is the max.
Desk-wide matrix facts (is one fitted, how many outputs, baud) are Tako-wide
settings, not per layout. Detail to be worked out with `plan-hdmi-modes.md`.

**Re-link goes away.** Today's Hyper+H m r (re-link the central display,
`HM_RELINK`) has never been needed in practice; drop it when layouts land
rather than carrying it into the config.

### At power-up

No layout is saved as "current". On boot the reader:

1. If a matrix answers, reads its routing and picks the first layout whose
   HDMI section matches it. That's the layout you were last in, without
   storing it, and it stays right if the matrix was switched by its remote.
2. Otherwise (no matrix, or no layout matches), the first layout.

## Hotkeys and the host lists

The reader keeps two lists, refreshed from the emulators' status messages:

- **Present**: the emulator answers on the bus (status recent).
- **Active**: present, and its computer has enumerated it
  (`TAKO_ST_MOUNTED`) and isn't asleep (`TAKO_ST_SUSPENDED` clear).

| Hotkey | Uses | Behaviour |
|---|---|---|
| Hyper+H 1..4 | nothing | that host, always |
| Hyper+H n / p | present | next / previous present host by number, wrapping. Doesn't check active: n/p is how you reach a sleeping computer to wake it. Replaces the hard-coded `HK_CYCLE_HOSTS`. |
| Hyper+H h / l | layout order + active | the next active host left / right of the current one in the order. If the current host isn't in the order, the first active host in it. Nothing further that way: "nope" sound, no wrap. |
| Hyper+H ; | nothing | the last host, as now |

h/l no longer reads the matrix routing or knows which hosts have their own
screen: the order says it all. The trade-off: if the matrix is switched by its
own remote while Tako is running, the order is stale until you pick a layout
again (at power-up it's matched, see above).

## Storage

- **Where:** a fixed config region at the end of flash (say the last 64 KB)
  that firmware updates never touch. `plan-firmware-update.md`'s flash layout
  reserves the space ("free: settings").
- **How:** two 4 KB slots, each with a sequence number, schema version and
  CRC. Save writes the slot not in use, so a power cut mid-save leaves the
  previous config. Boot uses the newest valid slot.
- **Size:** a layout is ~30 bytes with a 4 × 4 HDMI section; 16 of them with
  names is well under 1 KB.
- **Defaults:** compiled in. Missing, corrupt, or newer-schema config: use the
  defaults, log it, and tell Sumi. A "reset to defaults" command.
- **The flash-write stall:** while the RP2040 erases/writes flash, code
  running from flash stalls on both cores (~45 ms per 4 KB erase). Core1 runs
  PIO-USB and must keep 1 ms USB frames going. Write only on Save, park core1
  (`multicore_lockout`) or keep its USB path in RAM, and test early: worst case,
  devices re-enumerate once per save.
- **Code shape:** a small storage layer (read slot, write slot) under the
  config code, so the medium can change without touching anything above it.

### Where to store it: the options

| Option | Stall on save | Cost | Verdict |
|---|---|---|---|
| **Reader flash** | ~45 ms per erase; may make the keyboard/mouse re-enumerate | nothing | **start here** |
| **I2C FRAM / EEPROM** on the reader | none | one part, 4 wires, a small driver | **fallback** if the stall shows |
| Emulator 1's flash | none felt (its USB is hardware: the host just sees "not ready") | bus protocol work | no |
| SD card | none | a socket, 4–6 wires, a filesystem | no |

- **Reader flash.** Saves are rare (only on Save in Sumi), most of
  Pico-PIO-USB's timing-critical code already runs from RAM, and a re-enumerate
  once per save would be a tolerable hiccup. No new parts.
- **I2C FRAM / EEPROM.** A 24LC256 EEPROM (32 KB) or MB85RC64 FRAM (8 KB; no
  write delay, practically unlimited writes) on a breakout board, under a dollar
  as a chip. Writing doesn't stall the reader at all. Two wires plus power:
  **GP4 (SDA) / GP5 (SCL) on I2C0**, kept free for it in `pinout.md`. Fits the
  optional-parts story: without it, Tako runs on its compiled-in defaults (or
  uses reader flash).
- **Emulator 1's flash.** Moves the stall rather than solving it, and costs:
  the settings live on a different board from the code that uses them (the
  reader must fetch them at boot, with a fallback when emulator 1 doesn't
  answer); the bus protocol grows (chunked read/write, save results); builds
  have 1–4 emulators, so "first" means "lowest fitted" and moves if boards are
  rearranged; reflashing or swapping that Pico can wipe the desk's settings.
- **SD card.** Far more storage than this needs, a filesystem, corruption on
  power loss, a card to lose. Only worth it for big data (long logs, pedometer
  history), and the computers already have disks for that: Sumi can keep it.

### Test the stall first

Before building the config feature, measure the cost of a flash write on the
reader:

1. A debug hotkey (or a Sumi command) that erases and writes one 4 KB sector in
   the config region, using the same method the real save would (park core1
   with `multicore_lockout`, or keep it running with its USB path in RAM).
2. Hold a key and move the mouse during it, with the keyboard and mouse
   behind the hub.
3. Watch the reader log for `[dev] umount` / `mount` lines and the empty-report
   log, and feel for a dropped key or a mouse jump.
4. Repeat a dozen times.

Nothing in the log and nothing felt: reader flash it is. Re-enumeration or
stuck input: try the other method, then fall back to FRAM / EEPROM.

### A Pico 2 reader would make this easier

The Pico 2 (RP2350) is a drop-in for the reader: same 21 × 51 mm board, same
40-pin pinout, ~$5 vs ~$4. (From memory, not checked against the datasheet:
verify before buying.)

| | Pico (RP2040) | Pico 2 (RP2350) |
|---|---|---|
| Cores | 2 × Cortex-M0+, 133 MHz | 2 × Cortex-M33, 150 MHz, floating point (or 2 RISC-V cores) |
| RAM | 264 KB | 520 KB |
| Flash | 2 MB | 4 MB |
| PIO | 2 blocks (8 state machines) | 3 blocks (12) |
| Boot ROM | UF2 drive | UF2 drive, plus A/B firmware slots with "try before you commit" |
| USB connector | micro-USB | micro-USB on Raspberry Pi's board; USB-C on third-party ones |

What it changes here:

- **The flash stall goes away.** The stall only hurts code running *from*
  flash. With 520 KB of RAM the whole reader (117 KB code + 113 KB data today)
  fits, and the SDK's `copy_to_ram` build runs it all from RAM: a save pauses
  nothing, and the USB host keeps running. On the RP2040 the reader doesn't fit
  (230 of 264 KB, nothing to spare).
- **Firmware updates need no custom loader** for a Pico 2: the boot ROM's A/B
  slots do it, with fallback if the new image doesn't confirm it's healthy
  (see `plan-firmware-update.md`). 4 MB leaves room for two slots plus settings.
- **More headroom for PIO-USB** (faster cores for the handshake timing that
  forced 240 MHz on the RP2040), and a third PIO block for a second USB port or
  more return lines.

Gotchas:

- **Chip stepping.** Early RP2350s (A2) have erratum E9: a GPIO input with the
  internal pull-down can latch, which can matter for USB host pins. A4 fixes
  it; current boards should be A4, but check.
- **Port work:** build with `PICO_BOARD=pico2`; the reader's 240 MHz and
  core-voltage setup and the bootloader reboot need RP2350 versions.
  PIO-USB and TinyUSB already support the RP2350. Re-verify the Kubocho and
  the Ploopy through the hub.
- **Mixing:** a Pico 2 reader with Pico emulators is fine (the emulators gain
  little), but means two update methods: A/B for the reader, the loader for
  the emulators. Pico 2s everywhere: one method, ~$1 more per board.

**Decision (2026-12-18): stay on the RP2040 for now** (see
`plan-firmware-update.md`). The Pico 2 stays an option for later: the identical
footprint means the wiring doesn't change either way.

## Editing from Sumi

- A config feature in the device protocol (`plan-device-protocol.md`): get and
  set in chunks, save, reset to defaults, and an event when the config changes
  so every open Sumi refreshes.
- **Several Sumis at once:** the config carries a generation counter; a save
  based on a stale generation is refused ("changed on another computer:
  reload"), not merged.
- **Validated on the device**, not trusted from Sumi: no duplicate layout
  hotkeys, none clashing with the built-in commands, order entries are real
  hosts with no repeats, one input per output.
- Export / import a file: backups, and cloning a setup onto another Tako.

## Open questions

1. **The layout-menu key.** Today it's Hyper+H m. Hyper+H l ("layout") was
   suggested, but l is already "the host to the right" (h/l, vim-style). Keep
   m, or pick a free letter (e.g. y, or o for "order")?
2. **The layouts' orders.** Thinkpad is 3, 2, 1; work (1, 2) and mac-mini
   (2, 1) above are guesses.
