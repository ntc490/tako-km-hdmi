# DP: a small protocol for desk gadgets (version 1)

> Working name "DP" (device protocol) until it gets a real one. Design and
> reasoning: [docs/plan-device-protocol.md](../docs/plan-device-protocol.md).
> Implementations: [dp.h](dp.h) (C, devices), `sumi/src/sumi/proto.py`
> (Python, hosts). Tako's own payloads: `firmware/common/tako_host_proto.h`.

A host app talks to a device over a vendor HID interface: fixed-size reports
(64 bytes on Tako), no drivers on any OS. Every report is one message.

## Message

```
[feature u8][command u8][seq u8][flags u8][len u8][payload: len bytes]
```

- **feature**: which feature the command belongs to (see the registry). 0 is
  the core every device has.
- **command**: per feature.
- **seq**: chosen by the host for a request (1–255), echoed in every reply to
  it. 0 in events.
- **flags**:

  | Bit | Name | Meaning |
  |---|---|---|
  | 0x01 | REPLY | a reply to the request with this seq |
  | 0x02 | ERROR | (with REPLY) failed: the payload is `[error code]` |
  | 0x04 | MORE | another reply to the same request follows |
  | 0x08 | EVENT | sent by the device on its own, not a reply |

- **len**: payload bytes, at most the report size minus 5 (59 on Tako).
  Padding after the payload is zero and ignored.
- Multi-byte fields are little-endian. Strings are UTF-8, not terminated,
  running to the end of the payload.

**Requests** have no flags. **Every request gets at least one reply** unless
its command says otherwise; a reply with no payload means "done, OK". A long
answer is several replies, all but the last with MORE. **Events** use the
command number of the GET whose reply they repeat (a "desk changed" event is
the desk GET's reply, sent unasked), or an event-only command number.

### Error codes

| Code | Name | Meaning |
|---|---|---|
| 1 | UNKNOWN_FEATURE | the device doesn't have this feature |
| 2 | UNKNOWN_COMMAND | the feature has no such command |
| 3 | BAD_ARGS | payload too short or a value out of range |
| 4 | BUSY | can't now (another operation is running) |
| 5 | REFUSED | not allowed (state, or a safety check) |
| 6 | TOO_BIG | doesn't fit |
| 7 | BAD_DATA | a checksum or offset didn't match |
| 8 | NOT_FOUND | the thing asked for isn't there (any more) |

## Feature registry

| ID | Feature | Version | Who |
|---|---|---|---|
| 0x00 | core | 1 | every device |
| 0x01 | diagnostics | 1 | |
| 0x02 | pedometer | 1 | Tako; a keyboard could |
| 0x03 | HID devices | 1 | Tako reader |
| 0x04 | display switch | 1 | Tako (HDMI matrix) |
| 0x05 | keep-awake | 1 | Tako |
| 0x06 | clipboard slot | 1 | Tako |
| 0x07 | sound | 1 | Tako |
| 0x08 | Tako hosts | 1 | Tako: which computer is this, the emulators |
| 0x09 | firmware update | — | reserved ([plan](../docs/plan-firmware-update.md)) |
| 0x0A | presence | — | reserved |

## Core (0x00)

| Cmd | Name | Request | Reply |
|---|---|---|---|
| 0x01 | HELLO | `[proto version][host OS: 'L' / 'M' / 'W' / 0]` | `[proto version][report size][fw major][fw minor][fw patch][fw build u32][n features]` then n × `[feature id][feature version]` |
| 0x02 | PING | any bytes | the same bytes |
| 0x03 | BOOTLOADER | `[target]["BOOT"]`: target 0xFF = this device | OK, then the device reboots into its bootloader |
| 0x04 | INFO | | `[device name]` |

- **fw build** is the low 32 bits of the firmware's git commit (0 if unknown).
- **HELLO doubles as a heartbeat** for devices that care whether an app is
  running (Tako sends events only to computers whose app said HELLO in the
  last 6 s; Sumi sends it every 2 s).
- A host should check the proto version first and stop if it doesn't know it.

## Tako's features

Payload layouts not spelled out here are in `tako_host_proto.h`, which names
each message `DP_<FEATURE>_<COMMAND>`.

**Diagnostics (0x01).** `0x01 COUNTERS`: replies (MORE) of up to 9 ×
`[source][counter id][value u32]`; source 0xFF is the reader, 0–3 an
emulator. Counter ids: `DIAG_*` in `tako_host_proto.h`.

**Pedometer (0x02).** `0x01 STATS` (two replies), `0x02 HISTORY
[from minute u32]` (replies with MORE until done).

**HID devices (0x03).** `0x01 LIST`: replies (MORE) of up to 3 interfaces
each, `[dev][itf][vid u16][pid u16][kind: 0 ignored / 1 keyboard / 2 mouse]
[itf protocol][report ID: 0/1][reports u32][failed polls u32]`. No devices:
one empty reply.

**Display switch (0x04).** `0x01 GET` (also an event on every change), `0x02
APPLY_MODE [mode]` (OK or BUSY now; GET events as it runs), `0x03 RELINK`.

**Keep-awake (0x05).** `0x01 GET` (also an event), `0x02 SET [host][on]`,
`0x03 LOCK_TIME [seconds u16]` (for the sender's own emulator).

**Clipboard slot (0x06).**

| Cmd | Name | |
|---|---|---|
| 0x01 | GET | the slot's info; also an event to every app when it changes |
| 0x02 | BEGIN | start an upload; **one reply, after the last DATA** (OK, TOO_BIG, BAD_DATA) |
| 0x03 | DATA | `[offset u32][bytes]`, in order; **no reply** |
| 0x04 | FETCH | `[id u32]`: replies (MORE) of `[offset u32][bytes]`; NOT_FOUND if the slot changed |
| 0x05 | CLEAR | empty the slot |
| 0x06 | INJECT | `[mods][key]`: type the paste chord; REFUSED outside a paste |
| 0x10 | COPY | event: Hyper+C on this computer: upload its clipboard |
| 0x11 | PASTE | event `[id u32]`: Hyper+V here: fetch, set the clipboard, INJECT |

**Sound (0x07).** `0x01 SET [on]`. (The current state rides in keep-awake's
GET.)

**Tako hosts (0x08).** `0x01 WHOAMI`: `[host index][n hosts]`. `0x02
EMULATORS`: `[n]` then n × `[present][fw major][fw minor][fw patch][fw build
u32][Sumi's OS or 0][flags]` (flags 0x01: its computer is active, 0x02: Sumi
runs there).

## On Tako's wire

Sumi ↔ emulator: 64-byte HID reports. Emulator ↔ reader: the first 5 + len
bytes, inside a `TAKO_MSG_HOST` bus frame (`tako_proto.h`). The emulator relays
without looking, except core PING, which it answers itself (a link test that
doesn't involve the reader).
