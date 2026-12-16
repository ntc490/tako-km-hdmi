# Sumi (墨): Plan

**Sumi** (墨) means *octopus ink*. It's a small status-bar (tray / menu-bar) app for every computer plugged into **Tako**. It gives Tako an on-screen face and adds what the hardware can't do alone, starting with clipboard sharing.

**Tako** (蛸, *octopus*) is the hardware KM switch in this repo: one keyboard and mouse shared across several computers.
- A central **reader** Pico takes input from the real keyboard and trackball.
- One **emulator** Pico per computer presents an always-connected keyboard and mouse to that computer.
- Switching is a hotkey, and Tako also keeps every machine you're using awake and drives the HDMI matrix over RS-232.

See [`../docs/README.md`](../docs/README.md) for the full description.

Status: **v0.1 working on Linux and macOS (2026-12-12).** Hyper+C / Hyper+V clipboard sharing over the real hardware (firmware protocol v2 + a minimal tray app); see [README.md](README.md). Skipped the simulator: the hardware link was already proven. Desk modes in the tray (§4.2) added the same day (protocol v3). Host switching and the keep-awake view are next.

---

## 1. Ground rules

- **Tako is the only link.** There's no network, MQTT, Home Assistant or server. The machines don't need to share a network; they don't need a network at all. Everything goes over USB:
  - The app talks to **its own computer's Tako emulator** through a new **vendor HID interface**.
  - The emulator relays to the Tako reader, and the reader relays to the other emulators.
- **It works with whatever is plugged into Tako and running Sumi**, including the work MacBook Pro.
- **Platforms:** Linux (Niri) and macOS first. Windows and Android later. No GNOME or GTK anywhere.
- **Stack:** Python 3 + **PySide6** (Qt 6), plus **hidapi** for the HID link.

---

## 2. v1 scope

In scope:

1. **Clipboard sharing, explicit:** Hyper+C / Hyper+V. Hyper = Ctrl+Alt+Shift+Super, snooped by the Tako reader.
2. **Monitor mode control:** pick work / thinkpad / mac-mini, as defined in `docs/plan-hdmi-modes.md`. Show the current mode and matrix routing. Include the "re-link central display" recovery.
3. **KM switching:** send the keyboard and mouse to any host. This is just another way in; the Hyper+H hotkeys stay primary.
4. **Keep-awake view and override:**
   - Show which hosts are being kept awake and why.
   - Override from the app: **auto** (today's join/leave rules), **always**, or **never**.
   - Keepalives still only run while Tako says you're *live*, so "always" never defeats idle-lock.
5. **Desk status:** which hosts are connected, asleep, or running Sumi, and which one is active.

Documented but **deferred**: auto clipboard sync, the keystroke pedometer (counted in Tako), break reminders, and extras (§9).

---

## 3. How the link works

```
 Host A                                Tako                                  Host B
┌──────────┐ USB  ┌────────────┐  return line   ┌────────┐ bus (1 Mbps) ┌────────────┐ USB  ┌──────────┐
│Sumi │◄────►│ emulator A │───────────────►│ reader │─────────────►│ emulator B │◄────►│Sumi │
│ (hidapi) │vendor│ kbd+mouse  │ (new, polled,  │        │ (existing,   │ kbd+mouse  │vendor│ (hidapi) │
└──────────┘ HID  │ +vendor HID│  shared)       │  RS-232├──► matrix   │ +vendor HID│ HID  └──────────┘
                  └────────────┘                └────────┘  broadcast)  └────────────┘
```

### 3.1 Vendor HID interface on each emulator

- Add a **third HID interface**: vendor usage page (e.g. 0xFF00), 64-byte IN and OUT reports. TinyUSB provides this as `TUD_HID_REPORT_DESC_GENERIC_INOUT`.
- **No drivers needed.** hidapi works on macOS (IOHIDManager), Linux (hidraw) and Windows.
  - **macOS:** a vendor usage page shouldn't trigger the **Input Monitoring** prompt, which covers keyboard and mouse usages. That matters on the work MBP. Confirm in Phase 0.
  - **Linux:** a udev rule gives your login session access to just this interface (`TAG+="uaccess"` on hidraw, matching Tako's VID:PID and interface 2). You don't need the `input` group. The rule is `platform/70-tako-sumi.rules`.
  - **Linux: use hidapi's `hidraw` backend** (`import hidraw as hid`). The pip `hidapi` package's default `hid` module on Linux is the **libusb** backend, which detaches the kernel driver when it opens a device: the emulator's keyboard would vanish from the system.
  - **Match on VID:PID *and* usage page.** `0xCAFE` is TinyUSB's placeholder VID, so other dev boards may share it.

### 3.2 Return line: the key prerequisite

Today the bus runs one way only (reader → emulators). Every app→Tako message needs an emulator→reader path, which is already reserved: **reader GP9 (UART1 RX) and emulator GP0 (UART0 TX)**.

Several emulator TX pins can't share one reader RX directly: two talking at once garble each other. No separate interrupt line is needed either way. Two options:

- **A. Dedicated line per emulator (recommended).** Each emulator's GP0 (UART0 TX) gets its own wire to the reader:
  - emulator 0 → GP9 (hardware UART1 RX)
  - emulators 1–3 → three PIO UART receivers on **PIO1**, e.g. GP10, GP11, GP15
  - PIO0 belongs to PIO-USB. PIO1 only runs the debug-console TX, so it has three free state machines.
  - Free reader pins today: GP4–7, 10, 11, 15–22, 26–28.
  - Emulators transmit whenever they have something, so there's no polling protocol, no contention, and no diodes. The cost is four wires instead of one.
  - **Wired and tested 2026-12-11** for emulators 0–2 with `firmware/tools/link_test.c` (PING on the bus, PONG on the return line, ~405 µs round trip).
  - **Drain the PIO receivers from an interrupt** (or DMA). Their RX FIFO holds 8 bytes, 80 µs at 1 Mbaud. Polling from a main loop lost PONG bytes on GP10/GP11 whenever the loop stalled, while GP9 (hardware UART, 32-byte FIFO) never did.
- **B. One shared wire, polled.** Each emulator's TX goes through a Schottky diode (cathode at the emulator) onto one line with a pull-up at the reader. The reader polls each emulator in turn, and only the polled one answers. This saves wires, but needs a polling protocol and a scope check of edge quality at 1 Mbps.

Either option also covers the planned keyboard-LED return (v2 in `firmware.md`).

### 3.3 Throughput: a slow pipe, sized for text

| Link | Ceiling | Practical (estimate) |
|---|---|---|
| Vendor HID (full-speed interrupt, 64 B/ms) | 64 KB/s each way | ~30–60 KB/s from Python |
| Bus and return line @ 1 Mbps | ~100 KB/s raw | ~50–80 KB/s with framing and polling |

- **Text is quick.** Typical clips are under 10 KB, and zlib compression shrinks text 3–5×, so a paste takes well under a second.
- **Text only, by decision.** No images or files. The slot caps at **64 KB compressed** (roughly 200–300 KB of text).
- **Keystrokes keep priority.** The reader always sends HID reports first. A 64-byte clipboard frame occupies the bus for ~0.7 ms, so the worst-case extra input latency is under a millisecond.

---

## 4. Features in detail

### 4.1 Clipboard: Hyper+C / Hyper+V

The reader snoops Hyper, so **the hotkeys need no OS registration at all**: no Niri binds, no macOS hotkey API, nothing to break on Wayland.

**Hyper+C on host A** (copy normally first, then Hyper+C):
1. The reader swallows the chord and sends `CLIP_REQUEST` to emulator A, which passes it to Sumi A.
2. Sumi A reads the clipboard (text only in v1).
   - It refuses password-manager entries: on macOS, `org.nspasteboard.ConcealedType` / `TransientType`; on Linux, `x-kde-passwordManagerHint`.
   - It compresses the text and uploads it as `CLIP_BEGIN {id, mime, size, crc32}` plus `CLIP_DATA` chunks.
3. The reader stores it in **the desk slot: RAM only, never flash**, and announces `SLOT {id, origin, size}` to every app.
   - Compressed text over the cap is refused, and the app shows why.

**Hyper+V on host B:**
1. The reader sends `PASTE_REQUEST` to emulator B → Sumi B.
2. Sumi B downloads the slot (`CLIP_FETCH` → `CLIP_DATA` chunks), unless it already has that id cached, then sets its clipboard.
3. Sumi B replies `INJECT_CHORD {mods, key}`, and **emulator B types the paste chord itself** as ordinary keyboard reports.
   - This means no `wtype` and no macOS Accessibility permission.
   - The app picks the chord: Cmd+V on macOS, Ctrl+V on Linux, and Ctrl+Shift+V when the focused window is a terminal. On Niri the app checks the focused window's app id with `niri msg --json focused-window` against a configurable terminal list.
   - The emulator injects only after the physical Hyper modifiers are released, and only whitelisted paste chords. The vendor interface must never become a general keystroke injector.

**Why a reader-held slot rather than pushing to every machine:**
- Content only lands on a machine you actually paste on. That's a good property with a work laptop in the mix.
- Hyper+V works even if the source machine has gone to sleep since.
- It uses one upload and one download per paste.
- The cost is 64 KB of reader RAM. Size the slot after checking how much RAM the reader actually uses.

**Edge cases:**
- **Is Sumi running?** The emulator knows, because the app sends a heartbeat every ~2 s and the emulator reports app presence to the reader.
- **Hyper+C with no Sumi on the active host:** passed through to the host unchanged. Nothing there can read its clipboard.
- **Hyper+V with no Sumi on the active host: type-out fallback (decided).** Without the app, nothing can put the slot into the host's clipboard, so a paste chord would paste the host's *own* clipboard. Instead, **the emulator types the slot text out as keystrokes.** This works on any machine, even a locked-down one, a login screen or a VM console. Limits:
  - **ASCII only.** HID keystrokes can't express Japanese or other non-ASCII text; such a slot is refused with an error LED pattern.
  - **Layout and IME:** the emulator sends US keycodes, so the host must be on a US layout with the IME (fcitx5) off, or the text comes out garbled.
  - **Editors interfere:** auto-indent and auto-close mangle typed code, and a newline in a terminal runs the line.
  - **Slow:** a few hundred characters per second. Cap type-out at ~4 KB.
  - **As built:** the app uploads qualifying text (ASCII, ≤ 4 KB) uncompressed as `HF_TEXT_ASCII`, so the reader types straight from the slot with no decompressor. Anything else is zlib-compressed and can't be typed.
- **The slot expires** after 1 h, and the app has a "clear slot" button.
- The popover shows the slot's origin, age and a preview of the first line.

### 4.2 Monitor mode control

*Built (protocol v3): `GET_DESK`, `APPLY_MODE`, `RELINK`; the reader sends `DESK` to every app whenever the state changes.*

The reader owns the mode logic: the burst ordering, no-op avoidance, EDID-first, and no input left on both outputs. The app only **requests** things and **displays** state; it never sends matrix commands itself.

- Buttons: **work**, **thinkpad**, **mac-mini**, and **re-link central**.
- Status: the current mode, or **custom** if the routing matches no mode (because the front panel or remote changed it); out1 and out2 sources; whether the matrix link is up.
- While a mode is applying (~5 s), show a progress state, then success or the reader's error.

### 4.3 KM switching

- One button per host, plus **last**. This mirrors `Hyper+H ;` / `1`–`4`.
- As you noted, switching *away* sends your keyboard elsewhere, so the app is mainly useful for pulling the keyboard and mouse *to* the machine you're looking at.

### 4.4 Keep-awake view and override

*Built (protocol v4), without the overrides: see [../docs/plan-next.md](../docs/plan-next.md) §1.*

One row per host:
- name and emulator address
- connected / asleep / not plugged in
- **in session** (being kept awake), and why: joined by typing, manual, or pinned
- Sumi running
- override selector: **auto / always / never**

Notes:
- **always:** the host stays in the session regardless of the join/leave rules. Keepalives still stop when Tako goes *idle* and when the host sleeps.
- **never:** the host is never kept awake while it isn't selected.
- Overrides live in the emulator. RAM only to start, which matches today's sessions; flash later if wanted.

### 4.5 UI

*Built 2026-12-15: any click on the icon toggles the Sumi window (`popover.py`) on Linux and macOS: desk mode (changes behind a Change ▾ dropdown), keep-awake rows with checkboxes, clipboard, today's counts, sound, Quit. The tray menu is gone. Not yet: KM switching from it (§4.3, needs a reader message).*

- **Tray icon** tint shows whether this machine is active or not, and whether the clipboard slot holds something.
- **Left-click opens a compact popover:**
  - a mode row
  - a host row for KM switching, with the active host highlighted
  - the clipboard slot line (origin, age, preview, clear)
  - a "More ▸" button that expands to the keep-awake table, matrix routing, the link diagnostics log, and settings
- **Right-click opens a native menu** with the same quick actions plus Quit.
- **On Niri:**
  - Waybar has no `tray` module today; add `"tray"` to `modules-right`. Qt's tray uses StatusNotifierItem over D-Bus, with no GTK involved.
  - Wayland apps can't position their own windows, so add a Niri `window-rule` (match the app id, `open-floating true`, fixed size and position) to make the popover sit like one.

---

## 5. Tako firmware work (tracked here, done in `firmware/`)

In order of need:

1. **Emulator: vendor HID interface with loopback.** Echo OUT reports back as IN reports. This needs no return line and lets the app's HID transport be tested against real hardware right away. An emulator is already plugged into this X1.
   - **Done, tested on Linux 2026-12-11.** Interface 2, usage page 0xFF00, 64-byte interrupt IN and OUT at 1 ms; the emulator queues up to 8 reports. `tools/hid_loopback.py` on the X1: 500/500 echoes, ~2 ms round trip, 992 reports/s = 62 KB/s each way (the 64 KB/s ceiling for one 64-byte report per ms). Opened without sudo through the udev rule. **macOS: passed on the work MacBook 2026-12-11** (hidapi native backend).
2. **Return line hardware:** emulator GP0 → reader, a dedicated wire per emulator (GP9 + PIO1 receivers) or one shared polled wire (§3.2).
3. **Bus protocol v2:** *(clipboard subset built 2026-12-11: `TAKO_MSG_HOST` frames carry `tako_host_proto.h` messages; bus payload 64; no polling needed with dedicated return lines)*
   - Polling and the upstream frame.
   - Larger payloads for data frames. `TAKO_MAX_PAYLOAD` is 16 today; data frames want ~60.
   - New message types for §6.
   - Old emulators ignore unknown types (already the rule).
4. **Reader:** *(built 2026-12-11: return-line receivers on interrupts, the slot, Hyper+C/V with repeats, paste-chord injection; 2026-12-12: type-out fallback, for HF_TEXT_ASCII slots, so no inflate in the reader; not yet: status, app commands)*
   - Hyper+C / Hyper+V intercept. Hyper+C passes through when the active host has no app; Hyper+V falls back to typing the slot out (ASCII only, ~4 KB cap).
   - The clipboard slot.
   - Status snapshot.
   - Serving app commands (switch host, apply mode, relink, set override).
5. **Emulator:** *(built 2026-12-11: relay between the vendor interface and the bus/return line; app presence and chord injection live in the reader instead)*
   - App-presence heartbeat.
   - Relaying between the vendor HID interface and the bus.
   - Whitelisted chord injection after Hyper is released.
   - Override state (auto / always / never).
6. **Reader: modes and the matrix link.** This is plan-hdmi-modes 2a/2b, which you're already planning. The app's mode buttons go live when this lands; until then the reader answers "matrix not connected."

---

## 6. Protocol (draft)

The firmware owns the spec. Proposed home: `firmware/common/tako_host_proto.h`, mirrored by `sumi/src/sumi/proto.py`, with a protocol version in `HELLO` so mismatches fail loudly.

**HID report (64 bytes):** `[type][seq][flags][len][payload ≤ 60]`
- `seq` matches replies to requests.
- `flags` marks the first and last chunk.

**App → Tako:**

| Type | Payload |
|---|---|
| `HELLO` | protocol version, app version, OS (also serves as the heartbeat) |
| `GET_STATUS` | — |
| `SWITCH_HOST` | host index, or "last" |
| `APPLY_MODE` | mode id |
| `RELINK` | output |
| `SET_OVERRIDE` | host, auto/always/never |
| `CLIP_BEGIN` / `CLIP_DATA` | slot upload |
| `CLIP_FETCH` | slot id |
| `CLIP_CLEAR` | — |
| `INJECT_CHORD` | mods, key (whitelisted) |

**Tako → app:**

| Type | Payload |
|---|---|
| `HELLO_ACK` | protocol version, this host's index, firmware version |
| `STATUS` | active host, live/idle, per-host (connected, asleep, in session + reason, override, app present), mode id or custom, routing out1/out2, matrix link up |
| `EVENT` | something changed; re-fetch status |
| `CLIP_REQUEST` | Hyper+C pressed here |
| `PASTE_REQUEST` | Hyper+V pressed here |
| `SLOT` | id, origin, size, age |
| `CLIP_DATA` | slot download |
| `RESULT` | seq, ok or error code + short text |

Host names (MacBook Pro, ThinkPad, Mac mini) come from the reader's machine table, so every app shows the same names.

---

## 7. App design

**Language and libraries:**
- Python 3, PySide6, `hidapi` (cython-hidapi)
- `pyobjc-framework-Cocoa` on macOS (pasteboard)
- `wl-clipboard` on Linux. Qt's own clipboard only works while the app has focus on Wayland; `wl-paste` and `wl-copy` work in the background (verified on this X1).

**Transport abstraction:** everything goes through a `TakoLink` interface with three implementations:
- **`HidLink`:** the real device.
- **`SimLink`:** connects to **`sumi-sim`**, a Python fake of the Tako reader and emulators. It implements the §6 protocol over a local socket and holds fake host, mode and matrix state. Run two app instances as host 0 and host 1 on one machine (with a fake in-memory clipboard per instance) to test Hyper+C/V end to end. The sim CLI fires the hotkeys (`sumi-sim press hyper-c --host 0`).
- **`LoopbackLink`:** echoes the real emulator's HID reports back, for §5 step 1.

**Repo layout:**

```
sumi/
  PLAN.md
  pyproject.toml
  src/sumi/
    __main__.py        tray app entry
    proto.py           message encode/decode (mirrors tako_host_proto.h)
    link/              base.py, hid.py, sim.py, loopback.py
    sim/               sumi-sim: fake reader + emulators
    clipboard/         base.py, wayland.py, macos.py
    paste.py           chord selection (OS, focused-window check on Niri)
    state.py           desk status model (Qt signals)
    ui/                tray.py, popover.py, hosts.py, modes.py
    config.py          ~/.config/sumi/config.toml
  platform/
    70-tako-sumi.rules    udev: hidraw access for Tako's vendor interface
    niri-snippet.kdl           popover window rule
    sumi.service          systemd --user unit
    com.tako.sumi.plist   launchd agent
  tests/                       proto round-trips, sim-driven flows
```

**Packaging:** run from a venv until it settles. On macOS it should end up a **signed `.app`** (ad-hoc signing is fine) with `LSUIElement` (menu bar only, no Dock icon), via py2app or Briefcase.

---

## 8. Phases

**Phase 0: spikes (~1 day)**
1. PySide6 tray in Waybar (after adding `tray`) and in the macOS menu bar, with a floating popover under the Niri rule.
2. NSPasteboard read and write from a menu-bar-only app on both Macs. Watch for any new macOS clipboard-access prompt on programmatic reads.
3. `wl-copy` / `wl-paste` from the app (already confirmed working from the shell).
4. hidapi can open a vendor-page HID interface on the work MBP without prompts or MDM trouble. Use the loopback firmware for this once §5 step 1 exists. **Passed 2026-12-11:** `tools/hid_loopback.py` ran clean on the work MBP.

**Phase 1: skeleton plus simulator.** Protocol module, `sumi-sim`, `SimLink`, tray and popover, desk status model. Mode, host and override buttons work against the sim.

**Phase 2: clipboard.** Hyper+C/V flow end to end in the sim, real clipboards on Linux and macOS, and chord selection.

**Phase 3: real hardware.** `HidLink`, then loopback firmware, then return line, then protocol v2 in firmware, swapping out `SimLink` piece by piece. Udev rule, autostart units, macOS bundle.

**Phase 4: modes go live** once the reader's matrix link (§5 step 6) lands.

---

## 9. Later (documented, not in v1)

- **Auto clipboard sync:** every copy uploads to the slot (`wl-paste --watch` on Linux, `NSPasteboard.changeCount` polling on macOS), and opted-in hosts apply it automatically.
- **Switch carries the clipboard:** on a host switch, the slot is applied on the destination.
- **Keystroke pedometer, counted in Tako.**
  - The reader counts key presses per host (it sees every key and knows the active host). It counts only, never which keys, and the vendor interface never exposes key content.
  - The reader has no clock, so it serves cumulative counters. Each app samples them and keeps dated history locally, and any app can show desk-wide totals.
- **Break reminders:**
  - Driven by Tako's view of desk-wide activity: the live/idle state, and keystroke rate from the pedometer.
  - A presence-capable keyboard's F13 taps could tell "away" from "reading."
  - Escalating nudges: tray tint, then a notification, then an overlay; snooze and skip.
  - End-of-day summary.
- **Extras:**
  - `sumi notify "build done"`, delivered to whichever host is active.
  - "Open this URL on …"
  - an "away" mode (CEC both monitors off)
  - a desk health and diagnostics view
  - Windows build
  - Android: a thin client over USB OTG to an emulator. Android allows no background clipboard reads, so it would use the share sheet to send and receive into the slot.

---

## 10. Risks

- **The return line is new hardware on a shared, timing-sensitive bus.** Mitigation: diode-OR, a scope check, a fallback baud rate, and input frames always first.
- **Reader RAM** for the 64 KB slot alongside PIO-USB. Measure, and shrink the slot if needed.
- **Work MacBook:** IT may dislike a new USB device or a clipboard tool. The vendor interface needs no special permission (to confirm), and nothing leaves the MBP unless you press Hyper+C there.
- **macOS clipboard privacy:** newer macOS releases are adding prompts for programmatic pasteboard reads. Check in Phase 0.
- **`0xCAFE` VID** is shared with other TinyUSB devices. Match on usage page too, or get a free PID from pid.codes later.

---

## 11. Open questions

1. **Return line:** dedicated wire per emulator (recommended) or one shared polled wire? See §3.2.

