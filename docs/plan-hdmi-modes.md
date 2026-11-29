# Plan: HDMI matrix control and desk modes

Status: plan, nothing built yet (2026-11-27).

## Goal

One hotkey puts the whole desk into a **desk mode**: it routes video on the
HDMI matrix, sets each moved computer's EDID so its OS applies the right
resolution and rotation, moves the keyboard and mouse to the mode's primary
machine, and updates the keep-awake session. You switch modes once or twice a
day, so a few seconds of HDMI re-linking is fine.

## The desk

Left to right: **ThinkPad built-in screen**, **central display** (matrix out1,
landscape, BenQ PD3220U 4K), **secondary display** (matrix out2, portrait).

| Mode | Left (built-in) | Central (out1) | Secondary (out2, portrait) | Keyboard and mouse go to |
|---|---|---|---|---|
| work | ThinkPad | MacBook Pro (work) | Mac mini | MacBook Pro |
| thinkpad | ThinkPad | ThinkPad | Mac mini | ThinkPad |
| mac-mini | ThinkPad | Mac mini | MacBook Pro | Mac mini |

mac-mini mode is work mode with the two displays swapped, so there is no
separate swap command.

Per-machine facts (a table in the reader, not per mode):

| Machine | Matrix input | Emulator address | Built-in screen counts | Allowed outputs |
|---|---|---|---|---|
| MacBook Pro (work) | in? | ? | no (lid closed) | out1, out2 |
| ThinkPad | in? | ? | **yes** | out1 only |
| Mac mini | in? | ? | no | out1, out2 |

Fill in the `?` cells from the real cabling and address straps.

- **ThinkPad:** always counts as on screen, so a mode change never drops it from
  the keep-awake session. Never routed to out2: from the left side of the desk
  you'd have to look past the big central display to see it.
- **Work MacBook:** lid closed, so with no display (thinkpad mode) it sleeps.
  That's expected.

## Part 1 — Hardware (you, now)

### Parts

- **MAX3232 module**: one with bare header pins is easiest. A DB9 module works
  too, with a DB9 pigtail to the Phoenix plug.
- **3-pin 3.5 mm Phoenix (terminal block) plug**: one came in the matrix box.
- Short 3-wire cable (TX, RX, GND) from the shifter to the matrix.
- Your 3.3 V USB-serial adapter (the debug-console one), for the bench test.

### Wiring (reader to MAX3232 to matrix)

```
  Reader Pico                 MAX3232 module               Matrix RS-232 (Phoenix)
  3V3 OUT (pin 36) ─────────► VCC
  GND  (pin 38)    ─────────► GND ───────────────────────► G
  GP12 (pin 16, UART0 TX) ──► T1IN    T1OUT ─────────────► RX   (crossover)
  GP13 (pin 17, UART0 RX) ◄── R1OUT   R1IN  ◄───────────── TX
```

- **Power the MAX3232 from 3.3 V, not 5 V.** Its R1OUT drives GP13, and the Pico's
  pins aren't 5 V tolerant.
- **Matrix pins are labeled from the matrix's side.** Your transmit goes to its
  "RX". The trap noted before: wired TX to "TX", you still see the matrix's
  power-on banner, but it never hears your commands.
- **On a DB9 module, find the pins with a meter, don't trust the silkscreen.**
  With the module powered and idle, T1OUT sits around −5 to −6 V. The matrix's
  TX also idles negative.

### Bench test before any firmware

Prove the shifter, connector and crossover with the laptop first:

1. Wire the USB-serial adapter to the TTL side in place of the Pico:
   - adapter TX → T1IN
   - adapter RX ← R1OUT
   - adapter 3.3 V → VCC
   - GND → GND
2. Run `.venv/bin/python matrix_query.py -c "GET VER"` (default port
   `/dev/ttyUSB0`). A version reply proves both directions work.
3. Run `GET MP all` and `GET EDID all` to record the current state.

### EDID test

This de-risks the rotation approach. Use `matrix_query.py -i` (interactive
mode), with `<k>` the input the ThinkPad is on:

```
SET EDID in<k> 3        # present out2's monitor to the ThinkPad
SET SW in<k> out2
```

Then `niri msg outputs`: DP-1 should now show the **other** monitor's make,
model and serial. Restore with `SET EDID in<k> 2` and `SET SW in<k> out1`.

Note three things during the test:
- whether `SET EDID` by itself makes the laptop see a disconnect;
- how long the whole re-link takes;
- whether the copied EDID comes from the monitor as it was when you sent the
  command (a snapshot).

Turn off auto-CEC on both outputs (`SET AUTOCEC_FN out1 off`, then `out2`)
so the monitors don't power-cycle on every switch.

## Part 2 — Firmware

### 2a. Matrix link (reader)

- UART0 on GP12/GP13, 115200 8N1.
- Writes go into a queue and nothing blocks. A line parser collects replies, and
  each command waits up to about 2 s for its echo (one took over 300 ms in
  testing) (`SW in1 out2`,
  `EDID in1 3`) without stalling keyboard forwarding.
- At boot: `GET VER` (logged), then `GET MP all` to learn the current routing.
  The matrix is the source of truth, because its front panel or IR remote can
  change routing behind Tako's back. Match the routing against the mode table
  to know the current mode, or "custom" if nothing matches. No flash needed.
- **The debug console has to move off GP12/GP13.** UART1 is taken (TX = bus, RX
  reserved for the return line), so the options are:
  1. **A PIO TX-only UART on a spare pin**, such as GP16: one state machine and
     about 4 instructions. Check whether Pico-PIO-USB leaves room (it uses PIO0
     for TX and PIO1 for RX). Preferred.
  2. **USB CDC on the reader's native port**: TinyUSB runs device and host
     together, and Pico-PIO-USB ships a `host_hid_to_device_cdc` example. The
     catch is that the native port must then be plugged into a computer while
     debugging, and powering the rail from a laptop is marginal (rail sags with
     the RGB keyboard).

### 2b. Modes (reader)

- **Hotkey:** Hyper+H, then `m`, then `w` / `t` / `m` (work / thinkpad /
  mac-mini). This is a two-key menu like tmux, which leaves single letters after
  Hyper+H free for later commands. Esc or a timeout cancels.
- **To apply a mode:**
  1. `GET MP all` and `GET EDID all`: refresh what's routed and presented now.
  2. Work out the changes and send them as **one quick burst**, with no pauses.
     The matrix merges everything sent within its ~3 s delay into one re-link.
     Wait for each echo (up to 2 s) before the next command.
     - **Never send a no-op.** Even an unchanged `SET SW` re-links that output,
       so skip any output whose input doesn't change, and any input whose EDID
       is already right. For example, work ↔ thinkpad never touches the Mac mini
       on out2. The EDID setting survives matrix power cycles, so usually it
       doesn't need sending.
     - **EDID first:** `SET EDID in<k> 2` (to go on out1) or `3` (to go on out2)
       for each input that moves. The order doesn't matter (one re-link either
       way), but EDID-first is simplest.
     - **Then the routes.** Route first an output whose new input isn't showing on
       the other output, so no input ends up on both. Example: thinkpad →
       mac-mini routes the MacBook to out2 first, then the mini to out1.
     - **A true swap (work ↔ mac-mini) goes direct:** `SET SW` for one output, then
       the other, back to back. One input is briefly on both outputs, but inside
       the same burst that's harmless (one jump, one blackout each). **Don't park
       on the spare input:** a quick spare-then-back on an output wedged the
       MacBook's display every time (see test results).
     - **Never *leave* one input on both outputs.** A lasting overlap is what
       disturbed the other input in testing.
  3. Move the keyboard and mouse to the mode's primary (`switch_to_host`).
  4. **Session:** remove machines that are on no display in the new mode, unless
     they have a built-in screen (the ThinkPad). For example, entering thinkpad
     mode removes the work MacBook.
  5. **Wake:** send a wake message to every machine the mode just put on a
     display.
  6. **Feedback:** the reader LED shows a success pattern, or an error pattern if
     any echo was missing or wrong. Log every step.

### 2c. Bus additions

Two new messages, both unicast to one emulator:

| Message | Meaning | Emulator does |
|---|---|---|
| `TAKO_MSG_WAKEUP` | "you're on a display now" | run a **wake burst** (below) |
| `TAKO_MSG_LEAVE` | "you're off screen" | leave the session (one long LED flash) |

**Wake burst.** A lid-closed MacBook that lost its display sleeps, and one
remote wakeup often isn't enough: it can need a while of keyboard or mouse
input. So the emulator keeps going until the Mac is really up:
- while the host is suspended: `tud_remote_wakeup()` about once a second;
- once it resumes: tap Shift about once a second for about 10 s, to light the
  display after a "dark wake";
- give up after about 60 s, with an error flash on the LED.

Log whether the host enabled remote wakeup when it suspended. If it didn't,
nothing over USB can wake it. The burst is separate from the keep-awake taps
and doesn't add the host to the session; typing the password does that.

`TAKO_MSG_WAKE` (the Hyper+H w toggle) keeps its meaning. Old emulator firmware
ignores unknown message types.

### 2d. Focus by screen (after modes work)

- Hyper+H, then ← / → (or `h` / `l`) moves the keyboard and mouse to the machine
  on the screen to the left or right, using the current mode's layout. The
  ThinkPad's built-in screen is the leftmost screen. If the next screen is the
  same machine (thinkpad mode: left and central), keep going; at the edge, do
  nothing.
- `n` / `p` cycle only through machines that are on a screen in the current mode.
- Number keys keep jumping straight to a machine.

## Test results (2026-11-28)

- **Bench test:** done; serial control works.
- **EDID presets:** `SET EDID in<k> 2` / `3` make the computer see the out1 / out2
  monitor. Works for the ThinkPad and the work MacBook, through the same dock.
- **`SET EDID` re-links that input:** the computer sees a monitor change and
  reshuffles windows.
- **The EDID setting survives** a matrix power cycle.
- **It works with the monitor off:** the matrix keeps the last EDID it read.
- **Other inputs aren't disturbed** by another input's EDID change. The
  exception is routing one input to both outputs, so Tako never does that.
- **The OS handles the rest:**
  - macOS remembers rotation, resolution and window positions per EDID.
  - niri can set rotation per EDID string; resolution worked even without a
    setting.
  - Refresh rate follows the EDID.
- **EDID and switch order doesn't matter** (`edid_timing.py`, 3 trials × 3
  orders): an EDID change and a route change sent together cause **one** link
  drop. The drop comes about 3 s after the first command, and the new monitor
  appears about 1.5 s later, so a move takes about 4.5 s. Tako sends EDID first
  and allows about 5 s before reporting the mode done. That's the computer's
  side only: the out2 monitor stayed asleep through the test, so a monitor
  waking from standby adds its own few seconds before you see anything.
- **No-op commands aren't free:** an unchanged `SET SW` blanks that output again.
- **Swaps: direct works, parking wedges.** Swapping work ↔ mac-mini directly
  worked in 9 of 9 runs (each Mac re-linked once, each monitor blanked once).
  Parking out1 on the spare input first wedged the MacBook's display in 3 of 3
  runs. The matrix routed the Mac correctly but it saw no display. In every
  wedge, out1 went to the spare and back to the MacBook within a fraction of a
  second. A slow re-link (park 6 s, then route back) fixed it each time.
- **The matrix can take over 300 ms to echo a command.** Allow 2 s.
- **On macOS, check with `system_profiler SPDisplaysDataType`.** The Displays
  settings page's color-profile menu shows a stale name.

## Still to verify

1. There's room for a PIO UART for the debug console (firmware check).
2. The work MacBook wakes from a USB remote wakeup while lid-closed, on power,
   with a display just connected. A managed Mac may not allow it.

## Recovery command

Add **Hyper+H, then `m`, then `r`: re-link the central display**. It parks out1
on the spare input for 6 s and routes it back. This is the fix for a wedged
display; Tako can't detect a wedge itself, since the matrix reports the route as
correct. Prototype: `swap_test.py relink`.

## Out of scope for now

- Setting each machine's lock time (`HOST_LOCK_MS` stays 5 min).
- Per-computer program: lock detection, clipboard, display profiles.
- Return line from the emulators to the reader.
- Audio feedback.
- An "away" mode (CEC both monitors off). Easy to add once 2b exists.
