# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Read and write this computer's clipboard (text only).

Linux (Wayland): wl-clipboard. Qt's own clipboard only works while the app has
keyboard focus on Wayland, and a tray app never does.
macOS: Qt's clipboard (NSPasteboard underneath), which works in the background.

Password-manager entries are refused, never uploaded: they mark themselves with
x-kde-passwordManagerHint (Linux) or org.nspasteboard.ConcealedType /
TransientType (macOS).
"""

import subprocess
import sys

from PySide6.QtGui import QGuiApplication

LINUX_SECRET_TYPES = ("x-kde-passwordManagerHint",)
MAC_SECRET_TYPES = ("org.nspasteboard.ConcealedType", "org.nspasteboard.TransientType")


class ClipboardError(Exception):
    """The clipboard can't be read for upload; the message says why."""


def get_text() -> str:
    if sys.platform == "darwin":
        return _mac_get()
    return _wl_get()


def set_text(text: str) -> None:
    if sys.platform == "darwin":
        QGuiApplication.clipboard().setText(text)
    else:
        # wl-copy forks a process that serves the clipboard until something
        # else is copied. Detach it from our terminal and session, so Ctrl+C
        # on Sumi (or closing its terminal) doesn't wipe the clipboard.
        subprocess.run(["wl-copy"], input=text.encode(), check=True, timeout=5,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       start_new_session=True)


def _wl_get() -> str:
    types = subprocess.run(["wl-paste", "--list-types"], capture_output=True, text=True, timeout=5)
    if types.returncode != 0:
        raise ClipboardError("the clipboard is empty")
    offered = types.stdout.split()
    if any(t in offered for t in LINUX_SECRET_TYPES):
        raise ClipboardError("that's a password-manager entry; not sharing it")
    if not any(t.startswith("text/") or t in ("UTF8_STRING", "STRING", "TEXT") for t in offered):
        raise ClipboardError("the clipboard holds no text")
    r = subprocess.run(["wl-paste", "--no-newline", "--type", "text"], capture_output=True, timeout=5)
    if r.returncode != 0:
        raise ClipboardError("couldn't read the clipboard")
    return r.stdout.decode("utf-8", errors="replace")


def _mac_get() -> str:
    data = QGuiApplication.clipboard().mimeData()
    if data is None:
        raise ClipboardError("the clipboard is empty")
    formats = " ".join(data.formats())
    if any(t in formats for t in MAC_SECRET_TYPES):
        raise ClipboardError("that's a password-manager entry; not sharing it")
    if not data.hasText():
        raise ClipboardError("the clipboard holds no text")
    return data.text()
