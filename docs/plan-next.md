# Plan: what's next

Status: **§1 keep-awake status built (2026-12-12)**, not yet run on the
hardware: emulator `TAKO_MSG_STATUS`, reader `HM_HOSTS` / `HM_SET_AWAKE`
(host protocol v4), Sumi tray section. Built as designed in A and B, minus the
"left unexpectedly" notification and the overrides (C). **§5 lock time and
§7 audio built the same day** (host protocol v5), not yet on hardware; the
mute is RAM only (back on after a reader power cycle) to avoid a flash write
stalling the USB host. **§2 pedometer built 2026-12-15** (host protocol v6):
reader counts, `HM_STATS` / `HM_HISTORY` through each emulator's existing
relay (no emulator change), Sumi history in SQLite and a tray line. Not yet
built: break reminders and a charts window (the `sumi stats` report and
`sumi tui` cover day / week / month / year comparisons). **§6 popover built
2026-12-15:** one Sumi window on every platform, opened by any click on the
icon (on macOS it drops down under the menu-bar icon), with the desk mode
behind a Change ▾ dropdown; clicking a computer to switch to it isn't in yet.
Everything else is design only.

## Priority (2026-12-12)

| # | Feature | Section | Touches |
|---|---|---|---|
| — | Keep-awake status in Sumi | §1 | built, testing |
| 1 | Lock time per computer | §5 | Sumi, reader, emulator |
| — | Left-click popover in Sumi | §6 | built (Linux), testing |
| 3 | Audio feedback | §7 | reader + a piezo |
| — | Keyboard pedometer | §2 | built, testing |
| 5 | Programmable desk layout + auto-discovery | §3 | Sumi, reader |
| 6 | Lock all | §4 | Sumi, reader, emulator |
| — | Everything else | §8 | |

Flashing is a pain, so firmware work gets batched: lock time (1) and audio
(3) change the reader, and lock time the emulators too; doing their firmware
together means one round of flashing. The popover (2) is Sumi only.

Related: [plan-hdmi-modes.md](plan-hdmi-modes.md) (desk modes, built),
[../sumi/PLAN.md](../sumi/PLAN.md) (§4.4 keep-awake view, §9 pedometer and
break reminders), [telemetry.md](telemetry.md).

---

## 1. Keep-awake status in Sumi

### What exists

The keep-awake state lives in each **emulator**, not the reader:
`in_session` and why it changed (typing, Hyper+H w, host asleep, host
unplugged, about to lock, on no display), whether its computer is mounted or
suspended, whether it's selected, and when it last tapped a keepalive. The
reader knows only live/idle and who's selected. Sumi sees none of it today.

### Proposal

**A. Emulators report, the reader collects, every Sumi shows every host.**

- **Emulator → reader:** a new `TAKO_MSG_STATUS` frame on the return line,
  sent when anything changes and every 10 s otherwise:
  `[flags: in_session, mounted, suspended, selected, sumi_present]`
  `[why code][keepalives sent u16][seconds since the last keepalive]`
  `[seconds until the tick timeout]`.
- **Reader:** caches one status per host. No STATUS for 30 s means the
  emulator is unpowered, unplugged or broken (emulators run off the desk rail,
  so silence isn't "computer asleep"). Sends a new `HM_HOSTS` message to every
  app on change, like `HM_DESK`.
- **Works for computers without Sumi:** their emulator reports, so the other
  computers' trays still show them.

**B. What Sumi shows.**

- A **Keep-awake** section in the tray menu, one line per host:
  - `work MacBook: kept awake (joined by typing) · last tap 12 s ago`
  - `Mac mini: asleep`
  - `ThinkPad: in use` (the selected host stays awake from real input)
  - `host 4: not plugged in`
- A line for the desk as a whole: `Tako: active` or
  `Tako: idle, keepalives stop in 25 s`. That makes the dead-man's switch
  visible: you can see the countdown to everything locking.
- A **"Keep this computer awake"** check item: the same as Hyper+H w, sent
  through the reader to that computer's emulator.
- ~~The tray icon gets a small mark while this computer is kept awake.~~
  Dropped 2026-12-15: it cluttered the icon at bar size; the menu and
  popover show it.
- Optional, later: a notification when this computer leaves the session
  unexpectedly ("left: on no display").

**C. Overrides (sumi/PLAN.md §4.4).** auto / always / never per host, stored
in the emulator (RAM first). "always" still stops when Tako goes idle or the
host sleeps: no always-on mode, ever (work security policy requires sleeping
when idle).

### Cheaper first step (optional)

Sumi asks **its own emulator** directly over the vendor interface (the
emulator already answers `HM_ECHO` itself). That needs no return-line or
reader changes, but each tray shows only its own computer. I'd go straight
to A: the return lines are proven, and the desk-wide view is the point.

### Firmware changes

Emulator (STATUS frame), reader (cache, `HM_HOSTS`, forward the toggle),
protocol v4. **All emulators need reflashing**, unlike the desk-mode work.

---

## 2. Keyboard pedometer (counted in the reader)

### Why the reader

It sees every key and mouse event for every computer and knows which host
each went to. One counter for the whole desk, nothing to install anywhere,
and it works for computers without Sumi.

### What it counts

Per host:

- **Key presses:** new key-down events only (not held keys or OS repeat; the
  reader sees reports, so a key is counted once when it appears).
- **Mouse:** button clicks, wheel ticks, and motion (sum of |dx| + |dy| in
  counts; the trackball's CPI is unknown, so no real distance unless
  configured).
- **Active minutes:** minutes with at least one key or click. The natural
  input for break reminders.

Not counted: the Hyper+H / Hyper+C / Hyper+V chords (swallowed), injected
paste chords, type-out, and emulator keepalives.

**Counts only, never which keys.** No message on any link carries key
identity: not per-key counts, not bigrams. That keeps the stats safe to show,
log or send to the telemetry node.

### Storage: the reader has no clock

- The reader keeps **cumulative counters since boot**, plus a random
  **boot id** chosen at power-up and its **uptime**.
- It also keeps a **per-minute ring** in RAM: say 24 h × 4 hosts × (keys,
  clicks) as u16 ≈ 23 KB, or 6 h for about 6 KB. An app that wasn't running
  can catch up on the recent history at minute resolution.
- **Sumi turns uptime into wall time** and keeps the dated history locally
  (SQLite in `~/.local/share/sumi/`). Any running Sumi records the whole
  desk, so the history survives as long as some computer had Sumi running.
  Each copy is complete for the times it ran; no syncing between them.
- A new boot id means the reader restarted: counters start from zero, and
  the app doesn't count that as a negative delta.
- Persisting counters to reader flash isn't needed (the apps hold history)
  and would stall core 1's USB host during writes (see §3).

### Protocol (v5, or folded into v4)

- `HM_GET_STATS` → `HM_STATS`: `[boot id u32][uptime s u32]` then per host
  `[keys u32][clicks u32][wheel u32][motion u32]`. That's 64 bytes for 4
  hosts, more than one report: send two hosts per message.
- `HM_GET_HISTORY [from minute u32]` → `HM_HISTORY` chunks of per-minute
  counts, like `SLOT_DATA`.
- The reader pushes nothing unprompted: apps poll every 60 s. Cheap, and no
  traffic when no app runs.

### What Sumi shows

- Tray line: `Today: 12,340 keys · 1,210 clicks · 5 h 10 m active`.
- A small window, opened from the menu: today by hour, per host (stacked
  bars), and the last 30 days. A daily total per computer.
- Later: break reminders (sumi/PLAN.md §9) built on active minutes and
  typing rate, and an end-of-day summary.

### Firmware changes

Reader only: counters in the keyboard and mouse paths, the minute ring, and
the two messages. Emulators untouched.

---

## 3. Programmable desk layout, with auto-discovery

### What's hard-coded today (`firmware/reader/matrix.c`)

- Host N is on matrix input N; in4 is the spare.
- out1 is the central display, out2 is on its right.
- The ThinkPad (in3) has a built-in screen that counts, at the far left.
- The three modes (which input on which output, where the keyboard goes),
  their hotkeys, and the EDID preset per output (2 = copy of out1's monitor,
  3 = out2's).

Rewiring anything means editing C and reflashing.

### Step 1: a saved layout

- A `desk.toml` on one computer, edited by hand at first:

  ```toml
  [[machine]]
  host = 1            # Hyper+H 1, emulator address 0
  name = "work MacBook"
  input = 1
  outputs = [1, 2]    # allowed matrix outputs
  builtin = false     # lid closed: its own screen doesn't count

  [[machine]]
  host = 3
  name = "ThinkPad"
  input = 3
  outputs = [1]
  builtin = true

  [screens]           # left to right
  order = ["builtin:3", "out1", "out2"]
  edid = { out1 = "2", out2 = "3" }

  [[mode]]
  name = "work"
  key = "w"
  out1 = 1            # host on each output
  out2 = 2
  keyboard = 1
  ```

- `sumi desk push` sends it to the reader (a new message, chunked like a
  clip). The reader validates it (inputs in range, no host on an output it
  doesn't allow, keys unique) and saves a compact binary form in the last
  flash sector.
- The reader's current tables become the built-in default, used when flash
  is empty or the saved layout is invalid.
- Everything else reads from the layout: `matrix_screen_neighbor`, the mode
  table, `has_builtin`, the Sumi tray (names, mode buttons).
- **Flash-write caution:** erasing and programming flash stalls execution
  from flash, and core 1 runs the PIO-USB host. Use the SDK's
  `flash_safe_execute` (it parks the other core), write only on an explicit
  push, and expect the keyboard and mouse to pause for a few tens of ms.

### Step 2: auto-discovery

| Fact | Can it be discovered? | How |
|---|---|---|
| Which computer is on which input | **Yes** | Displays appear when routed |
| Which computers have a built-in screen | **Yes** | The OS says so |
| Left-to-right order of the screens | **Partly** | One-time calibration |
| Which output is "central" | Follows from the order | |

- **Input ↔ computer.** Each Sumi reports the displays its computer sees:
  name, serial, built-in or not (macOS: `CGDisplay` / `NSScreen`; Niri:
  `niri msg outputs`). The reader knows the routing. When input k is routed
  to an output, the computer whose display list gains that monitor within a
  few seconds is on input k. This can happen quietly during ordinary mode
  changes, or as a short routine that gives each input a turn on the
  secondary display (about 5 s each, because every switch re-links HDMI).
  The EDID presets don't get in the way: whichever preset is set, the
  computer gains *a* display when routed, and loses it when routed away.
- **Built-in screens.** Reported by Sumi (built-in panel, lid open). That
  replaces the ThinkPad special case.
- **Order: calibration.** The matrix can't sense where monitors sit, and no
  computer sees both outputs at once (the ThinkPad only goes to central).
  Each OS's own arrangement helps, but can't say which side the secondary
  monitor is on. So:
  1. Pick a mode where every screen is in use (work mode shows all three).
  2. Sumi on every computer shows a big number on each of its screens.
  3. Press Hyper+H then the numbers in left-to-right order (or click them in
     order in any tray).
  4. The order is the same in every mode, so one pass is enough.
- **Computers without Sumi** report nothing: they need their line in
  `desk.toml`, or discovery by elimination (the one input left over).
- **Discovery suggests, you confirm:** the result is shown as a proposed
  `desk.toml` diff, not applied silently.

### Risks

- Full-screen windows on a chosen output under Niri (Wayland): Qt's
  `setScreen` + `showFullScreen` may need a Niri window rule. Fallback: a
  large floating window per screen.
- Display hot-plug events on macOS can arrive late (2–5 s after the HDMI
  re-link) and in bursts; discovery needs a generous window and a
  "settled" check.
- The reader's flash layout must leave room for the program and survive
  firmware updates (fixed last sector, versioned header, CRC).

---

## 4. Lock all

One command locks every computer on the desk, for walking away.

- **Trigger:** a hotkey (Hyper+H `x`, free today; `l` is taken by
  focus-right) and a "Lock all computers" item in every Sumi tray.
- **How each computer locks:**
  - With Sumi: Sumi runs the OS's own lock (macOS: the lock-screen API or
    Ctrl+Cmd+Q; Linux: `loginctl lock-session`, which Niri's locker honours).
    The reader already knows each computer's OS from HELLO.
  - Without Sumi: its emulator types the OS's lock chord (macOS
    Ctrl+Cmd+Q, Windows Win+L). Needs the OS per host: from a past HELLO, or
    the desk layout (§3). Linux without Sumi has no standard chord: skip it
    and say so.
- **Then:** every host leaves the keep-awake session (no taps on lock
  screens), and Tako treats itself as idle until the next real input.
- **Optional:** also put both monitors to sleep over CEC (the "away" mode
  below), and the reverse on the next key press.
- **Feedback:** LED pattern on the reader; the tray lists which computers
  confirmed and which only got the chord.
- Firmware: reader (hotkey, per-host dispatch), emulator (lock chord,
  a new bus message), Sumi (lock action), host protocol bump.

---

## 5. Lock time per computer

Today each emulator assumes its computer locks after 5 minutes without input
(`HOST_LOCK_MS`) and leaves the keep-awake session 15 s before that, so a
computer is never tapped after it has locked. Computers differ (a managed work
Mac might lock at 2 min, the Mac mini at 15), so a fixed guess is either too
short (it stops keeping awake early) or too long (taps hit a lock screen).

- **Automatic where possible: Sumi reads the OS's own setting.**
  - macOS: the screen-saver idle time plus the "require password after"
    delay (`defaults -currentHost read com.apple.screensaver idleTime`,
    `sysadminctl -screenLock status`); display-sleep time from `pmset -g`
    when the lock follows display sleep. A managed profile may set these
    instead: check the effective values.
  - Linux: there's no one place. Niri setups use swayidle, hypridle or
    similar; read the timeout from a configured command, or take it from
    the Sumi config.
- **Manual override** in `~/.config/sumi/config.toml` (`[keep_awake]
  lock_minutes = 10`), for when detection is wrong or impossible.
- **Flow:** Sumi sends `HM_SET_LOCK_TIME [seconds u16]` after HELLO and when
  the value changes; the reader forwards it to that computer's emulator on
  the bus (`TAKO_MSG_LOCK_TIME`); the emulator uses it instead of
  `HOST_LOCK_MS` and reports it in STATUS. RAM only: Sumi resends it after
  any reboot, so no flash writes.
- **Computers without Sumi:** keep the 5 min default, or take a value from
  the desk layout (§3) later.
- **Tray:** each keep-awake line shows the lock time in use and where it came
  from ("locks after 10 min, from macOS settings").
- Sanity limits: 1 to 120 min; the 15 s margin stays.

## 6. Left-click popover in Sumi

The right-click menu is getting long (clipboard, desk mode, keep-awake rows),
and menus can't show anything live. A left-click popover: a small window
under the tray icon.

- **Contents, top to bottom:**
  - Desk: mode buttons in a row (current one highlighted), what's on each
    monitor, Re-link.
  - Computers: one row per host with the keyboard's current host
    highlighted. Click a row to switch the keyboard and mouse there (Sumi
    PLAN §4.3). The keep-awake state and checkbox are on the same row.
  - Clipboard: origin, age, preview, Clear.
  - Today: the pedometer line, once §2 exists.
  - Footer: Tako status, settings, Quit.
- **Updates live** while open (ages tick, a mode change shows progress).
- **Closes** on Esc, focus loss, or a second click on the icon.
- **The right-click menu stays,** slimmed down to quick actions.
- **Wayland / Niri:** left-click popups from a window-less app were refused
  in v0.1. Use an ordinary frameless window instead, with a Niri
  `window-rule` (match Sumi's app id, `open-floating true`, a fixed size and
  a position near the bar). The README documents the rule. On macOS, a
  borderless window positioned under the menu-bar icon.
- Qt Widgets, no QML: keeps the app small and the code in one style.

## 7. Audio feedback

A small sound for hotkeys that otherwise act silently or only light an LED
under the desk.

- **Hardware:** a passive piezo buzzer on a free reader pin (GP16–22 are
  free; say GP16), driven by PWM. A small piezo can be driven straight from
  the pin through a ~100 Ω resistor; a transistor if it needs more volume.
  Goes in `docs/pinout.md` once wired.
- **Firmware:** a non-blocking tone player: a queue of (frequency, ms)
  notes stepped from the app loop, like the LED patterns. PWM keeps going on
  its own, so nothing blocks typing.
- **Sounds (short, quiet, distinct):**
  - host switch: the host number in Morse, one pitch: 1 = E `.`,
    2 = I `..`, 3 = S `...`, 4 = A `.-`
  - "no screen there" / edge (h / l), and unknown or cancelled commands: a
    low buzz
  - keep-awake on / off (Hyper+H w): rising / falling two-note
  - desk mode done / failed: three quick rising notes / two low ones
  - Hyper+C confirmed / refused: a tick / a buzz (needs Sumi's result; the
    reader sees it)
- **Mute:** Hyper+H `s` toggles sound, and a Sumi setting does the same.
  Remembered across reboots: the one setting worth a flash write (rare, on
  an explicit toggle).
- Volume by PWM duty cycle; a quiet default.

---

## 8. Everything else on the list

Gathered from the other docs so nothing gets lost; the linked doc has the
detail.

**Sumi** ([../sumi/PLAN.md](../sumi/PLAN.md)):
- KM switching buttons in the tray: one per host, plus "last" (§4.3).
- Keep-awake overrides per host: auto / always / never (§4.4; this doc §1C).
- Notification when this computer leaves the session unexpectedly (§1).
- Auto clipboard sync: every copy uploads, opted-in hosts apply it (§9).
- A host switch carries the clipboard to the destination (§9).
- Break reminders and an end-of-day summary, from the pedometer (§9).
- `sumi notify "build done"`, shown on whichever host is active (§9).
- "Open this URL on …" another computer (§9).
- Desk health and diagnostics view (§9).
- Windows build; an Android thin client over USB OTG (§9).

**Desk modes** ([plan-hdmi-modes.md](plan-hdmi-modes.md)):
- `n` / `p` cycle only through computers on a screen in the current mode (2d).
- "Away" mode: both monitors off over CEC (pairs with lock all).
- Turn off the matrix's auto-CEC once (`SET AUTOCEC_FN out1 off`, `out2`).

**Firmware** ([firmware.md](firmware.md), [../firmware/README.md](../firmware/README.md)):
- Keyboard LEDs (Caps/Num) follow the active host: emulators cache their
  host's LED state, the reader fetches it on a switch (the return lines
  now exist).
- NKRO and media keys (the reader forces boot protocol: 6KRO, no media).
- A presence sensor (on the keyboard or on Tako) for exact lock-when-away.

**Telemetry** ([telemetry.md](telemetry.md)):
- Home Assistant: a bus-tap node publishing live/idle and the active host
  (status only, never keys).
- The "health manager" idea: desk-wide activity and break signals.
