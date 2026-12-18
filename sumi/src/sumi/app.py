# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The clipboard flows, driven by messages from Tako.

Hyper+C (reader -> CLIP_REQUEST): read the clipboard, compress, upload to the
reader's desk slot. Hyper+V (reader -> PASTE_REQUEST): download the slot unless
it's already cached, set the clipboard, then ask the reader to type the paste
chord (INJECT). The reader accepts INJECT only within 5 s of its request.
"""

import logging
import random
import time
import zlib

from PySide6.QtCore import QObject, QTimer, Signal

from . import clipboard, locktime, paste, pedometer, proto
from .config import host_name

log = logging.getLogger(__name__)

FETCH_TIMEOUT_MS = 4000      # under the reader's 5 s paste window
UPLOAD_TIMEOUT_MS = 8000     # 64 KB at ~28 KB/s, plus margin
SET_SETTLE_MS = 60           # let the clipboard owner settle before the chord lands


class Sumi(QObject):
    changed = Signal()                  # status worth redrawing
    notify = Signal(str, str)           # title, text

    def __init__(self, link, config):
        super().__init__()
        self.link = link
        self.config = config
        self.connected = False
        self.host = None                # this computer's host index, from HELLO_ACK
        self.tako_version = None        # the reader's protocol version, from HELLO_ACK
        self.n_hosts = 0                # emulator positions, from HELLO_ACK
        self._boot_target = None        # the Pico the last BOOTLOADER asked for
        self._warned_version = None     # protocol mismatch already reported
        self.slot = None                # proto.SlotInfo
        self.slot_rx = 0.0              # monotonic time the slot info arrived
        self.cache = {}                 # slot id -> text this app uploaded or downloaded
        self._upload = None             # (id, text)
        self._fetch = None              # {"id", "buf", "got", "info"}
        self._fetch_timer = QTimer(self, singleShot=True, timeout=self._fetch_timeout)
        self._upload_timer = QTimer(self, singleShot=True, timeout=self._upload_timeout)
        self.desk = None                # proto.Desk, from the reader
        self.tako_live = False          # keep-awake status, from the reader
        self.hosts = []                 # proto.HostStatus per host
        self.hosts_rx = 0.0             # monotonic time it arrived
        self.sound = True               # the reader's sound feedback
        self.lock_s, self.lock_source = locktime.detect(config)   # None: Tako's default
        self._lock_sent = 0.0
        if self.lock_s:
            log.info("this computer locks after %d s idle (%s)", self.lock_s, self.lock_source)
        try:
            self.pedometer = pedometer.Pedometer()
        except Exception:               # a broken database must not stop Sumi
            log.exception("pedometer history unavailable")
            self.pedometer = None
        self._stats_timer = QTimer(self, interval=60_000, timeout=self.poll_stats)
        self._stats_timer.start()
        self._lock_timer = QTimer(self, interval=300_000, timeout=self._redetect_lock)
        self._lock_timer.start()        # settings can change while Sumi runs
        self._desk_request = False      # this app asked for the running change
        link.message.connect(self.on_message)
        link.connected.connect(self.on_connected)

    # ---- status for the UI --------------------------------------------------
    def host_name(self, index: int | None) -> str:
        if index is None:
            return "?"
        return host_name(self.config, index)

    def slot_age_s(self) -> int:
        return self.slot.age_s + int(time.monotonic() - self.slot_rx) if self.slot else 0

    def slot_preview(self) -> str | None:
        text = self.cache.get(self.slot.id) if self.slot and not self.slot.empty else None
        if text is None:
            return None
        line = text.strip().splitlines()[0] if text.strip() else ""
        return line[:60] + ("…" if len(line) > 60 else "")

    def clear_slot(self) -> None:
        self.link.send(proto.encode(proto.CLIP_CLEAR))

    # ---- desk modes ---------------------------------------------------------
    def input_name(self, inp: int) -> str:
        """What's on a matrix input: host N is on input N."""
        if inp == 0:
            return "?"
        if inp == proto.SPARE_INPUT:
            return "spare input (blank)"
        return self.host_name(inp - 1)

    def apply_mode(self, mode: int) -> None:
        log.info("asking for %s mode", proto.MODES[mode])
        self._desk_request = True
        self.link.send(proto.apply_mode(mode))

    def relink(self) -> None:
        log.info("asking for a relink of the central display")
        self._desk_request = True
        self.link.send(proto.encode(proto.RELINK))

    # ---- firmware -----------------------------------------------------------------
    def can_bootload(self) -> bool:
        """The reader understands BOOTLOADER (protocol 7 and later)."""
        return self.connected and (self.tako_version or 0) >= 7

    def bootloader(self, target: int) -> None:
        """Send the reader (proto.BOOT_READER) or emulator `target` to its bootloader."""
        log.info("asking for %s to go into its bootloader", self.pico_name(target))
        self._boot_target = target
        self.link.send(proto.bootloader(target))

    def pico_name(self, target: int) -> str:
        if target == proto.BOOT_READER:
            return "the reader"
        return f"emulator {target + 1} ({self.host_name(target)})"

    # ---- keep-awake status ----------------------------------------------------
    def host_age(self, seconds: int | None) -> int | None:
        """A seconds-since value from HOSTS, aged to now."""
        return None if seconds is None else seconds + int(time.monotonic() - self.hosts_rx)

    def host_leave_in(self, h: proto.HostStatus) -> int:
        return max(0, h.leave_in_s - int(time.monotonic() - self.hosts_rx))

    def set_awake(self, host: int, on: bool) -> None:
        log.info("keep %s awake: %s", self.host_name(host), "on" if on else "off")
        self.link.send(proto.set_awake(host, on))

    # ---- pedometer -------------------------------------------------------------
    def poll_stats(self) -> None:
        if self.connected and self.host is not None and self.pedometer:
            self.link.send(proto.encode(proto.GET_STATS))

    def today(self) -> dict | None:
        return self.pedometer.day() if self.pedometer else None

    def _on_stats(self, m):
        if self.pedometer and self.pedometer.on_stats(m.payload):
            self.link.send(proto.encode(proto.GET_HISTORY,
                                        self.pedometer.history_from().to_bytes(4, "little")))

    def _on_history(self, m):
        if not self.pedometer:
            return
        self.pedometer.on_history(m.payload)
        if len(m.payload) > 4 and m.payload[4] & proto.HIST_DONE:
            self.changed.emit()

    def set_sound(self, on: bool) -> None:
        self.link.send(proto.encode(proto.SET_SOUND, bytes([int(on)])))

    def _redetect_lock(self):
        lock_s, source = locktime.detect(self.config)
        if lock_s != self.lock_s:
            log.info("lock time now %s s (%s)", lock_s, source or "Tako's default")
            self.lock_s, self.lock_source, self._lock_sent = lock_s, source, 0.0

    def _sync_lock_time(self):
        """Tell this computer's emulator its lock time whenever it reports a
        different one (emulators forget it on a power cycle)."""
        me = self.hosts[self.host] if self.host is not None and self.host < len(self.hosts) else None
        if not (self.lock_s and me and me.reporting):
            return
        want = max(proto.LOCK_MIN_S, min(proto.LOCK_MAX_S, self.lock_s))
        if me.lock_set and me.lock_s == want:
            return
        if time.monotonic() - self._lock_sent < 10:      # give the last one time to land
            return
        self._lock_sent = time.monotonic()
        log.info("sending lock time %d s to Tako", want)
        self.link.send(proto.set_lock_time(want))

    def _on_hosts(self, m):
        live, hosts, sound = proto.parse_hosts(m.payload)
        self.tako_live, self.hosts, self.hosts_rx, self.sound = live, hosts, time.monotonic(), sound
        self._sync_lock_time()
        self.changed.emit()

    def _on_desk(self, m):
        new = proto.Desk.parse(m.payload)
        old, self.desk = self.desk, new
        if old and old.job and not new.job:                 # a change just finished
            what = proto.MODES[old.job_mode] + " mode" if old.job == proto.JOB_MODE else "relink"
            if new.last == proto.LAST_ERROR:
                why = "" if new.answering else ": the matrix isn't answering"
                self.notify.emit("Desk", f"{what.capitalize()} failed{why}")
            elif self._desk_request:
                log.info("%s done: desk is in %s mode", what, new.mode_name)
            self._desk_request = False
        if new != old:
            self.changed.emit()

    # ---- link events --------------------------------------------------------
    def on_connected(self, up: bool) -> None:
        self.connected = up
        if not up:
            self._warned_version = None     # a new connection may be new firmware: warn again
            self.host = None
            self.tako_version = None
            self.desk = None
            self.hosts = []
            self._fetch = self._upload = None
        self.changed.emit()

    def on_message(self, m: proto.Message) -> None:
        handler = {
            proto.HELLO_ACK: self._on_hello_ack,
            proto.SLOT: self._on_slot,
            proto.CLIP_REQUEST: self._on_clip_request,
            proto.PASTE_REQUEST: self._on_paste_request,
            proto.SLOT_DATA: self._on_slot_data,
            proto.RESULT: self._on_result,
            proto.DESK: self._on_desk,
            proto.HOSTS: self._on_hosts,
            proto.STATS: self._on_stats,
            proto.HISTORY: self._on_history,
        }.get(m.type)
        if handler:
            handler(m)

    def _on_hello_ack(self, m):
        if len(m.payload) < 3:
            return
        version, host = m.payload[0], m.payload[1]
        if version != self.tako_version or m.payload[2] != self.n_hosts:
            self.tako_version, self.n_hosts = version, m.payload[2]
            self.changed.emit()
        # HELLO_ACK answers every heartbeat (2 s): say it once per connection.
        if version != proto.PROTO_VERSION and version != self._warned_version:
            self._warned_version = version
            log.warning("Tako speaks protocol %d, this app %d", version, proto.PROTO_VERSION)
            self.notify.emit("Sumi", f"Tako speaks protocol {version}, this app {proto.PROTO_VERSION}: "
                             "update one of them")
        if host != self.host:
            self.host = host
            log.info("this computer is %s", self.host_name(host))
            self.poll_stats()               # catch up on the pedometer right away
            self.changed.emit()

    def _on_slot(self, m):
        new = proto.SlotInfo.parse(m.payload)
        old_id = self.slot.id if self.slot and not self.slot.empty else None
        self.slot, self.slot_rx = new, time.monotonic()
        if new.empty:
            self.cache.clear()
        else:
            self.cache = {k: v for k, v in self.cache.items() if k == new.id}
        if (None if new.empty else new.id) != old_id:
            self.changed.emit()

    # ---- Hyper+C ------------------------------------------------------------
    def _on_clip_request(self, m):
        try:
            text = clipboard.get_text()
        except clipboard.ClipboardError as e:
            self.notify.emit("Not copied", str(e).capitalize())
            return
        except (OSError, Exception) as e:      # wl-paste missing, timeouts
            log.exception("reading the clipboard")
            self.notify.emit("Not copied", f"Couldn't read the clipboard: {e}")
            return
        fmt, data = proto.pack_text(text)
        if len(data) > proto.SLOT_MAX:
            self.notify.emit("Not copied", f"Too big for Tako: {len(data) // 1024} KB compressed, "
                             f"limit {proto.SLOT_MAX // 1024} KB")
            return
        id_ = random.getrandbits(32) or 1
        self._upload = (id_, text)
        self.link.send(proto.clip_begin(id_, data, zlib.crc32(data), len(text), fmt))
        self.link.send_many(proto.clip_chunks(data))
        self._upload_timer.start(UPLOAD_TIMEOUT_MS)
        log.info("uploading %d chars (%d bytes, %s)", len(text), len(data),
                 "typeable ASCII" if fmt == proto.TEXT_ASCII else "compressed")

    def _upload_timeout(self):
        if self._upload:
            self._upload = None
            self.notify.emit("Not copied", "Tako didn't confirm the upload")

    def _on_result(self, m):
        if len(m.payload) < 2:
            return
        req, code = m.payload[0], m.payload[1]
        if req == proto.CLIP_BEGIN and self._upload:
            id_, text = self._upload
            self._upload = None
            self._upload_timer.stop()
            if code == proto.OK:
                self.cache = {id_: text}
                log.info("upload confirmed")
            else:
                self.notify.emit("Not copied", f"Tako: {proto.RESULT_TEXT.get(code, code)}")
        elif req == proto.CLIP_FETCH and self._fetch:
            self._fetch = None
            self._fetch_timer.stop()
            self.notify.emit("Not pasted", f"Tako: {proto.RESULT_TEXT.get(code, code)}")
        elif req in (proto.APPLY_MODE, proto.RELINK) and code != proto.OK:
            self._desk_request = False
            self.notify.emit("Desk", f"Not changed: {proto.RESULT_TEXT.get(code, code)}")
        elif req == proto.BOOTLOADER:
            target = self._boot_target
            if code != proto.OK:
                self.notify.emit("Firmware", "Tako refused: another reboot is already pending")
            elif target == proto.BOOT_READER:
                self.notify.emit("Firmware", "The reader is in its bootloader. Plug a computer into "
                                 "its power port and copy reader.uf2 onto the RPI-RP2 drive.")
            elif target is not None:
                where = "here" if target == self.host else f"on {self.host_name(target)}"
                self.notify.emit("Firmware", f"Emulator {target + 1} is in its bootloader: its "
                                 f"RPI-RP2 drive appears {where}. Copy emulator.uf2 onto it.")
        elif req == proto.INJECT and code != proto.OK:
            self.notify.emit("Not pasted", "Tako refused the paste keystroke")

    # ---- Hyper+V ------------------------------------------------------------
    def _on_paste_request(self, m):
        id_ = int.from_bytes(m.payload[:4], "little") if len(m.payload) >= 4 else 0
        if id_ == 0:
            self.notify.emit("Nothing to paste", "Tako's clipboard is empty: Hyper+C to fill it")
            return
        if id_ in self.cache:
            self._deliver(self.cache[id_])
            return
        if self._fetch and self._fetch["id"] == id_:         # Hyper held, V tapped again
            self._fetch["pastes"] += 1
            return
        info = self.slot if self.slot and self.slot.id == id_ else None
        if info is None:
            self.notify.emit("Not pasted", "Tako's clipboard changed; try again")
            return
        self._fetch = {"id": id_, "buf": bytearray(info.size), "got": 0, "info": info, "pastes": 1}
        self.link.send(proto.clip_fetch(id_))
        self._fetch_timer.start(FETCH_TIMEOUT_MS)

    def _on_slot_data(self, m):
        f = self._fetch
        if not f or len(m.payload) < 4:
            return
        off = int.from_bytes(m.payload[:4], "little")
        chunk = m.payload[4:]
        if off != f["got"] or off + len(chunk) > len(f["buf"]):
            self._fetch = None
            self._fetch_timer.stop()
            self.notify.emit("Not pasted", "Download from Tako broke off; try again")
            return
        f["buf"][off:off + len(chunk)] = chunk
        f["got"] += len(chunk)
        if f["got"] < len(f["buf"]):
            return
        self._fetch = None
        self._fetch_timer.stop()
        data = bytes(f["buf"])
        if zlib.crc32(data) != f["info"].crc32:
            self.notify.emit("Not pasted", "Download from Tako was corrupted; try again")
            return
        try:
            text = proto.unpack_text(f["info"].format, data)
        except (zlib.error, UnicodeDecodeError, ValueError):
            self.notify.emit("Not pasted", "Tako's clipboard isn't valid text")
            return
        self.cache = {f["id"]: text}
        self._deliver(text, f["pastes"])

    def _fetch_timeout(self):
        if self._fetch:
            self._fetch = None
            self.notify.emit("Not pasted", "Download from Tako timed out")

    def _deliver(self, text: str, times: int = 1) -> None:
        try:
            clipboard.set_text(text)
        except Exception as e:
            log.exception("setting the clipboard")
            self.notify.emit("Not pasted", f"Couldn't set the clipboard: {e}")
            return
        mods, key = paste.chord(self.config.get("paste", {}))
        QTimer.singleShot(SET_SETTLE_MS, lambda: self.link.send_many([proto.inject(mods, key)] * times))
        log.info("pasting %d chars%s", len(text), f" x{times}" if times > 1 else "")
        self.changed.emit()
