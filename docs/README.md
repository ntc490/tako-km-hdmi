# Tako (蛸)

> *octopus* — one keyboard, many arms; a KM switch that reaches every machine at once.

> **Name:** **Tako** (蛸, "octopus") — one central body (the reader) with a tentacle
> to every computer (the emulators). Other names considered: Kodō (鼓動, heartbeat),
> Hikyaku (飛脚, courier), Kaji (舵, helm), Banken (番犬, watchdog).

## What it is

Tako is a hardware **KM switch** (keyboard + mouse, no video) built from RP2040
microcontrollers — one central "reader" body with a tentacle (an emulator) to
each computer. It shares one physical keyboard and trackball across several
computers, switched by a **hotkey**, and it does three things no off-the-shelf
switch does together:

1. **Instant, consistent switching** — each computer sees an *always-enumerated*
   emulated keyboard/mouse, so switching just re-points the input stream. No USB
   re-enumeration, no multi-second delay, works at the login screen / BIOS.
2. **Keeps every machine awake while you're working** — not just the one you're
   on, and **with any keyboard** (no special hardware). While you're at the desk
   using it, all connected hosts stay out of sleep; when you go idle they lock on
   their own timers — exactly what security policies want. An optional
   presence-capable keyboard extends this to *while you're present but not typing*.
3. **Drives the HDMI matrix too** — one hotkey switches keyboard/mouse *and*
   routes video on the [Binary B-660-MTRX-4X2 HDMI matrix](hdmi-matrix.md) over
   RS-232, while preserving the matrix's independent per-monitor routing.

> **The keep-awake feature alone justifies the build — for anyone.** Keeping
> several machines awake is a genuine daily grind: chat/presence indicators
> (Teams, Slack) flip to "away," notifications stop surfacing, boxes suspend
> mid-task. Tako makes *one* keyboard's activity keep **all** your machines awake
> while you work — a hardware "caffeine" for your whole desk — and lets them
> sleep/lock when you step away, so it stays compatible with corporate idle-lock
> policies. Useful to anyone running more than one computer, fancy keyboard or not.
> See [firmware.md](firmware.md) for the model.

Built from parts already on the bench: **genuine** Raspberry Pi Pico boards (one
per computer plus one "reader" — not bargain clones, which often drop the
VBUS→VSYS schottky the power design depends on; see
[hardware.md](hardware.md#power-architecture)), a USB hub, a MAX3232 level
shifter, and a 5 V supply.

## Why it exists

Commercial options each fail one requirement:

- **Cheap USB data switches** re-enumerate on every toggle → multi-second,
  inconsistent delay (measured ~3 s on this setup; host-side enumeration itself
  is only ~0.55 s — the rest is the switch presenting the device).
- **Emulation KM switches** (Level1Techs $230, Lindy hard to source in US,
  ATEN $427) fix switching but are pricey and don't keep *all* hosts awake.
- **Seamless (scaled) switchers** add 1–3 frames of latency — unacceptable for
  interactive mousing.
- **Software KVM** (Synergy/Deskflow) has macOS scroll bugs, a login-screen
  hole, and **doesn't work on the Linux box** (Niri/Wayland lacks the input
  capture/injection protocols).

Tako is the low-latency, low-cost, fully-hackable answer that also folds in the
video matrix.

## Documentation

| Doc | Contents |
|---|---|
| [pinout.md](pinout.md) | **Master pinout**: every reader, emulator and MAX3232 pin, straps, cables |
| [hardware.md](hardware.md) | System + power architecture, emulator & reader wiring, pin tables, BOM |
| [wiring.md](wiring.md) | Full-system schematic — reader node, emulators, the shared rail, power rules |
| [firmware.md](firmware.md) | Heartbeat/keepalive model, bus protocol, switching behavior, firmware plan |
| [hdmi-matrix.md](hdmi-matrix.md) | RS-232 reference for the HDMI matrix (commands, pinout, limits) |
| [telemetry.md](telemetry.md) | (future) publish live/idle + active host to Home Assistant via a bus-tap node |
| [plan-hdmi-modes.md](plan-hdmi-modes.md) | Desk modes: matrix control, Hyper+H m, focus by screen (built) |
| [plan-next.md](plan-next.md) | Next: keep-awake status (built), pedometer, programmable desk layout, lock all, and the whole backlog |
| [plan-clipboard-history.md](plan-clipboard-history.md) | **WIP**: clipboard history in Sumi (Jumpcut-style cycling with Hyper+B); open questions to settle before building |
| [plan-enclosure.md](plan-enclosure.md) | **WIP**: enclosure: all connectors on the back, lights / buttons / piezo in front, DIY-first with an optional PCB |
| [plan-device-protocol.md](plan-device-protocol.md) | **WIP**: Sumi's protocol as a standalone one: a small core, optional features, usable by Tako, the Kubocho and other gadgets |
| [plan-firmware-update.md](plan-firmware-update.md) | **WIP**: one package updates the reader and every emulator from Sumi, through a small loader on each Pico |
| [plan-device-config.md](plan-device-config.md) | **WIP**: settings on Tako (layouts, Tako-wide settings) vs. in Sumi's config; layouts drive Hyper+H h/l and the HDMI matrix |
| [plan-sumi-cli.md](plan-sumi-cli.md) | **WIP**: `sumi` becomes a CLI (stats, pbcopy, emulators, hid, hdmi) over a per-computer daemon; the tray becomes `sumi-ui` |

## Status

**Working prototype.** Reader, three emulators, switching and keep-awake sessions
run on the bench. The HDMI matrix port and the return lines are wired and tested
with bench firmware (`firmware/tools/`), not yet used by the production firmware.
