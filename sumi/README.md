# Sumi (墨)

A tray app for every computer on [Tako](../README.md). Version 0.1 does one
thing: a clipboard shared across the desk, over Tako's own USB link (no
network).

- **Hyper+C** on any computer: copy what's on its clipboard into Tako.
- **Hyper+V** on any computer: paste it there.

Copy normally first (Ctrl+C / Cmd+C), then Hyper+C. Tako holds one clip, text
only, up to 64 KB compressed, in RAM. Password-manager entries are refused.
Hyper is Ctrl+Alt+Shift+Super; the Tako reader catches the chords itself, so
nothing needs registering with the OS. On a computer not running Sumi, the
chords pass through untouched.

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
1 = "ThinkPad"
2 = "Work MacBook"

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
