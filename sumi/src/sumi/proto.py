# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""DP messages between Sumi and the Tako reader.

The framing is protocol/spec.md (DP); Tako's features and payloads mirror
firmware/common/tako_host_proto.h: change both together. Each message is one
64-byte HID report: [feature][command][seq][flags][len][payload <= 59].

A message is named by its (feature, command) pair: proto.DESK is the display
feature's GET, which the reader also sends as an event when the desk changes.
"""

import itertools
import struct
import zlib
from dataclasses import dataclass

PROTO_VERSION = 1                           # DP; Tako's own v1-7 went before it
REPORT_LEN = 64
HDR_LEN = 5
MAX_PAYLOAD = REPORT_LEN - HDR_LEN          # 59
CHUNK = MAX_PAYLOAD - 4                     # data bytes per CLIP_DATA / FETCH reply
SLOT_MAX = 64 * 1024                        # compressed bytes the reader holds

# Flags
F_REPLY, F_ERROR, F_MORE, F_EVENT = 0x01, 0x02, 0x04, 0x08

# Features (the registry in spec.md)
FEAT_CORE, FEAT_DIAG, FEAT_PEDOMETER, FEAT_HID, FEAT_DISPLAY, FEAT_AWAKE, FEAT_CLIP, \
    FEAT_SOUND, FEAT_TAKO = range(9)
FEATURE_NAMES = {FEAT_CORE: "core", FEAT_DIAG: "diagnostics", FEAT_PEDOMETER: "pedometer",
                 FEAT_HID: "HID devices", FEAT_DISPLAY: "display switch",
                 FEAT_AWAKE: "keep-awake", FEAT_CLIP: "clipboard slot", FEAT_SOUND: "sound",
                 FEAT_TAKO: "Tako hosts", 0x09: "firmware update", 0x0A: "presence"}

# Messages: (feature, command)
HELLO, PING, BOOTLOADER, INFO = (FEAT_CORE, 1), (FEAT_CORE, 2), (FEAT_CORE, 3), (FEAT_CORE, 4)
DIAG_COUNTERS = (FEAT_DIAG, 1)
STATS, HISTORY = (FEAT_PEDOMETER, 1), (FEAT_PEDOMETER, 2)
HID_LIST = (FEAT_HID, 1)
DESK, APPLY_MODE, RELINK = (FEAT_DISPLAY, 1), (FEAT_DISPLAY, 2), (FEAT_DISPLAY, 3)
HOSTS, SET_AWAKE, SET_LOCK_TIME = (FEAT_AWAKE, 1), (FEAT_AWAKE, 2), (FEAT_AWAKE, 3)
SLOT, CLIP_BEGIN, CLIP_DATA, CLIP_FETCH, CLIP_CLEAR, INJECT = (
    (FEAT_CLIP, 1), (FEAT_CLIP, 2), (FEAT_CLIP, 3), (FEAT_CLIP, 4), (FEAT_CLIP, 5), (FEAT_CLIP, 6))
CLIP_REQUEST, PASTE_REQUEST = (FEAT_CLIP, 0x10), (FEAT_CLIP, 0x11)   # events: Hyper+C, Hyper+V
SET_SOUND = (FEAT_SOUND, 1)
WHOAMI, EMULATORS = (FEAT_TAKO, 1), (FEAT_TAKO, 2)
# Requests and the replies that answer them share a name; these read better.
GET_STATS, GET_HISTORY, GET_DESK, GET_HOSTS, GET_SLOT = STATS, HISTORY, DESK, HOSTS, SLOT
SLOT_DATA = CLIP_FETCH                      # FETCH's replies carry the data

BOOT_READER = 0xFF                          # BOOTLOADER target: the reader itself
BOOT_MAGIC = b"BOOT"
HIST_ENTRY = 9                              # [minute u32][host][keys u16][clicks u16]
HIST_DONE = 0x01

# Reply codes: OK is a reply without ERROR; the rest are DP error codes.
OK = 0
UNKNOWN_FEATURE, UNKNOWN_COMMAND, BAD_ARGS, BUSY, REFUSED, TOO_BIG, BAD_DATA, NOT_FOUND = range(1, 9)
NO_SLOT = NOT_FOUND
RESULT_TEXT = {OK: "ok", UNKNOWN_FEATURE: "Tako doesn't have that feature",
               UNKNOWN_COMMAND: "Tako doesn't know that command", BAD_ARGS: "bad arguments",
               BUSY: "the matrix is busy with another change", REFUSED: "refused",
               TOO_BIG: "too big", BAD_DATA: "transfer failed",
               NOT_FOUND: "slot empty or replaced"}

# Desk modes (firmware/reader/matrix.c). Host N is on matrix input N; in4 is the spare.
MODES = ["work", "thinkpad", "mac-mini"]
MODE_LABELS = ["Work", "ThinkPad", "Mac mini"]
MODE_CUSTOM, MODE_UNKNOWN = -1, -2
SPARE_INPUT = 4
JOB_NONE, JOB_MODE, JOB_RELINK = 0, 1, 2
LAST_NONE, LAST_OK, LAST_ERROR = 0, 1, 2

# Slot formats. TEXT_ASCII is uploaded uncompressed whenever the text qualifies,
# so the reader can type it out on a computer without Sumi.
TEXT_ZLIB, TEXT_ASCII = 1, 2
TYPEOUT_MAX = 4096


def typeable(text: str) -> bool:
    """Short, plain ASCII the reader can type: printable, newlines, tabs."""
    return len(text) <= TYPEOUT_MAX and all(" " <= c <= "~" or c in "\n\t\r" for c in text)


def pack_text(text: str) -> tuple[int, bytes]:
    """(format, slot bytes) for this text."""
    if typeable(text):
        return TEXT_ASCII, text.encode("ascii")
    return TEXT_ZLIB, zlib.compress(text.encode("utf-8"), 9)


def unpack_text(fmt: int, data: bytes) -> str:
    if fmt == TEXT_ASCII:
        return data.decode("ascii")
    if fmt == TEXT_ZLIB:
        return zlib.decompress(data).decode("utf-8")
    raise ValueError(f"unknown slot format {fmt}")

# HID keyboard modifiers and keys for INJECT
MOD_LCTRL, MOD_LSHIFT, MOD_LGUI = 0x01, 0x02, 0x08
KEY_V, KEY_Y, KEY_INSERT = 0x19, 0x1C, 0x49


@dataclass
class Message:
    feature: int
    command: int
    seq: int
    flags: int
    payload: bytes

    @property
    def key(self) -> tuple[int, int]:
        return (self.feature, self.command)

    type = key                                  # what a message is, for dispatch

    reply = property(lambda s: bool(s.flags & F_REPLY))
    error = property(lambda s: bool(s.flags & F_ERROR))
    more = property(lambda s: bool(s.flags & F_MORE))
    event = property(lambda s: bool(s.flags & F_EVENT))

    @property
    def code(self) -> int:
        """OK, or the error code of an ERROR reply."""
        return (self.payload[0] if self.payload else BAD_DATA) if self.error else OK


_seq = itertools.cycle(range(1, 256))


def next_seq() -> int:
    return next(_seq)


def encode(key: tuple[int, int], payload: bytes = b"", seq: int | None = None,
           flags: int = 0) -> bytes:
    """One report. A request (no flags) gets the next seq unless one is given:
    the reader answers only requests with a nonzero seq."""
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"payload {len(payload)} > {MAX_PAYLOAD}")
    if seq is None:
        seq = 0 if flags else next_seq()
    hdr = bytes([key[0], key[1], seq & 0xFF, flags, len(payload)])
    return (hdr + payload).ljust(REPORT_LEN, b"\0")


def decode(report: bytes) -> Message | None:
    if len(report) < HDR_LEN:
        return None
    n = report[4]
    if n > MAX_PAYLOAD or HDR_LEN + n > len(report):
        return None
    if not report[3] and not report[2]:     # no flags, no seq: padding or garbage
        return None
    return Message(report[0], report[1], report[2], report[3], bytes(report[HDR_LEN:HDR_LEN + n]))


@dataclass
class Hello:
    """The reader's reply to HELLO."""
    proto: int
    report_len: int
    fw: tuple[int, int, int]
    build: int
    features: dict              # feature id -> version

    @classmethod
    def parse(cls, p: bytes) -> "Hello | None":
        if len(p) < 10:
            return None
        n = p[9]
        feats = {p[10 + 2 * i]: p[11 + 2 * i] for i in range(n) if 11 + 2 * i < len(p)}
        return cls(p[0], p[1], (p[2], p[3], p[4]), struct.unpack_from("<I", p, 5)[0], feats)

    @property
    def version(self) -> str:
        return fw_string(self.fw, self.build)


def fw_string(fw: tuple, build: int) -> str:
    v = ".".join(map(str, fw))
    return f"{v}+{build:08x}" if build else v


# Diagnostics counters (DIAG_* in tako_host_proto.h)
DIAG_SRC_READER = 0xFF
DIAG_NAMES = {1: "uptime_s", 2: "event_drops", 3: "failed_polls", 4: "kbd_reports",
              5: "mouse_reports", 6: "return_line_bad", 16: "bus_crc_errors",
              17: "bus_frames", 18: "input_gaps", 19: "hid_drops"}


def parse_diag(p: bytes) -> list[tuple[int, str, int]]:
    """[(source, counter name, value)] from one COUNTERS reply."""
    out = []
    for off in range(0, len(p) - 5, 6):
        src, cid, val = struct.unpack_from("<BBI", p, off)
        out.append((src, DIAG_NAMES.get(cid, f"counter_{cid}"), val))
    return out


HID_KINDS = {0: "ignored", 1: "keyboard", 2: "mouse"}


@dataclass
class HidInterface:
    dev: int
    itf: int
    vid: int
    pid: int
    kind: str
    itf_protocol: int
    report_id: bool
    reports: int
    failed_polls: int


def parse_hid_list(p: bytes) -> list[HidInterface]:
    out = []
    for off in range(0, len(p) - 16, 17):
        dev, itf, vid, pid, kind, ip, rid, rep, fail = struct.unpack_from("<BBHHBBBII", p, off)
        out.append(HidInterface(dev, itf, vid, pid, HID_KINDS.get(kind, str(kind)), ip,
                                bool(rid), rep, fail))
    return out


EMU_ACTIVE, EMU_SUMI = 0x01, 0x02
EMU_ENTRY = 10


@dataclass
class Emulator:
    present: bool
    fw: tuple[int, int, int]
    build: int
    os: str             # Sumi's OS letter there, "" if no Sumi
    active: bool        # its computer is on, awake, and has it enumerated
    sumi: bool

    @property
    def version(self) -> str:
        return fw_string(self.fw, self.build) if self.present and any(self.fw) else ""


def parse_emulators(p: bytes) -> list[Emulator]:
    if not p:
        return []
    out = []
    for i in range(p[0]):
        e = p[1 + i * EMU_ENTRY: 1 + (i + 1) * EMU_ENTRY].ljust(EMU_ENTRY, b"\0")
        present, ma, mi, pa, build, os_, flags = struct.unpack("<BBBBIBB", e)
        out.append(Emulator(bool(present), (ma, mi, pa), build, chr(os_) if os_ else "",
                            bool(flags & EMU_ACTIVE), bool(flags & EMU_SUMI)))
    return out


@dataclass
class SlotInfo:
    id: int
    size: int           # compressed bytes; 0 = empty
    crc32: int
    format: int
    text_len: int       # characters
    origin: int         # host index that uploaded it
    age_s: int          # age when the reader sent this

    _FMT = "<IIIBIBI"   # 22 bytes

    @classmethod
    def parse(cls, p: bytes) -> "SlotInfo":
        return cls(*struct.unpack_from(cls._FMT, p.ljust(struct.calcsize(cls._FMT), b"\0")))

    @property
    def empty(self) -> bool:
        return self.size == 0


def _i8(b: int) -> int:
    return b - 256 if b > 127 else b


@dataclass
class Desk:
    mode: int           # index into MODES, or MODE_CUSTOM / MODE_UNKNOWN
    out_in: tuple       # input on out1 (central), out2 (secondary); 0 = unknown
    job: int            # JOB_*
    job_mode: int       # index into MODES while job == JOB_MODE
    last: int           # LAST_*: result of the last mode change or relink
    answering: bool     # the matrix answered its last query
    active_host: int    # host index with the keyboard and mouse

    @classmethod
    def parse(cls, p: bytes) -> "Desk":
        p = p.ljust(8, b"\0")
        return cls(_i8(p[0]), (p[1], p[2]), p[3], _i8(p[4]), p[5], bool(p[6]), p[7])

    @property
    def mode_name(self) -> str:
        if 0 <= self.mode < len(MODES):
            return MODES[self.mode]
        return "custom" if self.mode == MODE_CUSTOM else "unknown"


# Keep-awake status (HOSTS, the keep-awake GET): flags from the emulator (firmware/common/tako_proto.h
# TAKO_ST_*) plus two the reader adds.
ST_IN_SESSION, ST_MOUNTED, ST_SUSPENDED, ST_SELECTED, ST_LIVE, ST_LOCK_SET = (
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20)
LOCK_MIN_S, LOCK_MAX_S = 60, 7200
HS_REPORTING, HS_SUMI = 0x40, 0x80
WHY_TEXT = {1: "joined by typing", 2: "Hyper+H w", 3: "set from Sumi", 4: "it went to sleep",
            5: "it's off or unplugged", 6: "it was about to lock", 7: "it's on no display"}
WHY_JOIN = {1, 2, 3}
HOST_ENTRY = 10


@dataclass
class HostStatus:
    flags: int
    why: int
    keepalives: int
    tap_age_s: int | None   # None: no tap since the emulator started
    leave_in_s: int
    lock_s: int = 0         # lock time the emulator uses

    reporting = property(lambda s: bool(s.flags & HS_REPORTING))
    sumi = property(lambda s: bool(s.flags & HS_SUMI))
    in_session = property(lambda s: bool(s.flags & ST_IN_SESSION))
    mounted = property(lambda s: bool(s.flags & ST_MOUNTED))
    asleep = property(lambda s: bool(s.flags & ST_SUSPENDED))
    selected = property(lambda s: bool(s.flags & ST_SELECTED))
    lock_set = property(lambda s: bool(s.flags & ST_LOCK_SET))


def parse_hosts(p: bytes) -> tuple[bool, list[HostStatus], bool]:
    """(Tako live, one HostStatus per host, sound on) from a HOSTS payload."""
    if len(p) < 2:
        return False, [], True
    live, n = bool(p[0]), p[1]
    hosts = []
    for i in range(n):
        e = p[2 + i * HOST_ENTRY: 2 + (i + 1) * HOST_ENTRY].ljust(HOST_ENTRY, b"\0")
        flags, why, count, tap, leave, lock = struct.unpack("<BBHHHH", e)
        hosts.append(HostStatus(flags, why, count, None if tap == 0xFFFF else tap, leave, lock))
    end = 2 + n * HOST_ENTRY
    sound = bool(p[end]) if len(p) > end else True
    return live, hosts, sound


def set_lock_time(seconds: int) -> bytes:
    return encode(SET_LOCK_TIME, struct.pack("<H", max(LOCK_MIN_S, min(LOCK_MAX_S, seconds))))


def set_awake(host: int, on: bool) -> bytes:
    return encode(SET_AWAKE, bytes([host, int(on)]))


def apply_mode(mode: int) -> bytes:
    return encode(APPLY_MODE, bytes([mode]))


def bootloader(target: int) -> bytes:
    """Reboot emulator `target` (or BOOT_READER) into its USB bootloader."""
    return encode(BOOTLOADER, bytes([target]) + BOOT_MAGIC)


def hello(os_code: str) -> bytes:
    return encode(HELLO, bytes([PROTO_VERSION, ord(os_code)]))


def clip_begin(id_: int, data: bytes, crc: int, text_len: int, fmt: int) -> bytes:
    return encode(CLIP_BEGIN, struct.pack("<IIIBI", id_, len(data), crc, fmt, text_len))


def clip_chunks(data: bytes) -> list[bytes]:
    return [encode(CLIP_DATA, struct.pack("<I", off) + data[off:off + CHUNK])
            for off in range(0, len(data), CHUNK)]


def clip_fetch(id_: int) -> bytes:
    return encode(CLIP_FETCH, struct.pack("<I", id_))


def inject(mods: int, key: int) -> bytes:
    return encode(INJECT, bytes([mods, key]))
