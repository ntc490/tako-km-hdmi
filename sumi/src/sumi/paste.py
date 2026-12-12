# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Which keystroke pastes into the focused window.

Tako types the chord itself (as the emulator's keyboard), so no Accessibility
permission or wtype is needed. The reader only accepts paste chords:
Cmd/Ctrl/Ctrl+Shift+V, Ctrl+Y and Shift+Insert.

macOS: Cmd+V everywhere. Linux (Niri): Ctrl+V, except for apps listed in the
config's [paste] table, matched on the focused window's app id.
"""

import json
import subprocess
import sys

from . import proto

CHORDS = {
    "ctrl+v": (proto.MOD_LCTRL, proto.KEY_V),
    "ctrl+shift+v": (proto.MOD_LCTRL | proto.MOD_LSHIFT, proto.KEY_V),
    "cmd+v": (proto.MOD_LGUI, proto.KEY_V),
    "ctrl+y": (proto.MOD_LCTRL, proto.KEY_Y),
    "shift+insert": (proto.MOD_LSHIFT, proto.KEY_INSERT),
}

# app id -> chord name. Terminals paste with Ctrl+Shift+V; in Emacs Ctrl+V
# scrolls, and Ctrl+Y yanks (the system clipboard, with select-enable-clipboard).
DEFAULT_APPS = {
    "kitty": "ctrl+shift+v",
    "foot": "ctrl+shift+v",
    "footclient": "ctrl+shift+v",
    "Alacritty": "ctrl+shift+v",
    "org.wezfurlong.wezterm": "ctrl+shift+v",
    "com.mitchellh.ghostty": "ctrl+shift+v",
    "org.gnome.Console": "ctrl+shift+v",
    "emacs": "ctrl+y",
    "Emacs": "ctrl+y",
}


def focused_app_id() -> str | None:
    try:
        r = subprocess.run(["niri", "msg", "--json", "focused-window"],
                           capture_output=True, text=True, timeout=1)
        win = json.loads(r.stdout) if r.returncode == 0 else None
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return None
    return (win or {}).get("app_id")


def chord(apps: dict[str, str]) -> tuple[int, int]:
    """(mods, key) for the focused window."""
    if sys.platform == "darwin":
        return CHORDS["cmd+v"]
    table = {**DEFAULT_APPS, **apps}
    name = table.get(focused_app_id() or "", "ctrl+v")
    return CHORDS.get(name, CHORDS["ctrl+v"])
