# Plan: `sumi` the command, `sumi-ui` the tray app (WIP)

> **WIP.** Drafted 2026-12-18. Decisions are folded in below. Steps 1–4 of
> [the order of work](#order-of-work) are built.

## Why

Today `sumi` is the tray app and `sumi-stats` is a separate report tool. The
command line should do everything the tray does, and more, so Tako is usable
over SSH, from scripts, and on a computer that doesn't want a tray icon.

- **`sumi`** (was `sumi-stats`): a CLI with subcommands.
- **`sumi-ui`** (was `sumi`): the tray app, now one front end among several.

## Commands

| Command | Does | Needs |
|---|---|---|
| `sumi stats [day\|week\|month\|year]` | the pedometer report, as `sumi-stats` today (`--ago`, `--hosts`, `--bars`) | the history database only |
| `sumi tui` | browse the pedometer (`sumi-stats --tui` today) | the history database only |
| `sumi pbcopy` | stdin to Tako's desk clipboard slot, like Hyper+C; only while this computer is the active host | the daemon |
| `sumi pbpaste` | the slot to stdout | the daemon |
| `sumi emulators` | each emulator: host number, firmware version, present / active, the computer's OS, keep-awake state | the daemon, new firmware queries |
| `sumi hid` | the keyboards and mice plugged into the reader: VID:PID, interfaces, what each is used as, reports and failed polls | the daemon, firmware 0.8.0 |
| `sumi diag` | error counters: the reader's, the bus's, each emulator's | the daemon, firmware 0.8.0 |
| `sumi hdmi` | the HDMI matrix: answering or not, routing, EDID, current layout | the daemon (display GET) |
| `sumi daemon` | runs the link (below) | |

Later: `sumi layout [name]` to list / switch layouts and `sumi config
get/set/export/import` as the device config lands
([plan](plan-device-config.md)); `sumi update <package>` with firmware updates
([plan](plan-firmware-update.md)); `sumi awake <host> on|off`, `sumi bootloader
<target>`. The tray's actions should all have a command.

**Output:** every device command prints a human-readable table by default, and
JSON with `--json`, for scripts.

`pbcopy` / `pbpaste` are the names macOS uses; the same names on Linux keep
muscle memory, and don't clash because they're subcommands. Formats: text at
first; `--format` for images etc. if the slot ever carries them from a shell.
`pbcopy` works like Hyper+C: from this computer, while it's the active host.
Elsewhere it's refused with a message; there's no `--host` option.

**Dropped:** `sumi cp host:file host:` (copying files between computers over
the bus). The clipboard covers it well enough.

## Who owns the link: `sumi daemon`

Only one process per computer may talk to Tako. Linux and macOS both let two
processes open the vendor HID interface, but each then gets every message: a
Hyper+V paste request would be answered twice and replies could land in the
wrong process.

- **`sumi daemon`**: headless, one per computer, the only process with the HID
  interface open. Does what the tray does in the background today: the HELLO
  heartbeat, clipboard upload / paste, keep-awake and lock time, recording the
  pedometer history.
- **Starting it is separate** from `sumi-ui`: a systemd user service (Linux)
  or a launchd agent (macOS), installed on its own. `sumi-ui` doesn't start
  the daemon; it shows "Sumi daemon not running" if it isn't.
- **Clients** talk to it over a local socket: a Unix socket
  (`$XDG_RUNTIME_DIR/sumi.sock`, or `~/Library/Caches/sumi/sumi.sock` on
  macOS), a named pipe on Windows. Clients are the `sumi` subcommands and
  `sumi-ui`.
- **The socket API**: JSON lines, request/reply plus pushed events (desk
  changed, hosts changed, slot changed) so the tray stays live. Mirrors the
  device protocol's features rather than its bytes.
- **Without a daemon**: `stats` / `tui` still work (they read the database);
  device commands say "Sumi isn't running" and how to start it, rather than
  opening the HID themselves.

This also makes the tray optional: a machine can run just the daemon.

## Firmware support (built with DP, 2026-12-18)

| For | Uses |
|---|---|
| `sumi emulators` | keep-awake GET (status flags), Tako EMULATORS (firmware version, Sumi's OS), core HELLO (the reader's version) |
| `sumi hid` | HID devices LIST: every mounted interface, its use, reports and failed polls |
| `sumi diag` | diagnostics COUNTERS: reader (dropped events, failed polls, bad return-line frames), each emulator (bus CRC errors, missed input frames, reports it couldn't pass on) |
| `sumi hdmi` | display switch GET |
| `pbcopy` / `pbpaste` | the clipboard slot, as Hyper+C / Hyper+V use it |

Emulators report their version and counters in their bus STATUS (since
0.8.0); an older emulator shows as "firmware older than 0.8.0". The HID list
shows VID:PID only: names would need string-descriptor reads on the reader.

## Packaging

- One Python package, two entry points: `sumi` (CLI + daemon) and `sumi-ui`.
- **PySide6 only for `sumi-ui`**, as an optional extra (`pip install
  sumi[ui]`), so the CLI and daemon install without Qt (servers, SSH boxes).
- **The daemon reads and sets this computer's clipboard without Qt.** It has
  to: Hyper+C uploads this computer's clipboard, and Hyper+V sets it before
  pasting. Today the tray does both through Qt. Instead, the daemon runs the
  platform's own tools: `wl-paste` / `wl-copy` on Wayland (Niri), `xclip` on
  X11, `pbpaste` / `pbcopy` on macOS (or AppKit). It only reads the clipboard
  when asked, so nothing watches it; the clipboard-history plan would add
  watching (`wl-paste --watch`) later.
- Rename in place: `sumi.report` becomes the `stats` / `tui` subcommands; keep
  a `sumi-stats` alias for a while.

## Order of work

1. **Rename and the offline commands**: `sumi stats`, `sumi tui`, `sumi-ui`
   for the tray. **Done 2026-12-18.**
2. **Split out the daemon** and the socket API; the tray becomes a client.
   The big step: the clipboard and keep-awake logic moves out of the Qt app.
   **Done 2026-12-18** (`core.py`, `daemon.py`, `ipc.py`, `remote.py`), with
   `emulators`, `hdmi`, `mode`, `awake`, `sound`, `clear` and `bootloader` on
   today's protocol. `emulators` has no firmware version or OS yet.
3. **`pbcopy` / `pbpaste`**: existing protocol, through the daemon. **Done
   2026-12-18.**
4. **`hid`, `diag`, and versions and OS in `emulators`**: the new firmware
   queries, on DP ([plan-device-protocol.md](plan-device-protocol.md)).
   **Built 2026-12-18**, not yet on hardware.
5. Config and layout commands, as `plan-device-config.md` lands.
