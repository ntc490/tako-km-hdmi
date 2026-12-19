# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The tray's view of the daemon: what tray.py and popover.py call "sumi".

Same attributes and methods as the core (core.py), filled from the state the
daemon pushes over its socket, and actions sent back as commands. Reconnects
when the daemon restarts; until then, `daemon_up` is False.
"""

import json
import logging
import time

from PySide6.QtCore import QObject, QTimer, Signal
from PySide6.QtNetwork import QLocalSocket

from . import ipc, proto
from .core import StatusMixin

log = logging.getLogger(__name__)

RETRY_MS = 2000


class RemoteSumi(StatusMixin, QObject):
    changed = Signal()
    notify = Signal(str, str)

    def __init__(self, config, path=None):
        super().__init__()
        self.config = config
        self.path = str(path or ipc.socket_path())
        self.daemon_up = False
        self._apply({})
        self._id = 0
        self._buf = b""
        self.sock = QLocalSocket(self)
        self.sock.connected.connect(self._on_connected)
        self.sock.disconnected.connect(self._on_disconnected)
        self.sock.readyRead.connect(self._on_ready)
        self.sock.errorOccurred.connect(lambda *_: self._on_disconnected())
        self._retry = QTimer(self, singleShot=True, interval=RETRY_MS, timeout=self.connect_daemon)

    def connect_daemon(self) -> None:
        if self.sock.state() == QLocalSocket.UnconnectedState:
            self.sock.connectToServer(self.path)

    # ---- the socket ---------------------------------------------------------------
    def _on_connected(self) -> None:
        log.info("connected to the Sumi daemon")
        self.daemon_up = True
        self._send("hello", subscribe=True, notify=True)

    def _on_disconnected(self) -> None:
        if self.daemon_up:
            log.info("lost the Sumi daemon; retrying")
        was = self.daemon_up
        self.daemon_up = False
        self._buf = b""
        self._apply({})
        if was:
            self.changed.emit()
        if self.sock.state() != QLocalSocket.UnconnectedState:
            self.sock.abort()
        if not self._retry.isActive():
            self._retry.start()

    def _on_ready(self) -> None:
        self._buf += bytes(self.sock.readAll())
        while b"\n" in self._buf:
            line, self._buf = self._buf.split(b"\n", 1)
            try:
                msg = json.loads(line)
            except ValueError:
                continue
            if "state" in msg:
                self._apply(msg["state"])
                self.changed.emit()
            if msg.get("event") == "notify":
                self.notify.emit(msg.get("title", ""), msg.get("text", ""))
            elif msg.get("ok") is False:
                self.notify.emit("Sumi", msg.get("error", "refused"))

    def _send(self, cmd: str, **args) -> None:
        if not self.daemon_up:
            self.notify.emit("Sumi", "The Sumi daemon isn't running")
            return
        self._id += 1
        self.sock.write((json.dumps({"id": self._id, "cmd": cmd, **args}) + "\n").encode())
        self.sock.flush()

    def _apply(self, st: dict) -> None:
        """Take a snapshot from the daemon (Core.snapshot()); {} = nothing known."""
        now = time.monotonic()
        raw = lambda k: bytes.fromhex(st[k]) if st.get(k) else None
        self.connected = bool(st.get("connected"))
        self.host = st.get("host")
        self.tako_version = st.get("tako_version")
        self.n_hosts = st.get("n_hosts") or 0
        desk = raw("desk")
        self.desk = proto.Desk.parse(desk) if desk else None
        hosts = raw("hosts")
        if hosts:
            self.tako_live, self.hosts, self.sound = proto.parse_hosts(hosts)
        else:
            self.tako_live, self.hosts, self.sound = False, [], True
        self.hosts_rx = now - st.get("hosts_age", 0.0)
        slot = raw("slot")
        self.slot = proto.SlotInfo.parse(slot) if slot else None
        self.slot_rx = now - st.get("slot_age", 0.0)
        self._preview = st.get("slot_preview")
        today = st.get("today")
        if today:
            today = dict(today, hosts={int(k): tuple(v) for k, v in today["hosts"].items()})
        self._today = today
        self.lock_s, self.lock_source = st.get("lock_s"), st.get("lock_source")

    # ---- what tray.py / popover.py call ----------------------------------------------
    def slot_preview(self) -> str | None:
        return self._preview

    def today(self) -> dict | None:
        return self._today

    def clear_slot(self) -> None:
        self._send("clear_slot")

    def apply_mode(self, mode: int) -> None:
        self._send("apply_mode", mode=mode)

    def relink(self) -> None:
        self._send("relink")

    def set_awake(self, host: int, on: bool) -> None:
        self._send("set_awake", host=host, on=on)

    def set_sound(self, on: bool) -> None:
        self._send("set_sound", on=on)

    def bootloader(self, target: int) -> None:
        self._send("bootloader", target=target)

    def poll_stats(self) -> None:
        self._send("poll_stats")
