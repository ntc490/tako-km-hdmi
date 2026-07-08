# Kodō (鼓動)

> *heartbeat* — a DIY keyboard/mouse switch that keeps every machine alive.

> **Name is provisional.** Working name **Kodō** (鼓動, "heartbeat"). Alternatives considered:
> Tako (蛸, octopus — one brain, many tentacles), Hikyaku (飛脚, courier), Kaji (舵, helm), Banken (番犬, watchdog).

## What it is

Kodō is a hardware **KM switch** (keyboard + mouse, no video) built from cheap
RP2040 microcontrollers. It shares one physical keyboard and trackball across
several computers, switched by a **hotkey**, and it does three things no
off-the-shelf switch does together:

1. **Instant, consistent switching** — each computer sees an *always-enumerated*
   emulated keyboard/mouse, so switching just re-points the input stream. No USB
   re-enumeration, no multi-second delay, works at the login screen / BIOS.
2. **Keeps every machine awake** — not just the active one. A presence-driven
   heartbeat keeps all connected hosts out of sleep while you're present, and
   lets them all lock the moment you step away (fail-safe).
3. **Drives the HDMI matrix too** — one hotkey switches keyboard/mouse *and*
   routes video on the [Binary B-660-MTRX-4X2 HDMI matrix](hdmi-matrix.md) over
   RS-232, while preserving the matrix's independent per-monitor routing.

Built from parts already on the bench: ~$1 RP2040 clones (one per computer plus
one "reader"), a USB hub, a MAX3232 level shifter, and a 5 V supply.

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

Kodō is the low-latency, low-cost, fully-hackable answer that also folds in the
video matrix.

## Documentation

| Doc | Contents |
|---|---|
| [hardware.md](hardware.md) | System + power architecture, emulator & reader wiring, pin tables, BOM |
| [firmware.md](firmware.md) | Heartbeat/keepalive model, bus protocol, switching behavior, firmware plan |
| [hdmi-matrix.md](hdmi-matrix.md) | RS-232 reference for the HDMI matrix (commands, pinout, limits) |

## Status

**Design complete, not yet built.** Architecture and behavioral spec are frozen;
firmware not started.
