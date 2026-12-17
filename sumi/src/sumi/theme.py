# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Light / dark: follow the system, or [appearance] theme = "dark" / "light".

Following the system needs no help on macOS. On Linux, Qt reads the desktop's
setting (the xdg portal's color-scheme) only through its xdgdesktopportal
theme plugin, which compositors like Niri don't select; __main__ selects it
before the app starts, and then Qt follows the system live.

Forcing a scheme: macOS honors Qt's color-scheme request. On Linux neither
the portal plugin nor the generic theme does, so Sumi sets Fusion and its own
palette, copied from the one the portal plugin gives in each mode.
"""

import sys

from PySide6.QtCore import Qt
from PySide6.QtGui import QColor, QGuiApplication, QPalette

_DARK = {"Window": "#323232", "WindowText": "#f0f0f0", "Base": "#242424", "AlternateBase": "#2b2b2b",
         "Text": "#f0f0f0", "Button": "#323232", "ButtonText": "#f0f0f0", "BrightText": "#4b4b4b",
         "Highlight": "#308cc6", "HighlightedText": "#f0f0f0", "ToolTipBase": "#ffffdc",
         "ToolTipText": "#000000", "Link": "#308cc6", "Mid": "#262626", "Dark": "#212121",
         "Light": "#4b4b4b", "Midlight": "#2a2a2a", "Shadow": "#191919"}
_LIGHT = {"Window": "#efefef", "WindowText": "#000000", "Base": "#ffffff", "AlternateBase": "#f7f7f7",
          "Text": "#000000", "Button": "#efefef", "ButtonText": "#000000", "BrightText": "#ffffff",
          "Highlight": "#308cc6", "HighlightedText": "#ffffff", "ToolTipBase": "#ffffdc",
          "ToolTipText": "#000000", "Link": "#0000ff", "Mid": "#b8b8b8", "Dark": "#9f9f9f",
          "Light": "#ffffff", "Midlight": "#cacaca", "Shadow": "#767676"}


def forced(config: dict) -> str | None:
    """"dark" or "light" if the config pins one, else None (follow the system)."""
    theme = config.get("appearance", {}).get("theme")
    return theme if theme in ("dark", "light") else None


def is_dark(config: dict) -> bool:
    """Is Sumi dark? Unknown counts as dark (the usual Linux bar)."""
    pinned = forced(config)
    if pinned:
        return pinned == "dark"
    return QGuiApplication.styleHints().colorScheme() != Qt.ColorScheme.Light


def _palette(dark: bool) -> QPalette:
    colors = _DARK if dark else _LIGHT
    p = QPalette()
    for role, c in colors.items():
        p.setColor(getattr(QPalette.ColorRole, role), QColor(c))
    hint = QColor(colors["WindowText"])
    hint.setAlpha(128)                          # placeholder text: the dimmed lines
    p.setColor(QPalette.ColorRole.PlaceholderText, hint)
    off = QColor("#828282" if dark else "#bebebe")
    for role in ("WindowText", "Text", "ButtonText"):
        p.setColor(QPalette.ColorGroup.Disabled, getattr(QPalette.ColorRole, role), off)
    return p


def apply(app, config: dict) -> None:
    pinned = forced(config)
    if not pinned:
        return
    dark = pinned == "dark"
    app.styleHints().setColorScheme(Qt.ColorScheme.Dark if dark else Qt.ColorScheme.Light)
    if sys.platform != "darwin":
        app.setStyle("Fusion")
        app.setPalette(_palette(dark))
