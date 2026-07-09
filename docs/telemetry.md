# Tako — Telemetry (future)

Publish Tako's **live/idle** status (and which computer is active) to Home
Assistant or any MQTT consumer — e.g. to reflect presence, drive automations, or
feed dashboards. Scoping only; nothing built yet.

## The key architectural call: tap the bus, don't burden the reader

The bus is already a **broadcast** (reader TX → everyone), so a telemetry node is
just *one more listener*. That isolation is the whole point.

```
   reader GP8 ──┬───────► emulator 0 RX
                ├───────► emulator 1 RX
                ├───────► emulator 2/3 RX
                └───────► TELEMETRY node RX   ← high-Z tap: RX + GND, no reader change
                                              (reader is the only driver — no contention)
```

The node decodes [`tako_proto.h`](../firmware/common/tako_proto.h):

- **`MSG_TICK`** carries the active-host index and *implies live* → publish
  `live` + `active_host`.
- **No tick for ~90 s** → `idle` (same rule the emulators use).

## Two paths

### A. WiFi on the reader (Pico W) — *not recommended first*
- Needs a **Pico W** (plain Pico has no radio); the D1 power design is unchanged.
- **Size is fine** (lwIP + MQTT ≈ 150–250 KB flash; 2 MB available).
- **Timing is the risk:** the CYW43 radio driver *itself uses PIO*, and
  Pico-PIO-USB already uses PIO on tight timing at 120 MHz. Coexisting WiFi + USB
  host on one RP2040 is known-finicky (PIO/DMA/IRQ contention) and can introduce
  **input jitter** — spending Tako's latency budget to save a board. Doable with
  care (USB host on core1, WiFi polled on core0, publish only on rare
  transitions), but it's fussy and always at risk.

### B. Separate bus-tap node — *recommended*
Total isolation from the input path; **zero reader changes**. Power it off the
shared 5 V rail.

- **ESP32 + ESPHome** — lowest effort for HA: a `uart` at 1 Mbps, a small lambda
  to frame-parse, and expose a `binary_sensor` (presence) + `sensor`
  (active host) over ESPHome's native HA API. No MQTT broker needed. ~an afternoon.
- **Pico W + lwIP MQTT** — to stay in the Pico ecosystem: reuse `tako_proto.h`,
  run the lwIP MQTT client, publish `tako/status`. ~150 lines, self-contained.

**Verdict:** Path B, ESP32 + ESPHome for the easiest HA integration. Keep the
reader a plain Pico.

## Notes to remember when building it

- **Idle latency:** the reader just *stops* ticking when idle, so a pure tap
  infers idle after the ~90 s timeout. For snappy idle→HA, add a tiny reader
  change: broadcast an explicit "idle" frame on the transition. Optional.
- **Privacy:** the bus carries *real keystrokes* (forwarded to the active host).
  A tap can see them — publish **status only** (presence + active host),
  **never key content**.
- **Richer telemetry is free** from the same tap if wanted later: activity/keys
  per host, "which machine has focus," last-active timestamps — all without
  touching the reader.

## Related idea: a "health manager" (TBD)

Originally planned for the keyboard, but Tako is arguably a better host: it has a
**central view of activity and presence across *all* machines**, not just one. A
telemetry node (or a Pico W reader) could drive things like active-time tracking,
break/ergonomic reminders, or system-health signals spanning the whole desk —
aggregated in one place instead of per-machine. Scope/define separately; noted
here because the telemetry tap is the natural data source for it.
