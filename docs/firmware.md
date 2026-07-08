# Kodō — Firmware & Behavior

## Heartbeat / keepalive model (the core spec)

The keyboard is the **master heartbeat**. Everything else trusts it.

- The **keyboard** taps an inert keycode (**F13/F15**) whenever a person is
  present/idle. Its own presence logic decides when (this lives on the keyboard,
  not in the box). **This is mandatory** — the whole system depends on it.
- F13/F15 is **forwarded** (pass-through) to the **selected** host like any key.
  That is what keeps the *active* host awake. (It is *not* consumed at the reader.)
- The **reader** watches all incoming input (real keys, trackball, *and* F13/F15)
  to maintain a **`live` / `idle`** state.
- While `live`, the reader emits a **periodic "live" tick** on the bus
  (broadcast, every 1–2 s).

Two **mutually-exclusive** emulator modes:

| Mode | Behavior | How its host stays awake |
|---|---|---|
| **Selected** | forwards the reader's stream (real keys + F13 taps) | pass-through F13 |
| **Non-selected** | self-generates keepalives (F13/F15 or 0-movement mouse, local choice) while it hears "live" ticks | self keepalive |

No host is ever double-keepalived; every host is covered exactly once.

### Fail-safe (dead-man's switch)

Emulators **time out** (~5 s, generous so one dropped tick ≠ a lock) if the
"live" tick stops. So:

```
person present → keyboard taps F13 ─┬─ pass-through → active host awake
                                    └─ reader sees activity → "live" → ticks → non-selected keepalive
person leaves  → keyboard stops    ─┬─ active host gets nothing → locks
                                    └─ reader → idle → ticks stop → non-selected time out → lock
reader hangs / power loss / bus break → ticks stop → everything locks
```

Everything fails toward **locked**, never toward "left wide open." The single
point of failure is the keyboard's presence logic — build it robustly.

## Bus protocol

Single UART wire, **reader → all emulators** (TX-only in v1). Address-framed:

- `[addr][type][payload...]`
- `addr = k` → the emulator for computer *k* (unicast: HID report to forward)
- `addr = 0xFF` → broadcast (the "live" tick)

Message types (v1): **HID report** (to active `k`), **live tick** (broadcast).
F13/F15 never travels the bus as its own message — it rides inside the forwarded
HID report to the selected emulator.

**Future return path (v2, for keyboard LED status):** the real keyboard's LEDs
should follow the **active** host. Each emulator caches its own host's Caps/Num/
Scroll state (from the host's SetReport); on switch the reader fetches only the
newly-active emulator's cached state. Implement as a **single open-drain shared
return line** + one pull-up (reserve reader **GP9** / emulator **GP0**) — the
polled emulator drives, all others stay released → no contention. Preferred over
a mux or per-emulator RX pins.

## Switching (the unified hotkey)

On the switch hotkey, the reader does both halves atomically:

1. **KM:** retarget which emulator receives the forwarded stream (change the
   active `k`). The previously-active emulator drops to non-selected mode
   (self-keepalive); the new one starts forwarding.
2. **Video:** fire `SET SW in<k> out<n>` to the HDMI matrix over UART0→MAX3232,
   routing that computer's video to the monitor(s). Independent per-monitor
   routing is preserved (the matrix still does that). See
   [hdmi-matrix.md](hdmi-matrix.md).

One keystroke → keyboard/mouse *and* video move together.

## Reader main loop (plan)

```
init: set_sys_clock_khz(120000); start PIO-USB host; UART1 (bus) up; UART0 (matrix) up
loop:
  poll PIO-USB host → HID reports from keyboard + trackball
  on any report:            refresh live-timer
  parse keyboard report:
    if hotkey chord:        change active k; emit SET SW to matrix; (LED update in v2)
    else:                   send report to emulator[k]  (addr k)
  every 1–2 s while (now - live-timer < LIVE_TIMEOUT):
                            broadcast "live" tick (addr 0xFF)
```

## Emulator state machine (plan)

```
init: TinyUSB device (composite kbd+mouse, Remote-Wakeup attribute set)
tud_mount_cb    → host awake, enumerated
tud_suspend_cb  → host asleep/off (bus idle)
tud_resume_cb   → host woke
loop:
  on bus msg addr==me, type==report:  emit HID report to host   (selected mode)
  on bus msg addr==0xFF, type==tick:  refresh live-timer
  if NOT selected AND (now - live-timer < TICK_TIMEOUT):
        every K ms: emit inert keepalive (F13/F15 or 0-move mouse) to host
  if suspended AND have input to deliver:  tud_remote_wakeup()  (wakes S3 hosts)
```

## Firmware gotchas

- **System clock 120/240 MHz** for Pico-PIO-USB (reader).
- **Composite HID descriptor** on emulators must carry NKRO + consumer/media to
  preserve Kubocho features; don't fall back to boot keyboard.
- **Self-powered connect gating:** emulators are externally powered, so use the
  TinyUSB bus/mount callbacks to know host state; call `tud_connect()` /
  `tud_disconnect()` rather than assuming bus power.
- **Remote wakeup** only wakes **S3** hosts (VBUS present, bus suspended). S5/off
  needs Wake-on-LAN or the power button — out of scope (keepalives keep hosts
  locked-but-running, not off).
- Pick a keepalive keycode you never bind anywhere (F13–F24 are safe). If you
  later bind it, switch the keepalive to a 0-movement mouse report.
