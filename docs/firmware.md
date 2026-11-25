# Tako — Firmware & Behavior

## Keep-awake / heartbeat model (the core spec)

**Tako's standout feature:** it keeps **every connected host awake while you're
working** — not just the one you're using — and it does this with **any keyboard**,
no special hardware. As long as you're at the desk using it, all connected machines
stay out of sleep; when you go idle, they wind down and lock on their own timers.
That "awake while active, sleeps/locks when idle" behavior is exactly what
corporate security policies **require** — so this is the base mode, not a bypass.

Why it's worth building even by itself: keeping several machines awake is a daily
grind (Teams/Slack flip to "away," notifications stop surfacing, boxes suspend
mid-task). One keyboard's activity now keeps your whole desk awake.

### The mechanism

- The **reader** holds a **`live` / `idle`** state, refreshed by **input that changes something** (a new key state, button or
  motion; a device repeating an unchanged report doesn't count); 30 s without input → `idle`. It broadcasts a
  **tick** every 10 s carrying who's selected and the `live`/`idle` flag, and
  sends one immediately whenever the flag changes.
- **Selected emulator:** forwards the reader's stream to its host — your real
  typing/mousing keeps the active host awake, nothing special needed.
- **Non-selected emulators:** tap Shift every 30 s while the latest tick says
  `live`. A lone modifier counts as activity on every OS but types nothing — an
  unbound F-key made macOS beep and left `~` junk in terminals.

Two mutually-exclusive modes; no host is ever double-keepalived:

| Mode | Behavior | Host stays awake via |
|---|---|---|
| **Selected** | forwards the reader's stream | your real input |
| **Non-selected** | self-keepalive while ticks say `live` (and keep-awake is on) | self keepalive |

Each host can be taken out of keep-awake with **Hyper+H w** (toggle, sent to
the active host as a `wake` message). The emulator owns the setting and keeps
it in flash, so the reader never writes flash: an erase would stall its
software USB host long enough to upset devices. Default: on.

### Optional: presence-capable keyboard

The base mode goes idle when *you stop typing* — even if you're still sitting there
reading, all hosts eventually sleep (correct and policy-friendly). If you want them
to stay awake while you're **present but idle** — and lock the instant you actually
leave — use a keyboard that taps an inert key (F13/F15) off a presence sensor.
Those taps count as input, so they keep the reader `live` while you're there and
stop when you go: precise *awake-while-present / lock-when-away*. This is an
**opt-in upgrade you bring** (your keyboard now, or possibly a presence sensor on
Tako itself later) — the box needs nothing extra for the base mode.

### Fail-safe (dead-man's switch)

Keepalives stop the moment a tick says `idle`. Emulators also **time out**
(25 s — two missed 10 s ticks, so one dropped tick ≠ a lock) if ticks stop
altogether. So when input stops — you go idle (or leave, with a presence
keyboard), or the reader hangs / loses power / the bus breaks — keepalives stop,
and every host falls back to its own sleep/lock timer.

```
you're active     → reader "live" → ticks → non-selected keepalive; active host via real input → all awake
you go idle/leave → reader "idle" → idle tick → non-selected stop at once; active host gets nothing → all sleep/lock
reader hang / power loss / bus break → ticks stop → all sleep/lock
```

Everything fails toward **sleep/lock**, never "left wide open."

## Bus protocol

Single UART wire, **reader → all emulators** (TX-only in v1). Address-framed:

- `[addr][type][payload...]`
- `addr = k` → the emulator for computer *k* (unicast: HID report to forward)
- `addr = 0xFF` → broadcast (the "live" tick; **payload = active-host index**, so
  the tick doubles as the "who's selected" announcement). Reader also sends an
  immediate tick on every switch so selection is crisp.

Message types (v1): **HID report** (to active `k`), **live tick** (broadcast),
**wake toggle** (to active `k`, no payload).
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
  on any report:            refresh live-timer   // real input; a presence keyboard's F13 taps count too
  parse keyboard report:
    if hotkey chord:        change active k; emit SET SW to matrix; (LED update in v2)
    else:                   send report to emulator[k]  (addr k)
  live = (now - live-timer < LIVE_TIMEOUT)               // LIVE_TIMEOUT = 30 s
  every 10 s, or when live changes:
                            broadcast tick [active k, live] (addr 0xFF)
```

## Emulator state machine (plan)

```
init: TinyUSB device (composite kbd+mouse, Remote-Wakeup attribute set)
tud_mount_cb    → host awake, enumerated
tud_suspend_cb  → host asleep/off (bus idle)
tud_resume_cb   → host woke
loop:
  on bus msg addr==me, type==report:  emit HID report to host   (selected mode)
  on bus msg addr==0xFF, type==tick:  refresh tick-timer; selected = (k == my strap addr); save live
  on bus msg addr==me, type==wake:    flip keep-awake; LED 3 quick = on / 1 long = off; save to flash when bus quiet 1 s
  if NOT selected AND live AND keep-awake AND (now - tick-timer < TICK_TIMEOUT):   // TICK_TIMEOUT = 25 s
        every 30 s: tap Shift to host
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
- Keep the keepalive a lone modifier tap (Shift). Unbound F-keys aren't inert:
  macOS beeps on them and terminals turn them into escape sequences.
