# Sumi (墨)

A tray app for every computer on [Tako](../README.md). It shares a clipboard
across the desk and shows and sets the desk mode, over Tako's own USB link (no
network).

- **Hyper+C** on any computer: copy what's on its clipboard into Tako.
- **Hyper+V** on any computer: paste it there.

Copy normally first (Ctrl+C / Cmd+C), then Hyper+C. Tako holds one clip, text
only, up to 64 KB compressed, in RAM. Password-manager entries are refused.
Hyper is Ctrl+Alt+Shift+Super; the Tako reader catches the chords itself, so
nothing needs registering with the OS. Holding Hyper, each tap of V pastes
again.

**Computers without Sumi:** Hyper+V makes Tako *type* the clip as keystrokes,
if it's short ASCII (up to 4 KB of printable characters, newlines and tabs).
Handy for a login screen, a VM console or a locked-down machine. Limits:

- The computer must be on a US keyboard layout, with any IME (e.g. fcitx5) off.
- Editors may auto-indent or auto-close what's typed, and in a terminal each
  newline runs the line.
- About 250 characters a second; press any key to stop it.
- Non-ASCII or longer clips can't be typed: Hyper+V there does nothing (the
  reader's debug console says why).

Hyper+C needs Sumi on the computer you copy from; without it the chord passes
through untouched, and so does Hyper+V when Tako's clipboard is empty.

**Desk modes:** the tray menu shows the current mode (work, ThinkPad, Mac mini,
or *custom* if the matrix's front panel or remote changed it) and what's on the
central and secondary monitors. Its mode buttons do the same as Hyper+H m w / t
/ m, and "Re-link the central display" the same as Hyper+H m r. Every
computer's menu follows changes, whichever computer or hotkey made them. The
reader does all the matrix work; a failed change shows a notification. Name the
hosts in the config (below) so the menu says "work MacBook", not "host 1".

**Keep-awake status:** the tray menu lists every computer on Tako and whether
it's being kept awake while you work elsewhere: in use, kept awake (and why,
with the last keepalive tap), asleep, off, or not kept awake (and why it left).
Tick a computer to keep it awake, untick to stop (the same as Hyper+H w on that
computer). When Tako goes idle the menu says so, with roughly when each
computer will lock. The tray icon gets a green ring while Tako is keeping this
computer awake.

**Lock time:** Tako keeps a computer awake only until just before it would lock
on its own, so each Sumi tells Tako how long its computer takes: from hypridle
or swayidle on Linux, from the screen-saver, display-sleep and password-delay
settings on macOS, or from `lock_minutes` in the config. Computers without Sumi
are assumed to lock after 5 minutes. The keep-awake lines show the value in use.
Check what Sumi detects with `python -m sumi.locktime`.

**Pedometer:** the Tako reader counts key presses and mouse clicks for every
computer (counts only, never which keys) and keeps the last 24 hours. Sumi
fetches them once a minute and keeps the history in
`~/.local/share/sumi/pedometer.db` (macOS: `~/Library/Application Support/Sumi`).
The menu shows today's keys, clicks and active time, with a breakdown by
computer; `python -m sumi.pedometer` prints the last 7 days. Each Sumi records
the whole desk, so any computer that was running Sumi has the full picture.

**Sound:** "Sound on Tako" in the menu turns the reader's beeps on and off, the
same as Hyper+H s.

The design and the rest of the roadmap: [PLAN.md](PLAN.md).

## Run it

Needs Python 3.11+, and on Linux `wl-clipboard` (Wayland).

```
cd sumi
python3 -m venv .venv
.venv/bin/pip install -e .
.venv/bin/sumi            # -v for debug logging
```

- **Linux:** install the udev rule once, so your session can open Tako's
  vendor interface: `sudo cp platform/70-tako-sumi.rules /etc/udev/rules.d/ &&
  sudo udevadm control --reload && sudo udevadm trigger`.
- **Niri / Waybar:** add `"tray"` to a `modules-*` list in the Waybar config, or
  the icon has nowhere to show (Sumi still works without it).
- **macOS:** works from a venv; the Python process shows a Dock icon until
  there's a proper app bundle.

## Config (optional)

`~/.config/sumi/config.toml`:

```toml
[hosts]                    # names for Tako's host numbers (Hyper+H 1..4)
1 = "work MacBook"
2 = "Mac mini"
3 = "ThinkPad"

[keep_awake]
lock_minutes = 10          # only if detection below gets it wrong

[paste]                    # Linux: focused app id -> paste chord
"org.kde.konsole" = "ctrl+shift+v"
```

Paste chords: `ctrl+v` (default), `ctrl+shift+v` (built in for common
terminals), `ctrl+y` (built in for Emacs), `shift+insert`. macOS always uses
Cmd+V. Find an app id with `niri msg focused-window`.

## Tests

```
.venv/bin/python tests/test_flow.py
.venv/bin/python tools/hid_loopback.py     # needs the emulator, with Sumi not running
```
