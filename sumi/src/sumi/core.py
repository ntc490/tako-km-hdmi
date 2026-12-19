# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Sumi's core: the link's logic, without Qt. The daemon runs it (daemon.py).

The clipboard flows, driven by messages from Tako:

Hyper+C (reader -> CLIP_REQUEST): read the clipboard, compress, upload to the
reader's desk slot. Hyper+V (reader -> PASTE_REQUEST): download the slot unless
it's already cached, set the clipboard, then ask the reader to type the paste
chord (INJECT). The reader accepts INJECT only within 5 s of its request.
"""

import logging
import random
import time
import zlib

from . import clipboard, locktime, paste, pedometer, proto
from .config import host_name

log = logging.getLogger(__name__)

FETCH_TIMEOUT_MS = 4000      # under the reader's 5 s paste window
UPLOAD_TIMEOUT_MS = 8000     # 64 KB at ~28 KB/s, plus margin
SET_SETTLE_MS = 60           # let the clipboard owner settle before the chord lands


class Signal:
    """Qt's signal, minus Qt: connect() callables, emit() calls them in order."""

    def __init__(self):
        self._slots = []

    def connect(self, fn) -> None:
        self._slots.append(fn)

    def disconnect(self, fn) -> None:
        self._slots.remove(fn)

    def emit(self, *args) -> None:
        for fn in list(self._slots):
            fn(*args)


class Timer:
    """A single-shot or repeating timer on an asyncio loop (QTimer's role)."""

    def __init__(self, loop, ms: int, fn, repeat: bool = False):
        self.loop, self.ms, self.fn, self.repeat = loop, ms, fn, repeat
        self._handle = None

    def start(self, ms: int | None = None) -> None:
        self.stop()
        if ms is not None:
            self.ms = ms
        self._handle = self.loop.call_later(self.ms / 1000, self._fire)

    def stop(self) -> None:
        if self._handle:
            self._handle.cancel()
            self._handle = None

    def _fire(self) -> None:
        self._handle = None
        if self.repeat:
            self.start()
        self.fn()


class StatusMixin:
    """Status helpers shared by the core and the tray's stand-in for it
    (remote.py). Needs: config, connected, host, tako_version, slot, slot_rx,
    hosts_rx."""

    def host_name(self, index: int | None) -> str:
        if index is None:
            return "?"
        return host_name(self.config, index)

    def slot_age_s(self) -> int:
        return self.slot.age_s + int(time.monotonic() - self.slot_rx) if self.slot else 0

    def input_name(self, inp: int) -> str:
        """What's on a matrix input: host N is on input N."""
        if inp == 0:
            return "?"
        if inp == proto.SPARE_INPUT:
            return "spare input (blank)"
        return self.host_name(inp - 1)

    def can_bootload(self) -> bool:
        """The reader speaks our protocol (BOOTLOADER is in DP's core)."""
        return self.connected and self.tako_version == proto.PROTO_VERSION

    def pico_name(self, target: int) -> str:
        if target == proto.BOOT_READER:
            return "the reader"
        return f"emulator {target + 1} ({self.host_name(target)})"

    def host_age(self, seconds: int | None) -> int | None:
        """A seconds-since value from HOSTS, aged to now."""
        return None if seconds is None else seconds + int(time.monotonic() - self.hosts_rx)

    def host_leave_in(self, h: proto.HostStatus) -> int:
        return max(0, h.leave_in_s - int(time.monotonic() - self.hosts_rx))


class Core(StatusMixin):
    def __init__(self, link, config, loop):
        self.changed = Signal()         # status worth redrawing
        self.notify = Signal()          # (title, text)
        self.link = link
        self.config = config
        self.loop = loop
        self.connected = False
        self.host = None                # this computer's host index, from WHOAMI
        self.tako_version = None        # the reader's DP version, from HELLO
        self.hello = None               # proto.Hello: firmware version and features
        self.n_hosts = 0                # emulator positions, from WHOAMI
        self._boot_target = None        # the Pico the last BOOTLOADER asked for
        self._warned_version = None     # protocol mismatch already reported
        self.slot = None                # proto.SlotInfo
        self.slot_rx = 0.0              # monotonic time the slot info arrived
        self.cache = {}                 # slot id -> text this app uploaded or downloaded
        self._upload = None             # (id, text)
        self._fetch = None              # {"id", "buf", "got", "info"}
        self._fetch_timer = Timer(loop, FETCH_TIMEOUT_MS, self._fetch_timeout)
        self._upload_timer = Timer(loop, UPLOAD_TIMEOUT_MS, self._upload_timeout)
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
        self._stats_timer = Timer(loop, 60_000, self.poll_stats, repeat=True)
        self._stats_timer.start()
        self._lock_timer = Timer(loop, 300_000, self._redetect_lock, repeat=True)
        self._lock_timer.start()        # settings can change while Sumi runs
        self._desk_request = False      # this app asked for the running change
        self._raw = {}                  # message type -> last payload (for snapshot())
        self._pending = {}              # seq -> request() in flight
        link.message.connect(self.on_message)
        link.connected.connect(self.on_connected)

    # ---- status for the UI --------------------------------------------------
    def slot_preview(self) -> str | None:
        text = self.cache.get(self.slot.id) if self.slot and not self.slot.empty else None
        if text is None:
            return None
        line = text.strip().splitlines()[0] if text.strip() else ""
        return line[:60] + ("…" if len(line) > 60 else "")

    def snapshot(self) -> dict:
        """Everything a client (the tray, the CLI) shows, JSON-able. Desk, hosts
        and slot go as the reader's own payloads; clients parse them with proto."""
        now = time.monotonic()
        raw = lambda t: self._raw[t].hex() if t in self._raw and self.connected else None
        today = self.today()
        if today:
            today = dict(today, hosts={str(k): list(v) for k, v in today["hosts"].items()})
        return {
            "connected": self.connected, "host": self.host, "tako_version": self.tako_version,
            "n_hosts": self.n_hosts, "proto_version": proto.PROTO_VERSION,
            "tako_fw": self.hello.version if self.hello else None,
            "features": {proto.FEATURE_NAMES.get(f, str(f)): v
                         for f, v in self.hello.features.items()} if self.hello else {},
            "desk": raw(proto.DESK),
            "hosts": raw(proto.HOSTS), "hosts_age": now - self.hosts_rx if self.hosts_rx else 0.0,
            "slot": raw(proto.SLOT), "slot_age": now - self.slot_rx if self.slot_rx else 0.0,
            "slot_preview": self.slot_preview() if self.slot else None,
            "today": today, "lock_s": self.lock_s, "lock_source": self.lock_source,
            "names": [self.host_name(i) for i in range(max(self.n_hosts, len(self.hosts), 4))],
        }

    def is_active_host(self) -> bool:
        """This computer is the one the keyboard is on (HOSTS says selected)."""
        me = self.hosts[self.host] if self.host is not None and self.host < len(self.hosts) else None
        return bool(me and me.reporting and me.selected)

    def clear_slot(self) -> None:
        self.link.send(proto.encode(proto.CLIP_CLEAR))

    # ---- desk modes ---------------------------------------------------------
    def apply_mode(self, mode: int) -> None:
        log.info("asking for %s mode", proto.MODES[mode])
        self._desk_request = True
        self.link.send(proto.apply_mode(mode))

    def relink(self) -> None:
        log.info("asking for a relink of the central display")
        self._desk_request = True
        self.link.send(proto.encode(proto.RELINK))

    # ---- firmware -----------------------------------------------------------------
    def bootloader(self, target: int) -> None:
        """Send the reader (proto.BOOT_READER) or emulator `target` to its bootloader."""
        log.info("asking for %s to go into its bootloader", self.pico_name(target))
        self._boot_target = target
        self.link.send(proto.bootloader(target))

    # ---- keep-awake status ----------------------------------------------------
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
        self._raw[proto.HOSTS] = bytes(m.payload)
        live, hosts, sound = proto.parse_hosts(m.payload)
        self.tako_live, self.hosts, self.hosts_rx, self.sound = live, hosts, time.monotonic(), sound
        self._sync_lock_time()
        self.changed.emit()

    def _on_desk(self, m):
        self._raw[proto.DESK] = bytes(m.payload)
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
            self.hello = None
            self.desk = None
            self.hosts = []
            self._raw.clear()
            if self._upload and self._upload[2]:
                self._upload[2](False, "the link to Tako went down")
            if self._fetch and self._fetch["done"]:
                self._fetch["done"](None, "the link to Tako went down")
            self._fetch = self._upload = None
            self._fetch_timer.stop()
            self._upload_timer.stop()
            pending, self._pending = self._pending, {}
            for r in pending.values():
                r["timer"].cancel()
                r["done"](None, "the link to Tako went down")
        self.changed.emit()

    # ---- queries: one request, its replies collected --------------------------------
    def request(self, key, payload: bytes = b"", done=None, timeout_ms: int = 2000) -> None:
        """Send a request; done(payloads, None) with every reply's payload once the
        last (no MORE) arrives, or done(None, why)."""
        if not self.connected:
            return done(None, "not connected to Tako")
        seq = proto.next_seq()
        old = self._pending.pop(seq, None)      # 255 requests ago: long dead
        if old:
            old["timer"].cancel()
        timer = self.loop.call_later(timeout_ms / 1000, self._request_timeout, seq)
        self._pending[seq] = {"key": key, "parts": [], "done": done, "timer": timer}
        self.link.send(proto.encode(key, payload, seq))

    def _request_timeout(self, seq):
        r = self._pending.pop(seq, None)
        if r:
            r["done"](None, "Tako didn't answer")

    def _on_pending(self, m) -> bool:
        r = self._pending.get(m.seq) if m.reply else None
        if not r or r["key"] != m.key:
            return False
        if m.error:
            del self._pending[m.seq]
            r["timer"].cancel()
            r["done"](None, f"Tako: {proto.RESULT_TEXT.get(m.code, m.code)}")
            return True
        r["parts"].append(m.payload)
        if not m.more:
            del self._pending[m.seq]
            r["timer"].cancel()
            r["done"](r["parts"], None)
        return True

    def on_message(self, m: proto.Message) -> None:
        if self._on_pending(m):
            return
        if m.error:                         # any request that failed
            return self._on_result(m.key, m.code)
        handler = {
            proto.HELLO: self._on_hello,
            proto.WHOAMI: self._on_whoami,
            proto.SLOT: self._on_slot,
            proto.CLIP_REQUEST: self._on_clip_request,
            proto.PASTE_REQUEST: self._on_paste_request,
            proto.CLIP_FETCH: self._on_slot_data,
            proto.DESK: self._on_desk,
            proto.HOSTS: self._on_hosts,
            proto.STATS: self._on_stats,
            proto.HISTORY: self._on_history,
        }.get(m.key)
        if handler:
            handler(m)
        elif m.reply:                       # "done": the replies with no payload
            self._on_result(m.key, proto.OK)

    def _on_hello(self, m):
        h = proto.Hello.parse(m.payload)
        if not h:
            return
        first = h != self.hello             # connected, or the reader changed under us
        if first:
            self.hello, self.tako_version = h, h.proto
            self.changed.emit()
        # HELLO answers every heartbeat (2 s): say it once per connection.
        if h.proto != proto.PROTO_VERSION and h.proto != self._warned_version:
            self._warned_version = h.proto
            log.warning("Tako speaks DP %d, this app %d", h.proto, proto.PROTO_VERSION)
            self.notify.emit("Sumi", f"Tako speaks protocol {h.proto}, this app "
                             f"{proto.PROTO_VERSION}: update one of them")
        if first:
            log.info("Tako firmware %s", h.version)
            for key in (proto.WHOAMI, proto.GET_SLOT, proto.GET_DESK, proto.GET_HOSTS):
                self.link.send(proto.encode(key))
        elif self.host is None:             # WHOAMI's reply got lost: ask again
            self.link.send(proto.encode(proto.WHOAMI))

    def _on_whoami(self, m):
        if len(m.payload) < 2:
            return
        host, n = m.payload[0], m.payload[1]
        if n != self.n_hosts:
            self.n_hosts = n
            self.changed.emit()
        if host != self.host:
            self.host = host
            log.info("this computer is %s", self.host_name(host))
            self.poll_stats()               # catch up on the pedometer right away
            self.changed.emit()

    def _on_slot(self, m):
        self._raw[proto.SLOT] = bytes(m.payload)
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
        self.upload_text(text)

    def upload_text(self, text: str, done=None) -> None:
        """Put text in Tako's slot. done(ok, message) when it's confirmed or not;
        without done (Hyper+C), failures become notifications."""
        def fail(msg):
            if done:
                done(False, msg)
            else:
                self.notify.emit("Not copied", msg)
        if self._upload:
            return fail("another upload is still running")
        fmt, data = proto.pack_text(text)
        if len(data) > proto.SLOT_MAX:
            return fail(f"Too big for Tako: {len(data) // 1024} KB compressed, "
                        f"limit {proto.SLOT_MAX // 1024} KB")
        id_ = random.getrandbits(32) or 1
        self._upload = (id_, text, done)
        self.link.send(proto.clip_begin(id_, data, zlib.crc32(data), len(text), fmt))
        self.link.send_many(proto.clip_chunks(data))
        self._upload_timer.start(UPLOAD_TIMEOUT_MS)
        log.info("uploading %d chars (%d bytes, %s)", len(text), len(data),
                 "typeable ASCII" if fmt == proto.TEXT_ASCII else "compressed")

    def _upload_timeout(self):
        if self._upload:
            done = self._upload[2]
            self._upload = None
            msg = "Tako didn't confirm the upload"
            done(False, msg) if done else self.notify.emit("Not copied", msg)

    def _on_result(self, req, code):
        """The outcome of a request whose reply carries no data (or failed)."""
        if req == proto.CLIP_BEGIN and self._upload:
            id_, text, done = self._upload
            self._upload = None
            self._upload_timer.stop()
            if code == proto.OK:
                self.cache = {id_: text}
                log.info("upload confirmed")
                if done:
                    done(True, f"{len(text)} chars in Tako's clipboard")
            else:
                msg = f"Tako: {proto.RESULT_TEXT.get(code, code)}"
                done(False, msg) if done else self.notify.emit("Not copied", msg)
        elif req == proto.CLIP_FETCH and self._fetch:
            self._fetch_fail(f"Tako: {proto.RESULT_TEXT.get(code, code)}")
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
        self._start_fetch(info, pastes=1)

    def _start_fetch(self, info, pastes: int = 0, done=None) -> None:
        """Download the slot. pastes > 0: deliver and type the chord that many
        times (Hyper+V); done(text, error): hand it over instead (pbpaste)."""
        self._fetch = {"id": info.id, "buf": bytearray(info.size), "got": 0, "info": info,
                       "pastes": pastes, "done": done}
        self.link.send(proto.clip_fetch(info.id))
        self._fetch_timer.start(FETCH_TIMEOUT_MS)

    def fetch_text(self, done) -> None:
        """Tako's slot as text, for pbpaste: done(text, None) or done(None, why)."""
        if not self.connected or self.host is None:
            return done(None, "not connected to Tako")
        if not self.slot or self.slot.empty:
            return done(None, "Tako's clipboard is empty")
        if self.slot.id in self.cache:
            return done(self.cache[self.slot.id], None)
        if self._fetch:
            return done(None, "another download is still running")
        self._start_fetch(self.slot, done=done)

    def _fetch_fail(self, msg: str) -> None:
        f, self._fetch = self._fetch, None
        self._fetch_timer.stop()
        if f and f["done"]:
            f["done"](None, msg)
        else:
            self.notify.emit("Not pasted", msg)

    def _on_slot_data(self, m):
        f = self._fetch
        if not f or len(m.payload) < 4:
            return
        off = int.from_bytes(m.payload[:4], "little")
        chunk = m.payload[4:]
        if off != f["got"] or off + len(chunk) > len(f["buf"]):
            return self._fetch_fail("Download from Tako broke off; try again")
        f["buf"][off:off + len(chunk)] = chunk
        f["got"] += len(chunk)
        if f["got"] < len(f["buf"]):
            return
        data = bytes(f["buf"])
        if zlib.crc32(data) != f["info"].crc32:
            return self._fetch_fail("Download from Tako was corrupted; try again")
        try:
            text = proto.unpack_text(f["info"].format, data)
        except (zlib.error, UnicodeDecodeError, ValueError):
            return self._fetch_fail("Tako's clipboard isn't valid text")
        self._fetch = None
        self._fetch_timer.stop()
        self.cache = {f["id"]: text}
        if f["done"]:
            f["done"](text, None)
        if f["pastes"]:
            self._deliver(text, f["pastes"])

    def _fetch_timeout(self):
        if self._fetch:
            self._fetch_fail("Download from Tako timed out")

    def _deliver(self, text: str, times: int = 1) -> None:
        try:
            clipboard.set_text(text)
        except Exception as e:
            log.exception("setting the clipboard")
            self.notify.emit("Not pasted", f"Couldn't set the clipboard: {e}")
            return
        mods, key = paste.chord(self.config.get("paste", {}))
        self.loop.call_later(SET_SETTLE_MS / 1000, lambda: self.link.send_many([proto.inject(mods, key)] * times))
        log.info("pasting %d chars%s", len(text), f" x{times}" if times > 1 else "")
        self.changed.emit()
