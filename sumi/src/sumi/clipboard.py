# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Read and write this computer's clipboard (text only).

No Qt: the daemon reads and sets the clipboard on its own.
Linux (Wayland): wl-clipboard (wl-paste / wl-copy).
macOS: AppKit's NSPasteboard (pyobjc), which works from a background process
and shows the pasteboard types, so concealed entries can be refused.

Password-manager entries are refused, never uploaded: they mark themselves with
x-kde-passwordManagerHint (Linux) or org.nspasteboard.ConcealedType /
TransientType (macOS).
"""

import subprocess
import sys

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
        from AppKit import NSPasteboard, NSPasteboardTypeString
        pb = NSPasteboard.generalPasteboard()
        pb.clearContents()
        if not pb.setString_forType_(text, NSPasteboardTypeString):
            raise OSError("NSPasteboard refused the text")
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
    from AppKit import NSPasteboard, NSPasteboardTypeString
    pb = NSPasteboard.generalPasteboard()
    types = [str(t) for t in (pb.types() or [])]
    if not types:
        raise ClipboardError("the clipboard is empty")
    if any(t in types for t in MAC_SECRET_TYPES):
        raise ClipboardError("that's a password-manager entry; not sharing it")
    text = pb.stringForType_(NSPasteboardTypeString)
    if text is None:
        raise ClipboardError("the clipboard holds no text")
    return str(text)
