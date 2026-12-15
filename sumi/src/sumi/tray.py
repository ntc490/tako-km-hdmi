# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The tray / menu-bar icon and its menu."""

from PySide6.QtCore import QPointF, Qt
from PySide6.QtGui import QAction, QColor, QIcon, QPainter, QPen, QPixmap
from PySide6.QtWidgets import QApplication, QMenu, QSystemTrayIcon

from . import proto


def _icon(connected: bool, has_slot: bool, kept_awake: bool = False) -> QIcon:
    """An ink drop: grey when Tako isn't reachable, with a dot when the slot holds
    text, and a green ring while Tako keeps this computer awake."""
    pm = QPixmap(64, 64)
    pm.fill(Qt.transparent)
    p = QPainter(pm)
    p.setRenderHint(QPainter.Antialiasing)
    p.setPen(Qt.NoPen)
    p.setBrush(QColor("#2b2b38") if connected else QColor("#9a9aa2"))
    p.drawEllipse(10, 18, 44, 44)
    p.drawPolygon([QPointF(32, 2), QPointF(14, 32), QPointF(50, 32)])
    if has_slot:
        p.setBrush(QColor("#3d8bfd"))
        p.drawEllipse(38, 38, 22, 22)
    if kept_awake:
        p.setBrush(Qt.NoBrush)
        p.setPen(QPen(QColor("#2fb344"), 5))
        p.drawEllipse(4, 4, 18, 18)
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


class Tray:
    def __init__(self, sumi):
        self.sumi = sumi
        self.icon = QSystemTrayIcon()
        self.menu = QMenu()
        self.status = QAction(enabled=False)
        self.slot = QAction(enabled=False)
        self.preview = QAction(enabled=False)
        self.clear = QAction("Clear Tako clipboard", triggered=sumi.clear_slot)
        quit_ = QAction("Quit Sumi", triggered=QApplication.quit)
        for a in (self.status, self.slot, self.preview):
            self.menu.addAction(a)
        # Pedometer: today's totals, and a submenu by computer.
        self.menu.addSeparator()
        self.today = QAction(enabled=False)
        self.menu.addAction(self.today)
        self.by_host = QMenu("Today by computer")
        self.menu.addMenu(self.by_host)
        # Desk: the current mode and screens, and buttons to change them.
        self.menu.addSeparator()
        self.desk = QAction(enabled=False)
        self.screens = QAction(enabled=False)
        self.menu.addAction(self.desk)
        self.menu.addAction(self.screens)
        self.modes = []
        for i in range(len(proto.MODES)):
            a = QAction(f"{proto.MODE_LABELS[i]} mode", checkable=True)
            a.triggered.connect(lambda _=False, i=i: sumi.apply_mode(i))
            self.menu.addAction(a)
            self.modes.append(a)
        self.relink = QAction("Re-link the central display", triggered=sumi.relink)
        self.menu.addAction(self.relink)
        # Keep-awake: Tako's state, then one checkable line per host.
        self.menu.addSeparator()
        self.awake = QAction(enabled=False)
        self.menu.addAction(self.awake)
        self.host_rows = []
        for i in range(4):
            a = QAction(checkable=True)
            a.triggered.connect(lambda on, i=i: sumi.set_awake(i, on))
            self.menu.addAction(a)
            self.host_rows.append(a)
        self.sound = QAction("Sound on Tako", checkable=True)
        self.sound.triggered.connect(sumi.set_sound)
        self.menu.addAction(self.sound)
        self.menu.addSeparator()
        self.menu.addAction(self.clear)
        self.menu.addAction(quit_)
        self.menu.aboutToShow.connect(self.refresh)     # ages tick while it's closed
        # Right-click shows this menu (on Linux the tray host draws it, over
        # D-Bus). No popup of our own on left-click: Wayland refuses popups
        # from a window-less app.
        self.icon.setContextMenu(self.menu)
        sumi.changed.connect(self.refresh)
        sumi.notify.connect(self._notify)
        self.refresh()
        self.icon.show()

    def _notify(self, title: str, text: str):
        self.icon.showMessage(title, text, QSystemTrayIcon.Information, 4000)

    def refresh(self):
        s = self.sumi
        slot = s.slot if s.slot and not s.slot.empty else None
        if not s.connected:
            status = "Tako: not connected"
        elif s.host is None:
            status = "Tako: connected, waiting for the reader"
        else:
            status = f"Tako: this is {s.host_name(s.host)}"
        self.status.setText(status)
        if slot:
            size = f"{slot.text_len} chars" if slot.text_len < 10000 else f"{slot.text_len // 1000}k chars"
            self.slot.setText(f"Clipboard: {size} from {s.host_name(slot.origin)}, {_ago(s.slot_age_s())}")
        else:
            self.slot.setText("Clipboard: empty (Hyper+C to fill)")
        preview = s.slot_preview()
        self.preview.setText(f"“{preview}”" if preview else "")
        self.preview.setVisible(bool(preview))
        self.clear.setEnabled(bool(slot) and s.connected)
        self._refresh_desk()
        self._refresh_awake()
        self._refresh_today()
        me = s.hosts[s.host] if s.host is not None and s.host < len(s.hosts) else None
        kept = bool(me and me.reporting and me.in_session and not me.selected and s.tako_live)
        self.icon.setIcon(_icon(s.connected and s.host is not None, bool(slot), kept))
        self.icon.setToolTip(f"Sumi — {status}")

    def _refresh_desk(self):
        s, d = self.sumi, self.sumi.desk
        ready = bool(d) and s.connected
        if not ready:
            self.desk.setText("Desk: unknown (no word from the reader)")
        elif d.job == proto.JOB_MODE:
            self.desk.setText(f"Desk: switching to {proto.MODES[d.job_mode]}…")
        elif d.job == proto.JOB_RELINK:
            self.desk.setText("Desk: re-linking the central display…")
        elif not d.answering:
            self.desk.setText("Desk: the matrix isn't answering")
        else:
            self.desk.setText(f"Desk: {d.mode_name} mode")
        known = ready and d.out_in[0] and d.out_in[1]
        self.screens.setText(f"Central: {s.input_name(d.out_in[0])} · "
                             f"secondary: {s.input_name(d.out_in[1])}" if known else "")
        self.screens.setVisible(bool(known))
        idle = ready and not d.job
        for i, a in enumerate(self.modes):
            a.setChecked(ready and d.mode == i)
            a.setEnabled(idle)
        self.relink.setEnabled(idle)

    def _refresh_awake(self):
        s = self.sumi
        self.sound.setChecked(s.sound)
        self.sound.setEnabled(bool(s.connected and s.hosts))
        if not (s.connected and s.hosts):
            self.awake.setText("Keep awake: no word from the reader")
            for a in self.host_rows:
                a.setVisible(False)
            return
        kept = sum(1 for h in s.hosts if h.reporting and h.in_session and not h.selected)
        if s.tako_live:
            self.awake.setText(f"Keep awake: Tako active, keeping {kept} computer"
                               f"{'' if kept == 1 else 's'} awake")
        else:
            self.awake.setText("Keep awake: Tako idle, no keepalives (computers lock on their own)")
        named = s.config.get("hosts", {})
        for i, a in enumerate(self.host_rows):
            h = s.hosts[i] if i < len(s.hosts) else None
            show = bool(h) and (h.reporting or str(i + 1) in named)
            a.setVisible(show)
            if not show:
                continue
            a.setText(f"{s.host_name(i)}: {self._host_text(h)}{self._lock_text(i, h)}")
            a.setChecked(h.reporting and h.in_session)
            a.setEnabled(h.reporting and h.mounted and not h.asleep)

    def _host_text(self, h) -> str:
        s = self.sumi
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

    def _lock_text(self, i, h) -> str:
        """ · locks after N min (where from), for computers that are on."""
        if not (h.reporting and h.mounted and not h.asleep and h.lock_s):
            return ""
        mins = f"{h.lock_s // 60} min" if h.lock_s % 60 == 0 else f"{h.lock_s} s"
        if not h.lock_set:
            return f" · locks after {mins} (assumed)"
        if i == self.sumi.host and self.sumi.lock_source:
            return f" · locks after {mins} ({self.sumi.lock_source})"
        return f" · locks after {mins}"

    def _refresh_today(self):
        s = self.sumi
        day = s.today()
        if not day:
            self.today.setText("Today: no pedometer history")
            self.by_host.menuAction().setVisible(False)
            return
        h, m = divmod(day["active_min"], 60)
        self.today.setText(f"Today: {_n(day['keys'], 'key')} · {_n(day['clicks'], 'click')} · "
                           f"{h} h {m:02d} m active")
        self.by_host.clear()
        for host, (keys, clicks) in day["hosts"].items():
            a = self.by_host.addAction(f"{s.host_name(host)}: {_n(keys, 'key')} · {_n(clicks, 'click')}")
            a.setEnabled(False)
        self.by_host.menuAction().setVisible(bool(day["hosts"]))
