# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The Sumi window: status and controls, opened by clicking the tray icon.

The same window on every platform. Placement differs:
- Linux (Wayland): apps can't place their own windows, so a Niri window rule
  floats it in the top-right corner under the bar (see the README).
- macOS: it opens right under the menu-bar icon, from the icon's geometry.
A menu instead isn't possible on Wayland: a window-less app has nothing to
anchor a popup menu to.
"""

import sys

import time

from PySide6.QtCore import QEvent, Qt, QTimer
from PySide6.QtGui import QFont
from PySide6.QtGui import QAction, QActionGroup, QGuiApplication
from PySide6.QtWidgets import (QApplication, QCheckBox, QFrame, QGridLayout, QHBoxLayout,
                               QLabel, QMenu, QMessageBox, QPushButton, QToolButton,
                               QVBoxLayout, QWidget)

from . import proto
from . import tray as t

WIDTH = 460
FOCUS_GRACE_MS = 300            # focus away this long hides the window


def _heading(text: str) -> QLabel:
    lab = QLabel(text)
    f = lab.font()
    f.setBold(True)
    lab.setFont(f)
    return lab


def _line() -> QFrame:
    f = QFrame()
    f.setFrameShape(QFrame.HLine)
    f.setFrameShadow(QFrame.Sunken)
    return f


def _muted(lab: QLabel) -> QLabel:
    lab.setStyleSheet("color: palette(placeholder-text);")
    lab.setWordWrap(True)
    return lab


class Popover(QWidget):
    def __init__(self, sumi, icon=None):
        flags = Qt.Window | Qt.FramelessWindowHint
        if sys.platform == "darwin":
            flags |= Qt.Tool | Qt.WindowStaysOnTopHint      # floats like a menu-bar popover
        super().__init__(None, flags)
        self.sumi = sumi
        self.icon = icon                # QSystemTrayIcon: where to open on macOS
        self.setWindowTitle("Sumi")
        self.setFixedWidth(WIDTH)
        self._hidden_at = 0.0           # when focus loss last hid it
        # Focus loss hides the window, but not at once: with Niri's
        # focus-follows-mouse, the pointer crossing the gap between the bar and
        # the window focuses whatever is under the gap for a moment. Entering the
        # window focuses it again, which cancels this.
        self._lost_focus = QTimer(self, singleShot=True, interval=FOCUS_GRACE_MS,
                                  timeout=self._focus_lost)

        root = QVBoxLayout(self)
        root.setContentsMargins(14, 12, 14, 12)
        root.setSpacing(6)

        # Header: who this is.
        head = QHBoxLayout()
        title = _heading("Sumi")
        title.setFont(QFont(title.font().family(), title.font().pointSize() + 2, QFont.Bold))
        self.status = QLabel()
        head.addWidget(title)
        head.addStretch()
        head.addWidget(self.status)
        root.addLayout(head)
        root.addWidget(_line())

        # Desk: one line, with the changes behind a small dropdown (a mode change
        # re-links the monitors for ~5 s: never a single stray click).
        desk = QHBoxLayout()
        self.desk = _heading("")
        self.change = QToolButton(text="Change ▾", popupMode=QToolButton.InstantPopup)
        self.change.setStyleSheet("QToolButton::menu-indicator { image: none; width: 0; }")
        self.change.setToolTip("Change the desk mode (Hyper+H m)")
        self.mode_menu = QMenu(self.change)
        self.mode_actions = []
        # One mode at a time: an exclusive group draws radio marks. "Optional"
        # so none is marked while the desk is unknown.
        group = QActionGroup(self.mode_menu)
        group.setExclusionPolicy(QActionGroup.ExclusionPolicy.ExclusiveOptional)
        for i, label in enumerate(proto.MODE_LABELS):
            a = QAction(f"{label} mode", group, checkable=True)
            a.triggered.connect(lambda _=False, i=i: sumi.apply_mode(i))
            self.mode_menu.addAction(a)
            self.mode_actions.append(a)
        self.mode_menu.addSeparator()
        self.relink = self.mode_menu.addAction("Re-link the central display", sumi.relink)
        self.change.setMenu(self.mode_menu)
        desk.addWidget(self.desk, 1)
        desk.addWidget(self.change)
        root.addLayout(desk)
        self.screens = _muted(QLabel())
        root.addWidget(self.screens)
        root.addWidget(_line())

        # Keep awake: one row per computer, with its checkbox.
        self.awake = _heading("")
        self.awake.setWordWrap(True)
        root.addWidget(self.awake)
        grid = QGridLayout()
        grid.setColumnStretch(2, 1)
        grid.setHorizontalSpacing(8)
        self.host_widgets = []
        for i in range(4):
            box = QCheckBox()
            box.setToolTip("Keep this computer awake while you work on another (Hyper+H w)")
            box.clicked.connect(lambda on, i=i: sumi.set_awake(i, on))
            name = QLabel()
            state = _muted(QLabel())
            grid.addWidget(box, i, 0, Qt.AlignTop)
            grid.addWidget(name, i, 1, Qt.AlignTop)
            grid.addWidget(state, i, 2)
            self.host_widgets.append((box, name, state))
        root.addLayout(grid)
        root.addWidget(_line())

        # Clipboard.
        clip = QHBoxLayout()
        self.slot = QLabel()
        self.slot.setWordWrap(True)
        self.clear = QPushButton("Clear")
        self.clear.clicked.connect(sumi.clear_slot)
        clip.addWidget(self.slot, 1)
        clip.addWidget(self.clear)
        root.addLayout(clip)
        self.preview = _muted(QLabel())
        root.addWidget(self.preview)
        root.addWidget(_line())

        # Today (pedometer).
        self.today = QLabel()
        root.addWidget(self.today)
        self.today_hosts = _muted(QLabel())
        root.addWidget(self.today_hosts)
        root.addWidget(_line())

        # Footer.
        foot = QHBoxLayout()
        self.sound = QCheckBox("Sound on Tako")
        self.sound.clicked.connect(sumi.set_sound)
        quit_ = QPushButton("Quit Sumi")
        quit_.clicked.connect(QApplication.quit)
        # Firmware: send a Pico to its bootloader for flashing, behind a dropdown
        # and a confirmation (it takes that Pico, or every keyboard, offline).
        self.firmware = QToolButton(text="Firmware ▾", popupMode=QToolButton.InstantPopup)
        self.firmware.setStyleSheet("QToolButton::menu-indicator { image: none; width: 0; }")
        self.firmware.setToolTip("Reboot a Tako Pico into its bootloader, to flash new firmware")
        self.fw_menu = QMenu(self.firmware)
        self.fw_menu.aboutToShow.connect(self._fill_firmware)
        self.firmware.setMenu(self.fw_menu)
        foot.addWidget(self.sound)
        foot.addStretch()
        foot.addWidget(self.firmware)
        foot.addWidget(quit_)
        root.addLayout(foot)

        self._tick = QTimer(self, interval=1000, timeout=self.refresh)   # ages, while shown
        sumi.changed.connect(self._changed)
        self.refresh()

    # ---- showing and hiding --------------------------------------------------------
    def toggle(self) -> None:
        # Clicking the tray icon while this is open first takes focus away (which
        # hides it), then activates: don't let that click reopen it.
        if self.isVisible() or time.monotonic() - self._hidden_at < 0.4:
            self._lost_focus.stop()
            self.hide()
            return
        self.refresh()
        self._place()
        self.show()
        self.raise_()
        self.activateWindow()

    def _place(self):
        """macOS: right under the menu-bar icon, kept on screen. (On Wayland the
        compositor places windows; the Niri rule does it.)"""
        if sys.platform != "darwin" or not self.icon:
            return
        g = self.icon.geometry()
        if not g.isValid():
            return
        self.adjustSize()
        screen = QGuiApplication.screenAt(g.center()) or QGuiApplication.primaryScreen()
        area = screen.availableGeometry()
        x = min(max(g.center().x() - self.width() // 2, area.left() + 8), area.right() - self.width() - 8)
        self.move(x, g.bottom() + 6)

    def showEvent(self, e):
        self._tick.start()
        super().showEvent(e)

    def hideEvent(self, e):
        self._tick.stop()
        super().hideEvent(e)

    def event(self, e):
        if e.type() == QEvent.WindowDeactivate and self.isVisible():
            self._lost_focus.start()
        elif e.type() == QEvent.WindowActivate:
            self._lost_focus.stop()
        return super().event(e)

    def _focus_lost(self):
        # Focus moving to our own dropdown isn't "clicked elsewhere".
        if self.isVisible() and not self.isActiveWindow() and not QApplication.activePopupWidget():
            self._hidden_at = time.monotonic()
            self.hide()

    def keyPressEvent(self, e):
        if e.key() == Qt.Key_Escape:
            self.hide()
        else:
            super().keyPressEvent(e)

    def _changed(self):
        if self.isVisible():
            self.refresh()

    # ---- firmware -----------------------------------------------------------------
    def _fill_firmware(self):
        s = self.sumi
        self.fw_menu.clear()
        self.fw_menu.addAction("Reader: bootloader…", lambda: self._bootloader(proto.BOOT_READER))
        self.fw_menu.addSeparator()
        for i in range(s.n_hosts):
            here = "  (this one)" if i == s.host else ""
            self.fw_menu.addAction(f"Emulator {i + 1}, {s.host_name(i)}{here}: bootloader…",
                                   lambda i=i: self._bootloader(i))

    def _bootloader(self, target: int):
        s = self.sumi
        if target == proto.BOOT_READER:
            text = ("Reboot the reader into its bootloader?\n\n"
                    "The keyboard and mouse stop working on every computer until it's "
                    "flashed. Then unplug its power, plug in a computer instead, and copy "
                    "reader.uf2 onto the RPI-RP2 drive.")
        else:
            text = (f"Reboot emulator {target + 1} ({s.host_name(target)}) into its bootloader?\n\n"
                    f"{s.host_name(target)} loses Tako's keyboard and mouse until it's flashed. "
                    "Its RPI-RP2 drive appears on that computer: copy emulator.uf2 onto it.")
        box = QMessageBox(QMessageBox.Warning, "Sumi: firmware", text,
                          QMessageBox.Ok | QMessageBox.Cancel)
        box.button(QMessageBox.Ok).setText("Reboot")
        box.setDefaultButton(QMessageBox.Cancel)
        if box.exec() == QMessageBox.Ok:
            s.bootloader(target)

    # ---- contents -----------------------------------------------------------------
    def refresh(self):
        s = self.sumi
        self.status.setText(t.status_text(s))

        d = s.desk
        ready = bool(d) and s.connected
        self.desk.setText(t.desk_text(s))
        screens = t.screens_text(s)
        self.screens.setText(screens)
        self.screens.setVisible(bool(screens))
        for i, a in enumerate(self.mode_actions):
            a.setChecked(ready and d.mode == i)
        self.change.setEnabled(ready and not d.job)

        self.awake.setText(t.awake_text(s))
        rows = dict(t.host_rows(s))
        for i, (box, name, state) in enumerate(self.host_widgets):
            h = rows.get(i)
            for w in (box, name, state):
                w.setVisible(h is not None)
            if h is None:
                continue
            name.setText(s.host_name(i) + ("  (this one)" if i == s.host else ""))
            f = name.font()
            f.setBold(h.selected)           # the computer with the keyboard
            name.setFont(f)
            state.setText(t.host_text(s, h) + t.lock_text(s, i, h))
            box.setChecked(h.reporting and h.in_session)
            box.setEnabled(h.reporting and h.mounted and not h.asleep)

        slot = s.slot if s.slot and not s.slot.empty else None
        self.slot.setText(t.slot_text(s))
        self.clear.setEnabled(bool(slot) and s.connected)
        preview = s.slot_preview()
        self.preview.setText(f"“{preview}”" if preview else "")
        self.preview.setVisible(bool(preview))

        day = s.today()
        self.today.setText(t.today_text(day))
        lines = [t.today_host_text(s, h, k, c) for h, (k, c) in (day["hosts"].items() if day else [])]
        self.today_hosts.setText("\n".join(lines))
        self.today_hosts.setVisible(bool(lines))

        self.firmware.setVisible(s.can_bootload())
        self.sound.setChecked(s.sound)
        self.sound.setEnabled(bool(s.connected and s.hosts))
        self.adjustSize()
