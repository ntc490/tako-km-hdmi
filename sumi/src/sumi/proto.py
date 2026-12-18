# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Messages between Sumi and the Tako reader.

Mirrors firmware/common/tako_host_proto.h: change both together. Each message
is one 64-byte HID report: [type][seq][flags][len][payload <= 60], little-endian.
"""

import struct
import zlib
from dataclasses import dataclass

PROTO_VERSION = 7                           # 3: desk modes, 4: keep-awake status,
                                            # 5: lock time, sound, 6: pedometer,
                                            # 7: bootloader
REPORT_LEN = 64
HDR_LEN = 4
MAX_PAYLOAD = REPORT_LEN - HDR_LEN          # 60
CHUNK = MAX_PAYLOAD - 4                     # data bytes per CLIP_DATA / SLOT_DATA
SLOT_MAX = 64 * 1024                        # compressed bytes the reader holds

# app -> reader
HELLO, CLIP_BEGIN, CLIP_DATA, CLIP_FETCH, CLIP_CLEAR, INJECT, ECHO = (
    0x01, 0x10, 0x11, 0x12, 0x13, 0x14, 0x7F)
GET_DESK, APPLY_MODE, RELINK, GET_HOSTS, SET_AWAKE, SET_LOCK_TIME, SET_SOUND = (
    0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26)
GET_STATS, GET_HISTORY, BOOTLOADER = 0x27, 0x28, 0x29
BOOT_READER = 0xFF                          # BOOTLOADER target: the reader itself
BOOT_MAGIC = b"BOOT"
# reader -> app
HELLO_ACK, CLIP_REQUEST, PASTE_REQUEST, SLOT, SLOT_DATA, RESULT, DESK, HOSTS = (
    0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88)
STATS, HISTORY = 0x89, 0x8A
HIST_ENTRY = 9                              # [minute u32][host][keys u16][clicks u16]
HIST_DONE = 0x01

# RESULT codes
OK, TOO_BIG, BAD_DATA, NO_SLOT, REFUSED, BUSY = range(6)
RESULT_TEXT = {OK: "ok", TOO_BIG: "too big", BAD_DATA: "transfer failed",
               NO_SLOT: "slot empty or replaced", REFUSED: "refused",
               BUSY: "the matrix is busy with another change"}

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
    type: int
    seq: int
    payload: bytes


def encode(type_: int, payload: bytes = b"", seq: int = 0) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"payload {len(payload)} > {MAX_PAYLOAD}")
    return (bytes([type_, seq & 0xFF, 0, len(payload)]) + payload).ljust(REPORT_LEN, b"\0")


def decode(report: bytes) -> Message | None:
    if len(report) < HDR_LEN or report[0] == 0:
        return None
    n = report[3]
    if n > MAX_PAYLOAD or HDR_LEN + n > len(report):
        return None
    return Message(report[0], report[1], bytes(report[HDR_LEN:HDR_LEN + n]))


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


# Keep-awake status (HOSTS): flags from the emulator (firmware/common/tako_proto.h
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
