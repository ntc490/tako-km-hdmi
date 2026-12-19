# Plan: a standalone device protocol (WIP)

> **Version 1 built 2026-12-18** (not yet on hardware): the wire format is
> [protocol/spec.md](../protocol/spec.md), with [protocol/dp.h](../protocol/dp.h)
> for devices. Tako and Sumi speak it. The name is still open ("DP" for now);
> the separate Python package and CLI aren't built (Sumi has its own
> `proto.py`). See [Open questions](#open-questions).

## Why

Sumi talks to Tako over a small protocol of its own
([tako_host_proto.h](../firmware/common/tako_host_proto.h), mirrored in
`sumi/src/sumi/proto.py`): 64-byte reports on a vendor HID interface, no
drivers needed on any OS. It works well, but it's welded to Tako: one version
number for everything, message types that only mean something to Tako, and
Sumi assumes the device on the other end is a Tako.

Pulled out on its own, the same idea is useful to any small USB gadget that
wants to talk to an app on the computer:

- **The Kubocho** (QMK) could answer "get pedometer", so its own key counts
  show up in Sumi or `sumi stats` even when it isn't plugged into Tako.
- **Tako** would answer the same basic questions as anything else (what are
  you, what firmware, reboot to the bootloader) plus its own: HID devices on
  the reader, the HDMI matrix, keep-awake, the clipboard slot.
- **Other people's devices:** a macro pad, a presence dongle, a desk light.
  One host library and one CLI, and the device only implements what it has.

## Shape of it

Three layers, kept separate so each can change on its own:

1. **Transport:** how bytes get there. A vendor HID interface (no drivers,
   works on Linux, macOS and Windows through hidapi / hidraw). Relaying
   through Tako later, maybe, with the same messages.
2. **Core:** what every device must answer. Small on purpose.
3. **Features:** optional sets of commands, each with its own ID and version,
   announced by the device. A host uses what's announced and ignores the rest.

### Core (every device)

| Command | Answer |
|---|---|
| **Hello** | protocol version, device name, firmware version and build, the list of features (ID + version each), max report size |
| **Ping / echo** | the same bytes back (link test) |
| **Bootloader** | reboot into the device's bootloader for flashing (if it has one), after a reply |

Discovery replaces today's single version number: a host never has to guess
what a device supports, and a device can add a feature without bumping
everyone else.

### Features (examples)

| Feature | Commands | Who'd implement it |
|---|---|---|
| **Pedometer** | totals, per-minute history (counts only, never which keys) | Tako, Kubocho, any keyboard |
| **HID devices** | list what's plugged into it: VID:PID, interfaces, kind | Tako reader |
| **Display switch** | list switches, inputs, outputs, routes; set a route or mode | Tako (HDMI matrix) |
| **Keep-awake** | per-host status, set on/off | Tako |
| **Clipboard slot** | upload, fetch, clear; "copy" / "paste" requests from the device | Tako |
| **Presence** | present / away, last seen | presence dongle, Kubocho's PIR |
| **Sound** | on/off, play a named sound | Tako |
| **Diagnostics** | counters and recent events (e.g. Tako's empty-report runs) | anyone |
| **Firmware update** | upload a package, verify, install, progress ([plan](plan-firmware-update.md)) | Tako |

Tako's current messages map onto these almost one to one, so the migration is
mostly renumbering.

### Message format (built: [spec.md](../protocol/spec.md))

Keep today's idea, a short header plus payload in one report, but make it
size-agnostic and give replies and errors a common form:

```
[feature][command][seq][flags][len][payload: len bytes]
flags: REPLY, ERROR, MORE (another message of this reply follows), EVENT (unsolicited)
```

- **Report size isn't fixed.** QMK's raw HID reports are 32 bytes; Tako's are
  64. The header is 5 bytes either way; Hello says the size, and long answers
  (history, the HID device list) come as several messages with MORE.
- **Errors are uniform:** unknown feature, unknown command, bad arguments,
  busy, refused. A host can handle every device's errors the same way.
- **Events** (Hyper+C pressed, the desk mode changed, presence changed) use
  the same format with EVENT set, so a host doesn't need a second channel.
- Little-endian, fixed-size fields, no strings longer than a report. Simple
  enough for C on a microcontroller and a few lines of Python.

## Gotchas

- **Coexisting with VIA / Vial on QMK.** QMK has one raw HID interface, and
  VIA owns it (usage page 0xFF60). A QMK keyboard either answers both
  protocols on that interface, telling them apart by the first byte, or skips
  VIA. Needs a look at how Vial handles its own extensions.
- **Finding devices without VID:PID.** Sumi finds Tako by VID:PID plus usage
  page 0xFF00, a page many devices use for their own purposes. A standalone
  protocol needs its own vendor usage page and usage (0xFFxx), and should
  confirm with Hello before trusting a device.
- **USB IDs.** Tako uses TinyUSB's placeholder VID 0xCAFE. Anything shared or
  sold needs real IDs; [pid.codes](https://pid.codes) gives free PIDs to open
  source hardware.
- **Who may send what.** Any program that can open the HID device can send
  any command, including Bootloader. On Linux that's whoever the udev rule
  allows. Probably fine for desk gadgets, but it should be a stated decision.
- **Relaying (later, if ever).** A device plugged into Tako's reader, like the
  Kubocho, is invisible to the computers: they only see their emulator, so
  Sumi can't ask the Kubocho for its pedometer directly. The reader is the
  Kubocho's USB host, so it could pass messages along ("for downstream device
  2: get pedometer") and send the answers back. Not in version 1; leaving
  room for an address field costs little.
- **Linux permissions.** hidraw needs a udev rule per device. A generic rule
  can't match on a usage page, so each device's VID:PID still goes in a rule.

## What gets built

- **A spec:** this document, grown into a reference with every core and
  feature message byte by byte.
- **A C header** for devices: framing, Hello, the core commands, and a
  dispatch table per feature. Usable from TinyUSB (Tako), and later from QMK.
- **A Python package** for hosts, separate from Sumi: find devices, Hello,
  typed calls per feature. Sumi becomes one user of it.
- **A small CLI:** `<name> list`, `<name> info`, `<name> pedometer`,
  `<name> bootloader`, handy for testing any device.

## Decided

- **Lives in this repo** for now, in its own directory (spec, C header,
  Python package), until it settles.
- **Feature IDs come from a registry in the spec**: one table, one byte each.
- **HID only.** No serial (CDC) transport.
- **Tako moves over in one step**: one protocol bump in Sumi and the reader,
  no gradual conversion. (Only one user so far.) **Done 2026-12-18.**
- **Header: feature + command, 1-byte seq** (wraps at 256; a host has only a
  few requests outstanding). Every request gets a reply; a reply with no
  payload is "OK"; errors are a code in an ERROR reply.
- **QMK / the Kubocho and relaying through Tako are later**, if ever: planned
  for (see [Gotchas](#gotchas)), not built in version 1.

## Open questions

1. **Name.** "Sumi protocol" ties it to the app. Some ideas, keeping the
   octopus-and-ink theme: **Inkwell**, **Siphon** (how an octopus talks to the
   water around it), **Sucker** (small, grips anything; maybe not). Or
   something plain: **Desk Gadget Protocol**.
2. **QMK, when it happens:** share the raw HID interface with VIA, or add a
   second raw interface (needs QMK changes)? Which does the Kubocho use today?
