# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Copy/paste flows between two Sumi instances through a model of the reader.

FakeReader mirrors the slot logic in firmware/reader/reader.c (host_msg): it
checks the app side of the protocol, not the firmware itself.

    sumi/.venv/bin/python sumi/tests/test_flow.py
"""

import asyncio
import os
import struct
import sys
import time
import zlib

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
import tempfile                                                 # noqa: E402
os.environ["SUMI_DATA_DIR"] = tempfile.mkdtemp(prefix="sumi-test-")   # pedometer db
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "src"))

from PySide6.QtWidgets import QApplication                      # noqa: E402

from sumi import clipboard, core, paste, proto, tray            # noqa: E402

PASTE_CHORDS = {(proto.MOD_LCTRL, proto.KEY_V), (proto.MOD_LGUI, proto.KEY_V),
                (proto.MOD_LCTRL | proto.MOD_LSHIFT, proto.KEY_V),
                (proto.MOD_LCTRL, proto.KEY_Y), (proto.MOD_LSHIFT, proto.KEY_INSERT)}


class FakeLink:
    def __init__(self, reader, host):
        self.message, self.connected = core.Signal(), core.Signal()
        self.reader, self.host = reader, host

    def send(self, report):
        self.reader.receive(self.host, report)

    def send_many(self, reports):
        for r in reports:
            self.send(r)


class FakeReader:
    def __init__(self):
        self.links = {}
        self.slot = None            # dict(id, data, crc, text_len, origin)
        self.up = None
        self.paste_host = None
        self.credits = 0
        self.injected = []          # (host, mods, key)
        self.boots = []             # (from host, target) BOOTLOADER requests

    def to(self, host, key, payload=b"", seq=0, more=False):
        """A reply to request seq, or (seq 0) an event."""
        flags = (proto.F_REPLY | (proto.F_MORE if more else 0)) if seq else proto.F_EVENT
        self.links[host].message.emit(proto.decode(proto.encode(key, payload, seq, flags)))

    def result(self, host, key, seq, code):
        flags = proto.F_REPLY | (proto.F_ERROR if code != proto.OK else 0)
        body = bytes([code]) if code != proto.OK else b""
        self.links[host].message.emit(proto.decode(proto.encode(key, body, seq, flags)))

    def slot_payload(self):
        s = self.slot
        if not s:
            return bytes(22)
        return struct.pack("<IIIBIBI", s["id"], len(s["data"]), s["crc"], s["fmt"],
                           s["text_len"], s["origin"], 0)

    def receive(self, host, report):
        m = proto.decode(report)
        p = m.payload
        assert m.seq and not m.flags, "apps send only requests, numbered"
        if m.type == proto.CLIP_BEGIN:
            id_, size, crc, fmt, text_len = struct.unpack("<IIIBI", p[:17])
            if size > proto.SLOT_MAX:
                return self.result(host, m.type, m.seq, proto.TOO_BIG)
            self.slot = None
            self.up = dict(host=host, id=id_, size=size, crc=crc, fmt=fmt, text_len=text_len,
                           data=bytearray(), seq=m.seq)
        elif m.type == proto.CLIP_DATA:
            u = self.up
            off = struct.unpack("<I", p[:4])[0]
            assert u and u["host"] == host and off == len(u["data"])
            u["data"] += p[4:]
            if len(u["data"]) == u["size"]:
                self.up = None
                ok = zlib.crc32(bytes(u["data"])) == u["crc"]
                if ok:
                    self.slot = dict(id=u["id"], data=bytes(u["data"]), crc=u["crc"], fmt=u["fmt"],
                                     text_len=u["text_len"], origin=host)
                self.result(host, proto.CLIP_BEGIN, u["seq"], proto.OK if ok else proto.BAD_DATA)
                for h in self.links:
                    self.to(h, proto.SLOT, self.slot_payload())
        elif m.type == proto.CLIP_FETCH:
            id_ = struct.unpack("<I", p[:4])[0]
            if not self.slot or self.slot["id"] != id_:
                return self.result(host, m.type, m.seq, proto.NOT_FOUND)
            d = self.slot["data"]
            for off in range(0, len(d), proto.CHUNK):
                self.to(host, proto.CLIP_FETCH, struct.pack("<I", off) + d[off:off + proto.CHUNK],
                        m.seq, more=off + proto.CHUNK < len(d))
        elif m.type == proto.CLIP_CLEAR:
            self.slot = None
            self.result(host, m.type, m.seq, proto.OK)
            for h in self.links:
                self.to(h, proto.SLOT, self.slot_payload())
        elif m.type in (proto.APPLY_MODE, proto.RELINK):
            if self.desk["job"]:
                return self.result(host, m.type, m.seq, proto.BUSY)
            self.result(host, m.type, m.seq, proto.OK)
            self.desk.update(job=proto.JOB_MODE if m.type == proto.APPLY_MODE else proto.JOB_RELINK,
                             job_mode=p[0] if m.type == proto.APPLY_MODE else -1)
            self.desk_broadcast()
        elif m.type == proto.GET_STATS:
            for first in (0, 2):
                body = struct.pack("<IIIBB", self.boot, self.minute, self.minute * 60 + 30, first, 2)
                for h in (first, first + 1):
                    k = sum(v[0] for (mm, hh), v in self.counts.items() if hh == h)
                    body += struct.pack("<IIII", k, 0, 0, 0)
                self.to(host, proto.STATS, body, m.seq, more=first == 0)
        elif m.type == proto.GET_HISTORY:
            start = struct.unpack("<I", p[:4])[0]
            rows = sorted((mm, hh, v) for (mm, hh), v in self.counts.items() if mm >= start)
            for i in range(0, max(len(rows), 1), 5):
                part = rows[i:i + 5]
                done = i + 5 >= len(rows)
                body = struct.pack("<IBB", self.boot, proto.HIST_DONE if done else 0, len(part))
                body += b"".join(struct.pack("<IBHH", mm, hh, *v) for mm, hh, v in part)
                self.to(host, proto.HISTORY, body, m.seq, more=not done)
        elif m.type == proto.GET_DESK:
            self.to(host, proto.DESK, self.desk_payload(), m.seq)
        elif m.type == proto.GET_SLOT:
            self.to(host, proto.SLOT, self.slot_payload(), m.seq)
        elif m.type == proto.EMULATORS:
            e = lambda present, build, os_, flags: struct.pack(
                "<BBBBIBB", present, 0, 8 if present else 0, 0, build, os_, flags)
            self.to(host, m.type, bytes([4]) + e(1, 0xABCD1234, 0, proto.EMU_ACTIVE)
                    + e(1, 0xABCD1234, ord("L"), proto.EMU_ACTIVE | proto.EMU_SUMI)
                    + e(1, 0, 0, 0) + e(0, 0, 0, 0), m.seq)
        elif m.type == proto.HID_LIST:
            itf = lambda d, i, kind, n, fail: struct.pack("<BBHHBBBII", d, i, 0x5AC, 0x24F,
                                                          kind, kind, 0, n, fail)
            self.to(host, m.type, itf(1, 0, 1, 500, 0) + itf(1, 1, 0, 0, 0) + itf(2, 0, 2, 9000, 3),
                    m.seq, more=True)
            self.to(host, m.type, itf(2, 1, 0, 0, 0), m.seq)
        elif m.type == proto.DIAG_COUNTERS:
            rows = [(0xFF, 1, 120), (0xFF, 3, 7)] + [(h, 6, 0) for h in range(4)] + \
                   [(1, 16, 2), (1, 17, 1000), (1, 18, 1), (1, 19, 0)]
            body = lambda rs: b"".join(struct.pack("<BBI", *r) for r in rs)
            self.to(host, m.type, body(rows[:9]), m.seq, more=True)
            self.to(host, m.type, body(rows[9:]), m.seq)
        elif m.type == proto.WHOAMI:
            self.to(host, proto.WHOAMI, bytes([host, 4]), m.seq)
        elif m.type == proto.BOOTLOADER:
            ok = p[1:5] == proto.BOOT_MAGIC and (p[0] < 4 or p[0] == proto.BOOT_READER)
            if ok:
                self.boots.append((host, p[0]))
            self.result(host, m.type, m.seq, proto.OK if ok else proto.BAD_ARGS)
        elif m.type == proto.INJECT:
            chord = (p[0], p[1])
            if host != self.paste_host or not self.credits or chord not in PASTE_CHORDS:
                return self.result(host, m.type, m.seq, proto.REFUSED)
            self.credits -= 1
            self.injected.append((host, *chord))
            self.result(host, m.type, m.seq, proto.OK)

    def hello_payload(self, version=proto.PROTO_VERSION):
        feats = bytes([1, 1, 2, 1, 3, 1, 4, 1, 5, 1, 6, 1, 7, 1, 8, 1])
        return bytes([version, 64, 0, 8, 0]) + struct.pack("<I", 0x1234ABCD) + bytes([8]) + feats

    def hello(self, host):
        """The app's first HELLO answered: it asks for WHOAMI, slot, desk, hosts."""
        self.to(host, proto.HELLO, self.hello_payload(), seq=200)

    # Desk modes: a model of matrix.c's job and status (routing table per mode).
    ROUTES = {0: (1, 2), 1: (3, 2), 2: (2, 1)}
    desk = dict(mode=0, out=(1, 2), job=0, job_mode=-1, last=0, answering=1, active=0)
    matrix_ok = True
    boot, minute = 0xB007, 0
    counts = {}                     # (minute, host) -> (keys, clicks)

    def desk_payload(self):
        d = self.desk
        return bytes([d["mode"] & 0xFF, *d["out"], d["job"], d["job_mode"] & 0xFF,
                      d["last"], d["answering"], d["active"]])

    def desk_broadcast(self):
        for h in self.links:
            self.to(h, proto.DESK, self.desk_payload())

    def desk_finish(self):
        """The matrix job ends (matrix_task reaching the end of its steps)."""
        d = self.desk
        if self.matrix_ok and d["job"] == proto.JOB_MODE:
            d.update(mode=d["job_mode"], out=self.ROUTES[d["job_mode"]],
                     active=(0, 2, 1)[d["job_mode"]])
        d.update(job=0, job_mode=-1, last=proto.LAST_OK if self.matrix_ok else proto.LAST_ERROR,
                 answering=int(self.matrix_ok))
        self.desk_broadcast()

    def hyper_c(self, host):
        self.to(host, proto.CLIP_REQUEST)

    def hyper_v(self, host):
        self.credits = self.credits + 1 if self.paste_host == host else 1
        self.paste_host = host
        self.to(host, proto.PASTE_REQUEST, struct.pack("<I", self.slot["id"] if self.slot else 0))


HYPRIDLE = """
general {
    lock_cmd = pidof hyprlock || hyprlock
}
listener {
    timeout    = 300
    on-timeout = loginctl lock-session
}
listener {
    timeout    = 600
    on-timeout = niri msg action power-off-monitors
}
listener {
    timeout    = 1800
    on-timeout = systemctl suspend
}
listener {
    timeout    = 30
    on-timeout = echo idle >> /tmp/idle.log
}
"""


LOOP = asyncio.new_event_loop()                     # the core's timers run here
asyncio.set_event_loop(LOOP)


def wait(app, ms):
    """Run the core's loop and Qt's for ms."""
    end = time.monotonic() + ms / 1000
    while time.monotonic() < end:
        app.processEvents()
        LOOP.run_until_complete(asyncio.sleep(0.005))


def main():
    app = QApplication(sys.argv)
    reader = FakeReader()
    clip = {0: "", 1: ""}          # per-host fake clipboards
    current = [0]                  # which host's clipboard the patched functions use
    def get_text():
        if not clip[current[0]]:
            raise clipboard.ClipboardError("the clipboard is empty")
        if clip[current[0]] == "SECRET":
            raise clipboard.ClipboardError("that's a password-manager entry; not sharing it")
        return clip[current[0]]
    def set_text(t):
        clip[current[0]] = t
    clipboard.get_text, clipboard.set_text = get_text, set_text
    paste.chord = lambda apps: (proto.MOD_LCTRL, proto.KEY_V)

    notes = []
    apps = {}
    for h in (0, 1):
        link = FakeLink(reader, h)
        reader.links[h] = link
        s = core.Core(link, {"hosts": {"1": "ThinkPad"}}, LOOP)
        s.notify.connect(lambda t, x, h=h: notes.append((h, t, x)))
        link.connected.emit(True)
        reader.hello(h)
        apps[h] = s
    assert apps[0].host == 0 and apps[1].host == 1 and apps[0].host_name(0) == "ThinkPad"

    # 1. Copy on host 0, paste on host 1 (downloads), then again (cached).
    text = "héllo from the ThinkPad\n" + "line two " * 500       # several KB, non-ASCII
    current[0] = 0; clip[0] = text
    reader.hyper_c(0)
    assert reader.slot and reader.slot["fmt"] == proto.TEXT_ZLIB          # non-ASCII
    assert zlib.decompress(reader.slot["data"]).decode() == text
    assert apps[1].slot.id == reader.slot["id"] and apps[1].slot.text_len == len(text)
    assert apps[0].slot_preview() == "héllo from the ThinkPad"
    current[0] = 1
    reader.hyper_v(1); wait(app, 300)
    assert clip[1] == text and reader.injected[-1] == (1, proto.MOD_LCTRL, proto.KEY_V)
    clip[1] = "something else"
    reader.hyper_v(1); wait(app, 300)
    assert clip[1] == text and len(reader.injected) == 2, "second paste uses the cache"
    print("ok  copy on host 0, paste on host 1 (download, then cache)")

    # 2. Paste with an empty slot; clear.
    apps[0].clear_slot()
    assert reader.slot is None and apps[1].slot.empty
    reader.hyper_v(1); wait(app, 50)
    assert notes[-1][1] == "Nothing to paste" and len(reader.injected) == 2
    print("ok  empty slot: clear, then Hyper+V says so")

    # 3. Refusals: password entry, empty clipboard, too big.
    current[0] = 0; clip[0] = "SECRET"
    reader.hyper_c(0)
    assert reader.slot is None and "password" in notes[-1][2]
    clip[0] = ""
    reader.hyper_c(0)
    assert notes[-1][1] == "Not copied"
    clip[0] = os.urandom(100_000).hex()                   # incompressible-ish, > 64 KB
    reader.hyper_c(0)
    assert reader.slot is None and "Too big" in notes[-1][2]
    print("ok  refused: password entry, empty clipboard, too big")

    # 4. Hyper held, V tapped three times: three pastes, also mid-download.
    current[0] = 0; clip[0] = "tap tap"
    reader.hyper_c(0)
    assert reader.slot["fmt"] == proto.TEXT_ASCII and reader.slot["data"] == b"tap tap"
    current[0] = 1
    n0 = len(reader.injected)
    held = []                                             # FETCH replies held back
    real_to = reader.to
    reader.to = lambda h, t, p=b"", seq=0, more=False: held.append((h, t, p, seq, more)) \
        if t == proto.CLIP_FETCH else real_to(h, t, p, seq, more)
    reader.hyper_v(1); reader.hyper_v(1)                  # second tap while downloading
    reader.to = real_to
    for args in held:
        real_to(*args)
    wait(app, 300)
    reader.hyper_v(1); wait(app, 300)                     # third tap: from cache
    assert len(reader.injected) == n0 + 3 and clip[1] == "tap tap", reader.injected[n0:]
    print("ok  Hyper held, V x3: three pastes (two during a download, one cached)")

    # 5. INJECT without a pending paste is refused by the reader.
    reader.paste_host = None                              # the reader's 5 s window expires
    apps[1].link.send(proto.inject(proto.MOD_LCTRL, proto.KEY_V))
    assert notes[-1] == (1, "Not pasted", "Tako refused the paste keystroke")
    print("ok  INJECT outside a paste is refused")

    # 6. Which clips the reader could type out.
    assert proto.typeable("ls -la\n\techo 'hi' | wc -c\r\n")
    assert not proto.typeable("café") and not proto.typeable("x" * 4097)
    assert proto.pack_text("plain")[0] == proto.TEXT_ASCII
    assert proto.pack_text("x" * 5000)[0] == proto.TEXT_ZLIB
    for s in ("plain", "ünïcode", "y" * 9000):
        assert proto.unpack_text(*proto.pack_text(s)) == s
    print("ok  typeable clips go up as plain ASCII, the rest compressed")

    # 7. Desk modes: every app sees the mode change start and end.
    assert apps[0].desk.mode == 0 and apps[1].desk.mode_name == "work"
    assert apps[1].input_name(apps[1].desk.out_in[0]) == "ThinkPad"  # config names host 1
    assert apps[1].input_name(2) == "host 2" and "spare" in apps[1].input_name(4)
    apps[1].apply_mode(1)                                 # thinkpad, from host 2's tray
    assert all(a.desk.job == proto.JOB_MODE and a.desk.job_mode == 1 for a in apps.values())
    n_notes = len(notes)
    apps[0].apply_mode(2)                                 # while busy: refused
    assert notes[-1] == (0, "Desk", "Not changed: the matrix is busy with another change")
    reader.desk_finish()
    assert all(a.desk.mode_name == "thinkpad" and a.desk.out_in == (3, 2) and not a.desk.job
               for a in apps.values())
    assert len(notes) == n_notes + 1                      # success is quiet
    reader.matrix_ok = False
    apps[0].relink()
    reader.desk_finish()
    assert notes[-2:] == [(0, "Desk", "Relink failed: the matrix isn't answering"),
                          (1, "Desk", "Relink failed: the matrix isn't answering")], notes[-2:]
    assert proto.Desk.parse(bytes([0xFF, 4, 2, 0, 0xFF, 1, 1, 0])).mode_name == "custom"
    print("ok  desk modes: change seen by every app, busy refused, failure reported")

    # 8. Keep-awake status: HOSTS parsed and shown, the checkbox sends SET_AWAKE.
    def entry(flags, why=0, count=0, tap=0xFFFF, leave=0, lock=0):
        return struct.pack("<BBHHHH", flags, why, count, tap, leave, lock)
    R, S = proto.HS_REPORTING, proto.HS_SUMI
    payload = bytes([1, 4]) + b"".join([
        entry(R | S | proto.ST_MOUNTED | proto.ST_SELECTED, lock=300),             # host 1: in use
        entry(R | S | proto.ST_MOUNTED | proto.ST_IN_SESSION, 1, 7, 12, 200, 300), # host 2: kept awake
        entry(R | proto.ST_MOUNTED | proto.ST_SUSPENDED, 4),                       # host 3: asleep
        entry(0)]) + bytes([1])                                                    # host 4: silent; sound on
    for h in (0, 1):
        reader.to(h, proto.HOSTS, payload)
    live, hosts, sound = proto.parse_hosts(payload)
    assert live and len(hosts) == 4 and hosts[1].tap_age_s == 12 and hosts[0].tap_age_s is None
    t = tray.Tray(apps[1])                                  # host 2's tray
    w = t.popover                                           # the Sumi window
    w.refresh()
    rows = [f"{n.text()}: {st.text()}" for b, n, st in w.host_widgets if not n.isHidden()]
    assert rows == ["ThinkPad: in use · locks after 5 min (assumed)",
                    "host 2  (this one): kept awake (joined by typing) · last tap 12 s ago"
                    " · locks after 5 min (assumed)",
                    "host 3: asleep"], rows
    assert w.sound.isChecked()
    assert w.host_widgets[1][0].isChecked() and not w.host_widgets[2][0].isEnabled()
    assert "keeping 1 computer awake" in w.awake.text()
    sent = []
    apps[1].link.send = lambda r: sent.append(proto.decode(r))
    w.host_widgets[1][0].click()                            # uncheck host 2
    assert sent[-1].type == proto.SET_AWAKE and sent[-1].payload == bytes([1, 0])
    for h in (0, 1):                                        # Tako goes idle
        reader.to(h, proto.HOSTS, bytes([0]) + payload[1:])
    w.refresh()
    assert "locks in about 4 min" in w.host_widgets[1][2].text() and "idle" in w.awake.text()
    print("ok  keep-awake status: rows, checkbox, idle countdown")

    # 9. Lock time: sent when the emulator reports a different one, then quiet.
    apps[1].lock_s, apps[1].lock_source, apps[1]._lock_sent = 600, "hypridle", 0.0
    sent.clear()
    reader.to(1, proto.HOSTS, payload)                      # emulator says 300, not set
    assert [m.type for m in sent] == [proto.SET_LOCK_TIME] and sent[0].payload == struct.pack("<H", 600)
    reader.to(1, proto.HOSTS, payload)                      # within 10 s: no repeat
    assert len(sent) == 1
    synced = bytearray(payload)
    struct.pack_into("<BBHHHH", synced, 2 + proto.HOST_ENTRY,
                     R | S | proto.ST_MOUNTED | proto.ST_IN_SESSION | proto.ST_LOCK_SET, 1, 7, 12, 200, 600)
    apps[1]._lock_sent = 0.0
    reader.to(1, proto.HOSTS, bytes(synced))                # now it matches: nothing sent
    assert len(sent) == 1
    w.refresh()
    assert w.host_widgets[1][2].text().endswith("locks after 10 min (hypridle)"), w.host_widgets[1][2].text()
    w.sound.click()                                         # untick: sound off
    assert sent[-1].type == proto.SET_SOUND and sent[-1].payload == b"\0"
    print("ok  lock time synced to the emulator, sound toggle")

    # 10. Lock time detection parsers.
    from sumi import locktime
    assert locktime.hypridle_timeout(HYPRIDLE) == 300
    assert locktime.swayidle_timeout(["swayidle", "-w", "timeout", "600", "swaylock -f",
                                      "timeout", "120", "notify-send hi"]) == 600
    assert locktime.mac_parse("300\n", "", " displaysleep 10\n sleep 1\n",
                              "screenLock delay is 5 seconds") == 65
    assert locktime.mac_parse("0\n", "", " displaysleep 0\n", "") is None
    assert locktime.mac_parse("600\n", "120\n", "", "screenLock delay is immediate") == 120
    assert locktime.detect({"keep_awake": {"lock_minutes": 15}}) == (900, "Sumi config")
    print("ok  lock time detection: hypridle, swayidle, macOS, config")

    # 11. Pedometer: history pulled once a minute, stored with wall times,
    #     the in-progress minute refreshed, today's line in the tray.
    apps[1].link.send = FakeLink.send.__get__(apps[1].link)      # undo the capture above
    reader.minute = 3
    reader.counts = {(1, 0): (40, 2), (2, 0): (10, 0), (2, 1): (5, 1), (3, 2): (7, 0)}
    apps[1].poll_stats()
    day = apps[1].today()
    assert day["keys"] == 62 and day["clicks"] == 3 and day["active_min"] == 3, day
    assert day["hosts"] == {0: (50, 2), 1: (5, 1), 2: (7, 0)}, day["hosts"]
    reader.counts[(3, 2)] = (20, 0)                           # minute 3 kept going
    reader.counts[(4, 0)] = (1, 0)
    reader.minute = 4
    apps[1].poll_stats()
    day = apps[1].today()
    assert day["keys"] == 76 and day["active_min"] == 4, day   # minute 3 replaced, not added
    reader.counts = {(0, 1): (9, 0)}                          # the reader rebooted
    reader.boot, reader.minute = 0xB008, 0
    apps[1].poll_stats()
    assert apps[1].today()["keys"] == 85
    w.refresh()
    assert w.today.text() == "Today: 85 keys · 3 clicks · 0 h 05 m active", w.today.text()
    assert w.today_hosts.text().splitlines() == [
        "ThinkPad: 51 keys · 2 clicks", "host 2: 14 keys · 1 click", "host 3: 20 keys · 0 clicks"]

    # The desk dropdown: modes and re-link behind one button, disabled mid-change.
    apps[1].desk = proto.Desk.parse(bytes([1, 3, 2, 0, 0xFF, 1, 1, 2]))   # thinkpad, idle, answering
    w.refresh()
    assert w.desk.text() == "Desk: thinkpad mode" and w.mode_actions[1].isChecked()
    assert w.change.isEnabled()
    sent.clear()
    apps[1].link.send = lambda r: sent.append(proto.decode(r))
    w.mode_actions[0].trigger()
    assert sent[-1].type == proto.APPLY_MODE and sent[-1].payload == b"\0"
    w.relink.trigger()
    assert sent[-1].type == proto.RELINK
    apps[1].link.send = FakeLink.send.__get__(apps[1].link)
    apps[1].desk = proto.Desk.parse(bytes([1, 3, 2, proto.JOB_MODE, 0, 1, 1, 2]))
    w.refresh()
    assert not w.change.isEnabled() and "switching to work" in w.desk.text()
    print("ok  Sumi window: desk dropdown")
    print("ok  pedometer: history stored, partial minute refreshed, reboot, tray line")

    # 12. A protocol mismatch is reported once, not on every heartbeat.
    n0 = len(notes)
    for _ in range(5):
        reader.to(0, proto.HELLO, reader.hello_payload(3), seq=200)
    assert len(notes) == n0 + 1 and "protocol 3" in notes[-1][2], notes[n0:]
    apps[0].link.connected.emit(False); apps[0].link.connected.emit(True)
    reader.to(0, proto.HELLO, reader.hello_payload(3), seq=200)
    assert len(notes) == n0 + 2
    reader.hello(0)
    print("ok  protocol mismatch: one notification per connection")

    # 13. Firmware: the menu lists the reader and every emulator, asks first,
    #     and is hidden for a reader that doesn't know BOOTLOADER.
    from PySide6.QtWidgets import QMessageBox
    from sumi import popover as popover_mod
    answer = [QMessageBox.Cancel]
    popover_mod.QMessageBox.exec = lambda self: answer[0]
    w.refresh()
    assert apps[1].can_bootload() and not w.firmware.isHidden()
    w._fill_firmware()
    labels = [a.text() for a in w.fw_menu.actions() if not a.isSeparator()]
    assert labels[0] == "Reader: bootloader…" and len(labels) == 5, labels
    assert labels[2] == "Emulator 2, host 2  (this one): bootloader…", labels
    w.fw_menu.actions()[3].trigger()                        # emulator 2, cancelled
    assert reader.boots == []
    answer[0] = QMessageBox.Ok
    w.fw_menu.actions()[3].trigger()
    assert reader.boots == [(1, 1)]
    assert "Emulator 2 is in its bootloader" in notes[-1][2] and "appears here" in notes[-1][2]
    w.fw_menu.actions()[0].trigger()                        # the reader
    assert reader.boots[-1] == (1, proto.BOOT_READER) and "power port" in notes[-1][2]
    apps[0].bootloader(1)                                   # host 2's emulator, from host 1
    assert "appears on host 2" in notes[-1][2], notes[-1]
    reader.to(1, proto.HELLO, reader.hello_payload(2), seq=200)   # another protocol
    w.refresh()
    assert not apps[1].can_bootload() and w.firmware.isHidden()
    reader.hello(1)
    print("ok  firmware: bootloader menu, confirmation, older reader")

    # 14. The pedometer report: buckets, "no data" outside what Sumi saw,
    #     per-day comparison, the host split.
    test_report()

    # 15. The daemon: host 2's core behind a socket, the tray's RemoteSumi and
    #     the CLI as clients.
    test_daemon(app, reader, apps, payload, entry)
    print("all passed")


def test_daemon(app, reader, apps, payload, entry):
    import contextlib
    import concurrent.futures
    import io
    import json
    from sumi import cli, daemon, ipc, remote
    sock = os.path.join(tempfile.mkdtemp(prefix="sumi-sock-"), "sumi.sock")
    os.environ["SUMI_SOCKET"] = sock
    shown = []
    daemon.desktop_notify = lambda t, x: shown.append((t, x))
    d = daemon.Daemon(apps[1], path=ipc.socket_path())
    LOOP.run_until_complete(d.start())
    pool = concurrent.futures.ThreadPoolExecutor(1)

    def run(fn, *a, **kw):
        """A blocking client call, on a thread, while the loops run here."""
        fut = pool.submit(fn, *a, **kw)
        while not fut.done():
            wait(app, 10)
        return fut.result()

    def cli_out(*argv):
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cli.main(list(argv))
        return rc, buf.getvalue()

    # The tray's view: state pushed on connect, actions sent back.
    r = remote.RemoteSumi({"hosts": {"1": "ThinkPad"}}, path=sock)
    seen = []
    r.changed.connect(lambda: seen.append(1))
    r.connect_daemon()
    for _ in range(100):
        if r.daemon_up and r.host is not None:
            break
        wait(app, 10)
    assert r.daemon_up and r.connected and r.host == 1 and r.n_hosts == 4
    assert r.desk == apps[1].desk and r.hosts == apps[1].hosts and r.sound == apps[1].sound
    assert tray.status_text(r) == "Tako: this is host 2"
    sent = []
    real_send = apps[1].link.send
    apps[1].link.send = lambda rep: (sent.append(proto.decode(rep)), real_send(rep))
    r.set_awake(0, True); wait(app, 50)
    assert sent[-1].type == proto.SET_AWAKE and sent[-1].payload == bytes([0, 1])
    apps[1].link.send = real_send
    n = len(seen)
    reader.to(1, proto.HOSTS, payload); wait(app, 50)       # a change reaches the tray
    assert len(seen) > n
    notes = []                                              # the tray shows notifications
    r.notify.connect(lambda t, x: notes.append((t, x)))
    apps[1].notify.emit("Desk", "test"); wait(app, 50)
    assert notes == [("Desk", "test")] and shown == []
    print("ok  daemon: the tray's view, its actions, pushed changes and notifications")

    # The CLI.
    rc, out = run(cli_out, "emulators", "--json")
    em = json.loads(out)["emulators"]
    assert rc == 0 and [e["host"] for e in em] == [1, 2, 3, 4], out
    assert em[0]["name"] == "ThinkPad" and em[0]["selected"] and em[1]["this"] and em[1]["kept_awake"]
    assert em[2]["present"] and not em[2]["active"] and not em[3]["present"]
    assert em[1]["firmware"] == "0.8.0+abcd1234" and em[1]["sumi_os"] == "L" and em[0]["sumi_os"] is None
    rc, out = run(cli_out, "emulators")
    assert "reader firmware 0.8.0+1234abcd" in out and "firmware 0.8.0+abcd1234" in out, out
    rc, out = run(cli_out, "hid", "--json")
    hid = json.loads(out)
    assert rc == 0 and len(hid) == 4 and hid[2]["kind"] == "mouse" and hid[2]["failed_polls"] == 3, out
    rc, out = run(cli_out, "hid")
    assert "05ac:024f  mouse" in out, out
    rc, out = run(cli_out, "diag", "--json")
    dg = json.loads(out)
    assert rc == 0 and len(dg) == 10 and {"source": "emulator 2", "counter": "input_gaps", "value": 1} in dg
    rc, out = run(cli_out, "diag")
    assert "failed_polls" in out and "emulator 2" in out, out
    print("ok  CLI: emulators with firmware, hid, diag (replies over several reports)")
    rc, out = run(cli_out, "hdmi")
    assert rc == 0 and "Out 1 (central)" in out, out
    with ipc.Client() as c:
        pass                                                # just connects
    def pb(cmd, **kw):
        with ipc.Client() as c:
            try:
                return c.call(cmd, **kw)
            except ipc.DaemonError as e:
                return str(e)
    assert "isn't the active host" in run(pb, "pbcopy", text="nope")
    sel = bytes([1, 4]) + entry(proto.HS_REPORTING) + entry(
        proto.HS_REPORTING | proto.HS_SUMI | proto.ST_MOUNTED | proto.ST_SELECTED) + entry(0) + entry(0) + bytes([1])
    reader.to(1, proto.HOSTS, sel)                          # host 2 now has the keyboard
    res = run(pb, "pbcopy", text="from the shell ✓")
    assert res["ok"] and reader.slot and reader.slot["text_len"] == len("from the shell ✓"), res
    apps[1].cache.clear()                                   # force a download
    assert run(pb, "pbpaste")["text"] == "from the shell ✓"
    apps[1].clear_slot()
    assert run(pb, "pbpaste") == "Tako's clipboard is empty"
    print("ok  daemon: CLI emulators, hdmi, pbcopy (active host only), pbpaste")

    # The daemon going away: the tray notices, the CLI says so.
    LOOP.run_until_complete(d.stop())
    for _ in range(100):
        if not r.daemon_up:
            break
        wait(app, 10)
    assert not r.daemon_up and tray.status_text(r) == "Sumi daemon not running"
    rc = run(lambda: cli.main(["hdmi"]))
    assert rc == 1
    pool.shutdown()
    print("ok  daemon: stopped, the tray and the CLI say so")


def test_report():
    import datetime as dt
    from sumi import report
    from sumi.pedometer import Pedometer
    ped = Pedometer(os.path.join(tempfile.mkdtemp(prefix="sumi-report-"), "p.db"))
    wed = dt.datetime(2026, 12, 16, 12, 0)                  # a Wednesday, noon
    now = wed.timestamp()
    mon = dt.datetime(2026, 12, 14).timestamp()
    # Sumi saw Monday 00:00 to now (one boot); last week is unseen.
    ped.db.execute("INSERT INTO boots VALUES (1, ?)", (mon,))
    ped.db.execute("INSERT INTO seen VALUES (1, 0, ?)", (int((now - mon) / 60),))
    rows = [(1, 9 * 60 + i, 0, 10, 1, mon + (9 * 60 + i) * 60) for i in range(30)]       # Mon 09:00
    rows += [(1, 1440 + 600 + i, 1, 20, 0, mon + (1440 + 600 + i) * 60) for i in range(10)]  # Tue 10:00
    ped.db.executemany("INSERT INTO minutes VALUES (?, ?, ?, ?, ?, ?)", rows)
    ped.db.commit()
    cfg = {"hosts": {"1": "work MacBook"}}
    week = report.render(ped, "week", hosts=True, config=cfg, now=now, ascii_only=True)
    text = "\n".join(week)
    assert week[0] == "This week (from Mon 14 Dec)", week[0]
    mon_row = next(x for x in week if x.startswith("Mon 14 Dec"))
    assert "300" in mon_row and "0 h 30 m" in mon_row and "#" in mon_row, mon_row
    assert next(x for x in week if x.startswith("Thu 17 Dec")) == "Thu 17 Dec"   # future: blank
    wed_row = next(x for x in week if x.startswith("Wed 16 Dec"))
    assert wed_row.endswith("0 h 00 m"), wed_row                                # seen, idle
    assert "per day (3 days)" in text and "Week before" in text
    assert next(x for x in week if x.startswith("Week before")).endswith("no data")
    assert "work MacBook" in text and "host 2" in text
    day = report.render(ped, "day", ago=2, now=now, ascii_only=True)
    assert day[0] == "Monday 14 December 2026" and any(x.startswith("09:00") for x in day), day
    unseen = report.render(ped, "day", ago=9, now=now)
    assert "  no data" in unseen, unseen
    print("ok  pedometer report: buckets, no data, per-day compare, hosts")


if __name__ == "__main__":
    main()
