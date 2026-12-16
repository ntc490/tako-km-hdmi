# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The tray / menu-bar icon, and the status texts the Sumi window shows."""

import shutil
import subprocess
import sys

from PySide6.QtCore import QPointF, Qt
from PySide6.QtGui import QGuiApplication
from PySide6.QtGui import QColor, QIcon, QPainter, QPixmap
from PySide6.QtWidgets import QSystemTrayIcon

from . import proto


def dark_panel(config: dict) -> bool:
    """Is the bar the icon sits on dark? [tray] icon = "light" / "dark" in the
    config picks the icon outright; otherwise follow the desktop's light/dark
    setting (on Linux the portal's color-scheme, which Qt doesn't read without a
    platform theme), and assume a dark bar when nothing says."""
    choice = config.get("tray", {}).get("icon")
    if choice in ("light", "dark"):
        return choice == "light"            # a light icon is for a dark bar
    if sys.platform == "darwin":
        return QGuiApplication.styleHints().colorScheme() != Qt.ColorScheme.Light
    try:
        out = subprocess.run(
            ["busctl", "--user", "call", "org.freedesktop.portal.Desktop",
             "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", "ReadOne",
             "ss", "org.freedesktop.appearance", "color-scheme"],
            capture_output=True, text=True, timeout=2).stdout.split()
        if out[:2] == ["v", "u"]:
            return out[2] != "2"            # 1 = prefer dark, 2 = prefer light, 0 = no preference
    except (OSError, subprocess.SubprocessError, IndexError):
        pass
    return True


def _icon(connected: bool, has_slot: bool, dark: bool = True) -> QIcon:
    """An ink drop, light on a dark bar and dark on a light one; dimmed when Tako
    isn't reachable, with a dot when the slot holds text."""
    pm = QPixmap(64, 64)
    pm.fill(Qt.transparent)
    p = QPainter(pm)
    p.setRenderHint(QPainter.Antialiasing)
    p.setPen(Qt.NoPen)
    if dark:
        ink = QColor("#e6e8ee") if connected else QColor("#6b6f78")
    else:
        ink = QColor("#2b2b38") if connected else QColor("#9a9aa2")
    p.setBrush(ink)
    p.drawEllipse(10, 18, 44, 44)
    p.drawPolygon([QPointF(32, 2), QPointF(14, 32), QPointF(50, 32)])
    if has_slot:
        p.setBrush(QColor("#3d8bfd"))
        p.drawEllipse(38, 38, 22, 22)
    p.end()
    return QIcon(pm)


def _n(count: int, word: str) -> str:
    return f"{count:,} {word}{'' if count == 1 else 's'}"


def _ago(s: int) -> str:
    if s < 60:
        return "just now"
    if s < 3600:
        return f"{s // 60} min ago"
    return f"{s // 3600} h ago"


# ---- status texts, shared by the menu and the popover ------------------------------
def status_text(s) -> str:
    if not s.connected:
        return "Tako: not connected"
    if s.host is None:
        return "Tako: connected, waiting for the reader"
    return f"Tako: this is {s.host_name(s.host)}"


def slot_text(s) -> str:
    slot = s.slot if s.slot and not s.slot.empty else None
    if not slot:
        return "Clipboard: empty (Hyper+C to fill)"
    size = f"{slot.text_len} chars" if slot.text_len < 10000 else f"{slot.text_len // 1000}k chars"
    return f"Clipboard: {size} from {s.host_name(slot.origin)}, {_ago(s.slot_age_s())}"


def desk_text(s) -> str:
    d = s.desk
    if not (d and s.connected):
        return "Desk: unknown (no word from the reader)"
    if d.job == proto.JOB_MODE:
        return f"Desk: switching to {proto.MODES[d.job_mode]}…"
    if d.job == proto.JOB_RELINK:
        return "Desk: re-linking the central display…"
    if not d.answering:
        return "Desk: the matrix isn't answering"
    return f"Desk: {d.mode_name} mode"


def screens_text(s) -> str:
    d = s.desk
    if not (d and s.connected and d.out_in[0] and d.out_in[1]):
        return ""
    return f"Central: {s.input_name(d.out_in[0])} · secondary: {s.input_name(d.out_in[1])}"


def awake_text(s) -> str:
    if not (s.connected and s.hosts):
        return "Keep awake: no word from the reader"
    if not s.tako_live:
        return "Keep awake: Tako idle, no keepalives (computers lock on their own)"
    kept = sum(1 for h in s.hosts if h.reporting and h.in_session and not h.selected)
    return f"Keep awake: Tako active, keeping {kept} computer{'' if kept == 1 else 's'} awake"


def host_rows(s) -> list:
    """[(host index, HostStatus)] for the hosts worth a row: reporting, or named."""
    if not (s.connected and s.hosts):
        return []
    named = s.config.get("hosts", {})
    return [(i, h) for i, h in enumerate(s.hosts) if h.reporting or str(i + 1) in named]


def host_text(s, h) -> str:
    if not h.reporting:
        return "not reporting (unplugged, or old emulator firmware)"
    if not h.mounted:
        return "off or unplugged"
    if h.asleep:
        return "asleep"
    if h.selected:
        return "in use" + (" · kept awake when you switch away" if h.in_session else "")
    if h.in_session:
        why = proto.WHY_TEXT.get(h.why, "")
        if not s.tako_live:
            mins = (s.host_leave_in(h) + 59) // 60
            return f"kept awake ({why}) · Tako idle, no taps · locks in about {mins} min"
        tap = s.host_age(h.tap_age_s)
        when = f"{tap} s ago" if tap is not None and tap < 120 else _ago(tap) if tap is not None else ""
        return f"kept awake ({why})" + (f" · last tap {when}" if when else "")
    if h.why and h.why not in proto.WHY_JOIN:
        return f"not kept awake (left: {proto.WHY_TEXT.get(h.why, '?')})"
    return "not kept awake"


def lock_text(s, i, h) -> str:
    """ · locks after N min (where from), for computers that are on."""
    if not (h.reporting and h.mounted and not h.asleep and h.lock_s):
        return ""
    mins = f"{h.lock_s // 60} min" if h.lock_s % 60 == 0 else f"{h.lock_s} s"
    if not h.lock_set:
        return f" · locks after {mins} (assumed)"
    if i == s.host and s.lock_source:
        return f" · locks after {mins} ({s.lock_source})"
    return f" · locks after {mins}"


def today_text(day) -> str:
    if not day:
        return "Today: no pedometer history"
    h, m = divmod(day["active_min"], 60)
    return f"Today: {_n(day['keys'], 'key')} · {_n(day['clicks'], 'click')} · {h} h {m:02d} m active"


def today_host_text(s, host, keys, clicks) -> str:
    return f"{s.host_name(host)}: {_n(keys, 'key')} · {_n(clicks, 'click')}"


class Tray:
    """The tray / menu-bar icon. Any click toggles the Sumi window (popover.py),
    on every platform: one UI, kept in sync by being the same code."""

    def __init__(self, sumi):
        from .popover import Popover
        self.sumi = sumi
        self.dark = dark_panel(sumi.config)     # read once: restart Sumi after a theme change
        self.icon = QSystemTrayIcon()
        self.popover = Popover(sumi, self.icon)
        # No context menu: on Linux Waybar then sends a right-click to us
        # (ActivationReason.Context) instead of drawing a menu, and on macOS a
        # click reaches us instead of opening a menu.
        self.icon.activated.connect(self._activated)
        sumi.changed.connect(self.refresh)
        sumi.notify.connect(self._notify)
        self.refresh()
        self.icon.show()

    def _activated(self, reason):
        if reason in (QSystemTrayIcon.Trigger, QSystemTrayIcon.Context, QSystemTrayIcon.DoubleClick):
            self.popover.toggle()

    def _notify(self, title: str, text: str):
        # On Linux, Qt's showMessage also swaps the tray icon for the theme's
        # "information" icon while the message shows (a lightbulb in some
        # themes). Send it straight to the notification daemon instead.
        notify_send = shutil.which("notify-send") if sys.platform != "darwin" else None
        if notify_send:
            try:
                subprocess.Popen([notify_send, "--app-name=Sumi", "--expire-time=4000", title, text],
                                 stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL, start_new_session=True)
                return
            except OSError:
                pass
        self.icon.showMessage(title, text, QSystemTrayIcon.Information, 4000)

    def refresh(self):
        s = self.sumi
        slot = s.slot if s.slot and not s.slot.empty else None
        self.icon.setIcon(_icon(s.connected and s.host is not None, bool(slot), self.dark))
        self.icon.setToolTip(f"Sumi — {status_text(s)}")
