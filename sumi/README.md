# Sumi (墨)

A tray app (`sumi-ui`) and a command line (`sumi`) for every computer on
[Tako](../README.md). It shares a clipboard across the desk and shows and sets
the desk mode, over Tako's own USB link (no network).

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
computer will lock.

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
The window shows today's keys, clicks and active time, with a breakdown by
computer. Each Sumi records the whole desk, so any computer that was running
Sumi has the full picture.

`sumi stats` reports on the history (the tray needn't be running; plain text,
so it works over SSH too):

```sh
sumi stats                  # today, hour by hour, vs. yesterday and the last 7 days
sumi stats week             # this week day by day, vs. the weeks before
sumi stats month            # this month week by week, vs. the months before
sumi stats year             # this year month by month
sumi stats week --ago 1     # last week (any view; 2 = the one before ...)
sumi stats --hosts          # add the split by computer
sumi stats --bars active    # bars for active time (or clicks) instead of keys
sumi tui                    # browse: d/w/m/y, ←/→ older/newer, h, b, q
```

`sumi-stats` still works (with `--tui`) as the old name, for now. More `sumi`
commands are planned: [docs/plan-sumi-cli.md](../docs/plan-sumi-cli.md).

Weeks, months and years compare per day, so a period still in progress is
compared fairly. Stretches Sumi never saw (no Sumi running for over a day, or
the reader restarted before a fetch) show as "no data", not zero.

**Sound:** "Sound on Tako" in the window turns the reader's beeps on and off, the
same as Hyper+H s.

The design and the rest of the roadmap: [PLAN.md](PLAN.md).

## Run it

Needs Python 3.11+, and on Linux `wl-clipboard` (Wayland).

```
cd sumi
python3 -m venv .venv
.venv/bin/pip install -e '.[ui]'    # without [ui]: the daemon and command line only, no Qt
.venv/bin/sumi daemon               # the link to Tako; -v for debug logging
.venv/bin/sumi-ui                   # the tray app, in another terminal
.venv/bin/sumi emulators            # the command line
```

Three pieces:

- **`sumi daemon`** is the only process that talks to Tako: Hyper+C / Hyper+V,
  keep-awake, the pedometer history. One per computer. Without it, nothing
  works; the tray says "Sumi daemon not running".
- **`sumi-ui`** is the tray icon and window, a client of the daemon.
  Optional: a computer can run just the daemon.
- **`sumi`** commands talk to the daemon too (`stats` and `tui` read the
  history directly and need nothing running):

  ```sh
  sumi emulators          # each computer on Tako: present, active, firmware, kept awake
  sumi hid                # the keyboards and mice on the reader, failed polls
  sumi diag               # error counters: reader, bus, emulators
  sumi hdmi               # the matrix: mode, what each screen shows
  sumi mode thinkpad      # change the desk mode (no name: show it)
  echo hi | sumi pbcopy   # into Tako's clipboard (this computer must have the keyboard)
  sumi pbpaste            # Tako's clipboard to stdout
  sumi awake 2 on         # keep host 2 awake while it isn't selected
  sumi sound off          # the reader's beeps
  sumi clear              # empty Tako's clipboard
  sumi bootloader reader  # or 1-4: reboot a Pico into its bootloader
  ```

  `--json` on any of them for scripts.

**Start the daemon with the session**, as a service:

- **Linux (systemd):**
  ```sh
  mkdir -p ~/.config/systemd/user
  sed "s|@SUMI@|$PWD/.venv/bin/sumi|" platform/sumi.service > ~/.config/systemd/user/sumi.service
  systemctl --user daemon-reload && systemctl --user enable --now sumi
  journalctl --user -u sumi -f       # its log
  ```
- **macOS (launchd):**
  ```sh
  sed "s|@SUMI@|$PWD/.venv/bin/sumi|" platform/sumi.plist > ~/Library/LaunchAgents/sumi.plist
  launchctl load ~/Library/LaunchAgents/sumi.plist
  ```

Start `sumi-ui` however you start other tray apps (Niri: `spawn-at-startup`).

- **Linux:** install the udev rule once, so your session can open Tako's
  vendor interface: `sudo cp platform/70-tako-sumi.rules /etc/udev/rules.d/ &&
  sudo udevadm control --reload && sudo udevadm trigger`.
- **Niri / Waybar:** add `"tray"` to a `modules-*` list in the Waybar config, or
  the icon has nowhere to show (Sumi still works without it).
- **Clicking the icon** (either button) opens Sumi's window: desk mode, with
  changes behind its Change ▾ dropdown; keep-awake with checkboxes; clipboard;
  today's counts; sound; Quit. Esc, clicking elsewhere or clicking the icon
  again closes it. There's no separate menu. So Niri floats the window under
  the bar instead of tiling it, add this rule to `~/.config/niri/config.kdl`:

  ```kdl
  window-rule {
      match app-id="^sumi$"
      open-floating true
      open-focused true
      default-floating-position x=8 y=8 relative-to="top-right"
  }
  ```

  On macOS the same window opens right under the menu-bar icon.
- **macOS:** works from a venv; the Python process shows a Dock icon until
  there's a proper app bundle.

## Platforms

One codebase and one window for Linux and macOS. What differs is kept in
small, separate pieces:

| | Linux | macOS |
|---|---|---|
| Clipboard | `wl-clipboard` (clipboard.py) | AppKit's NSPasteboard (pyobjc) |
| Lock time | hypridle / swayidle (locktime.py) | screen saver, `pmset`, `sysadminctl` |
| Notifications | `notify-send` (keeps the tray icon still) | the tray (Qt), or `osascript` from the daemon |
| Window placement | the Niri rule above | under the menu-bar icon (popover.py) |
| Light / dark | the xdg portal's color-scheme, via Qt's `xdgdesktopportal` theme (theme.py) | native |
| Paste chord | from the focused app via `niri msg` (paste.py) | Cmd+V |

The tests (`tests/test_flow.py`) run on Linux. After a change, check on the
Mac: the window opens under the icon and closes on Esc or a click elsewhere;
Hyper+C / Hyper+V; `python -m sumi.locktime`.

### Updating

Every computer runs Sumi from its own git checkout. The install above is
editable (`pip install -e .` points the venv at `src/`), so updating is just
`git pull` and restarting the daemon and the tray (`systemctl --user restart
sumi`), on any platform. Run `.venv/bin/pip install -e '.[ui]'`
again only when `pyproject.toml` gains a dependency or a command; rebuild the
venv if Python itself is upgraded under it. On Linux, copy the udev rule again
if `platform/70-tako-sumi.rules` changes. Firmware is separate: Sumi warns once
per connection when its protocol doesn't match the reader's (Sumi and firmware
0.8.0 speak DP, [protocol/spec.md](../protocol/spec.md); older firmware spoke
Tako's own protocol 7, and the two don't mix). To flash a Pico, **Firmware ▾**
in the Sumi window reboots it into its bootloader (see
[firmware/README.md](../firmware/README.md)).

## Config (optional)

`~/.config/sumi/config.toml`:

```toml
[hosts]                    # names for Tako's host numbers (Hyper+H 1..4)
1 = "work MacBook"
2 = "Mac mini"
3 = "ThinkPad"

[keep_awake]
lock_minutes = 10          # only if detection below gets it wrong

[appearance]
theme = "dark"             # or "light"; default: follow the system, live

[tray]
icon = "light"             # or "dark"; default follows the desktop's light/dark setting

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
