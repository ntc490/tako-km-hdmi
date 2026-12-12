# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The tray / menu-bar icon and its menu."""

from PySide6.QtCore import QPointF, Qt
from PySide6.QtGui import QAction, QColor, QIcon, QPainter, QPixmap
from PySide6.QtWidgets import QApplication, QMenu, QSystemTrayIcon

from . import proto


def _icon(connected: bool, has_slot: bool) -> QIcon:
    """An ink drop: grey when Tako isn't reachable, with a dot when the slot holds text."""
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
    p.end()
    return QIcon(pm)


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
        self.icon.setIcon(_icon(s.connected and s.host is not None, bool(slot)))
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
