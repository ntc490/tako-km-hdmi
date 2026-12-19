#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo

"""Test the Tako emulator's vendor HID loopback (Sumi link, stage 1).

The emulator answers DP core PING requests itself (protocol/spec.md): the
same report back with the REPLY flag set. Anything else goes on to the reader.
This script
finds the vendor interface, then checks:
  1. round trips: one report at a time, verify the echo, measure latency;
  2. throughput: keep a few reports in flight, measure KB/s each way.

  sumi/.venv/bin/python sumi/tools/hid_loopback.py [--count 500] [--window 4]

On Linux it uses hidapi's hidraw backend: the default `hid` module there is the
libusb backend, which detaches the kernel driver (the emulator's keyboard would
vanish from the system). Needs read/write access to the hidraw node: install
sumi/platform/70-tako-sumi.rules. On macOS and Windows, `hid` is the native
backend.
"""

import argparse
import os
import statistics
import sys
import time

if sys.platform.startswith("linux"):
    import hidraw as hid           # kernel hidraw nodes; never libusb here
else:
    import hid

VID, PID = 0xCAFE, 0x7A10
USAGE_PAGE = 0xFF00                # vendor page: the Sumi link
REPORT = 64
TIMEOUT_MS = 500


def find_path():
    devs = [d for d in hid.enumerate(VID, PID) if d.get("usage_page") == USAGE_PAGE]
    if not devs:
        found = hid.enumerate(VID, PID)
        if found:
            sys.exit(f"Tako emulator found, but no vendor interface (usage page 0xFF00): "
                     f"{len(found)} other interface(s). Is the loopback firmware flashed?")
        sys.exit("No Tako emulator (cafe:7a10) found.")
    if len(devs) > 1:
        print(f"note: {len(devs)} emulators with a vendor interface; using the first")
    return devs[0]["path"]


def open_dev(path):
    d = hid.device()
    try:
        d.open_path(path)
    except OSError as e:
        hint = ""
        if sys.platform.startswith("linux"):
            node = path.decode() if isinstance(path, bytes) else path
            hint = (f"\n{node}: {oct(os.stat(node).st_mode & 0o777)} — install "
                    "sumi/platform/70-tako-sumi.rules (see the file) and replug.")
        sys.exit(f"Can't open {path!r}: {e}{hint}")
    return d


PING = (0x00, 0x02)                # DP core PING
HDR, F_REPLY = 5, 0x01


def payload(n):
    """A PING that differs per report: a counter, then a pattern, 59 bytes."""
    body = n.to_bytes(4, "little") + bytes((n * 7 + i) & 0xFF for i in range(REPORT - HDR - 4))
    return bytes([*PING, (n % 255) + 1, 0, len(body)]) + body


def reply_to(p):
    return p[:3] + bytes([F_REPLY]) + p[4:]


def send(d, data):
    # hidapi wants a leading report ID; 0 = the device uses no report IDs.
    if d.write(b"\x00" + data) < 0:
        sys.exit(f"write failed: {d.error()}")


def recv(d):
    data = bytes(d.read(REPORT, TIMEOUT_MS))
    return data


def round_trips(d, count):
    lat, bad = [], 0
    for n in range(count):
        p = payload(n)
        t = time.perf_counter()
        send(d, p)
        r = recv(d)
        lat.append((time.perf_counter() - t) * 1000)
        if r != reply_to(p):
            bad += 1
            if bad <= 3:
                print(f"  mismatch on #{n}: sent {p[:8].hex()}…, got {r[:8].hex() or 'nothing'}…")
    lat.sort()
    print(f"round trips: {count - bad}/{count} echoed correctly")
    print(f"  latency ms: min {lat[0]:.2f}  median {statistics.median(lat):.2f}  "
          f"p95 {lat[int(len(lat) * 0.95) - 1]:.2f}  max {lat[-1]:.2f}")
    return bad == 0


def throughput(d, count, window):
    sent = got = bad = 0
    t = time.perf_counter()
    while got < count:
        while sent < count and sent - got < window:
            send(d, payload(sent))
            sent += 1
        r = recv(d)
        if not r:
            print(f"  timeout: {got}/{count} echoed, {sent - got} in flight")
            break
        if r != reply_to(payload(got)):
            bad += 1
        got += 1
    dt = time.perf_counter() - t
    kbs = got * REPORT / dt / 1024
    print(f"throughput (window {window}): {got}/{count} in {dt:.2f} s, "
          f"{got / dt:.0f} reports/s, {kbs:.1f} KB/s each way, {bad} mismatched")
    return bad == 0 and got == count


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--count", type=int, default=500)
    ap.add_argument("--window", type=int, default=4,
                    help="reports in flight for the throughput test (emulator queues 8)")
    args = ap.parse_args()

    path = find_path()
    print(f"vendor interface: {path!r}")
    d = open_dev(path)
    try:
        while d.read(REPORT, 50):          # drain anything left from an earlier run
            pass
        # A running Sumi app shares the interface: its reports would interleave.
        ok = round_trips(d, args.count)
        ok = throughput(d, args.count, args.window) and ok
    finally:
        d.close()
    print("PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
