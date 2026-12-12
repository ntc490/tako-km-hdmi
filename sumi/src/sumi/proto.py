# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Messages between Sumi and the Tako reader.

Mirrors firmware/common/tako_host_proto.h: change both together. Each message
is one 64-byte HID report: [type][seq][flags][len][payload <= 60], little-endian.
"""

import struct
import zlib
from dataclasses import dataclass

PROTO_VERSION = 2
REPORT_LEN = 64
HDR_LEN = 4
MAX_PAYLOAD = REPORT_LEN - HDR_LEN          # 60
CHUNK = MAX_PAYLOAD - 4                     # data bytes per CLIP_DATA / SLOT_DATA
SLOT_MAX = 64 * 1024                        # compressed bytes the reader holds

# app -> reader
HELLO, CLIP_BEGIN, CLIP_DATA, CLIP_FETCH, CLIP_CLEAR, INJECT, ECHO = (
    0x01, 0x10, 0x11, 0x12, 0x13, 0x14, 0x7F)
# reader -> app
HELLO_ACK, CLIP_REQUEST, PASTE_REQUEST, SLOT, SLOT_DATA, RESULT = (
    0x81, 0x82, 0x83, 0x84, 0x85, 0x86)

# RESULT codes
OK, TOO_BIG, BAD_DATA, NO_SLOT, REFUSED = range(5)
RESULT_TEXT = {OK: "ok", TOO_BIG: "too big", BAD_DATA: "transfer failed",
               NO_SLOT: "slot empty or replaced", REFUSED: "refused"}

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
