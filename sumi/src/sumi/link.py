# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The USB link to this computer's Tako emulator (its vendor HID interface).

A worker thread owns the device: it finds and opens it, reconnects when it
goes away, and reads. While connected, a writer thread sends queued reports
the moment they're queued (no waiting for a read to time out), paced: the
emulator relays them onto a 1 Mbaud return line, so they mustn't arrive faster
than one per ~1 ms; 2 ms keeps a margin (~28 KB/s of upload). It also sends
the HELLO heartbeat every 2 s.

No Qt: `message` and `connected` fire on the link's own thread. The daemon
passes them to its event loop (daemon.py).
"""

import collections
import logging
import sys
import threading
import time

from . import proto
from .core import Signal

# Linux: hidapi's hidraw backend. The default `hid` module there is the libusb
# backend, which detaches the kernel driver: the emulator's keyboard would vanish.
if sys.platform.startswith("linux"):
    import hidraw as hid
else:
    import hid

log = logging.getLogger(__name__)

VID, PID = 0xCAFE, 0x7A10
USAGE_PAGE = 0xFF00
HEARTBEAT_S = 2.0
SEND_GAP_S = 0.002
RETRY_S = 2.0


def os_code() -> str:
    return {"darwin": "M", "win32": "W"}.get(sys.platform, "L")


def find_path():
    for d in hid.enumerate(VID, PID):
        if d.get("usage_page") == USAGE_PAGE:
            return d["path"]
    return None


class HidLink(threading.Thread):
    """Emits `message` (proto.Message) for every report from Tako and
    `connected` (bool) on changes, from its own thread."""

    def __init__(self):
        super().__init__(name="sumi-link", daemon=True)
        self.message = Signal()
        self.connected = Signal()
        self._out = collections.deque()
        self._cv = threading.Condition()
        self._stop = threading.Event()

    def send(self, report: bytes) -> None:
        self.send_many([report])

    def send_many(self, reports) -> None:
        with self._cv:
            self._out.extend(reports)
            self._cv.notify()

    def stop(self) -> None:
        self._stop.set()
        with self._cv:
            self._cv.notify()
        if self.is_alive():
            self.join(2)

    def run(self) -> None:
        last_error = None
        while not self._stop.is_set():
            path = find_path()
            if path is None:
                if last_error != "absent":
                    log.info("Tako vendor interface not found; waiting")
                    last_error = "absent"
                self._stop.wait(RETRY_S)
                continue
            dev = hid.device()
            try:
                dev.open_path(path)
            except OSError as e:
                if last_error != str(e):
                    log.warning("can't open %r: %s (udev rule installed?)", path, e)
                    last_error = str(e)
                self._stop.wait(RETRY_S)
                continue
            last_error = None
            log.info("connected to %r", path)
            try:
                self._serve(dev)
            except OSError as e:
                log.info("link lost: %s", e)
            finally:
                try:
                    dev.close()
                except OSError:
                    pass
                with self._cv:
                    self._out.clear()
                self.connected.emit(False)

    def _serve(self, dev) -> None:
        done = threading.Event()             # set when either side fails
        writer = threading.Thread(target=self._writer, args=(dev, done), daemon=True)
        writer.start()
        self.connected.emit(True)
        try:
            while not self._stop.is_set() and not done.is_set():
                data = dev.read(proto.REPORT_LEN, 100)
                if data:
                    msg = proto.decode(bytes(data))
                    if msg:
                        self.message.emit(msg)
        finally:
            done.set()
            with self._cv:
                self._cv.notify()
            writer.join(1)

    def _writer(self, dev, done) -> None:
        next_hello = 0.0
        last_send = 0.0
        try:
            while not self._stop.is_set() and not done.is_set():
                now = time.monotonic()
                if now >= next_hello:
                    report, next_hello = proto.hello(os_code()), now + HEARTBEAT_S
                else:
                    with self._cv:
                        if not self._out:
                            self._cv.wait(next_hello - now)
                            continue
                        report = self._out.popleft()
                gap = SEND_GAP_S - (time.monotonic() - last_send)
                if gap > 0:
                    time.sleep(gap)
                # hidapi wants a leading report ID; 0 = the device uses none.
                if dev.write(b"\0" + report) < 0:
                    raise OSError(f"write failed: {dev.error()}")
                last_send = time.monotonic()
        except OSError as e:
            log.info("link write failed: %s", e)
        finally:
            done.set()
