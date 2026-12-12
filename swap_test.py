#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo

"""Put the HDMI matrix into a desk mode, sending only what has to change.

  .venv/bin/python swap_test.py work            # MacBook central, mini secondary
  .venv/bin/python swap_test.py mini            # mini central, MacBook secondary
  .venv/bin/python swap_test.py mini parked     # swap parking out1 on the spare first
                                                #   (wedged the MacBook 3 of 3 times)
  .venv/bin/python swap_test.py relink          # slow re-link of out1 (fixes a wedged
                                                #   MacBook display)

It reads the matrix first (GET MP all / GET EDID all) and skips anything already
set: even an unchanged SET SW re-links that output. A swap goes direct: one input
is briefly on both outputs, inside one burst, which tested harmless.

Counts down 5 s with a beep (so you can watch the screens or start filming), then
sends everything at once. A number as the last argument changes it: `work 0`.

Inputs: in1 work MacBook, in2 Mac mini, in3 ThinkPad, in4 spare (unconnected).
Close any other program using the serial port first.
"""

import sys
import time

import serial  # pyserial (use .venv/bin/python)

PORT = "/dev/ttyUSB2"
SPARE = 4
EDID_FOR = {1: "2", 2: "3"}              # copy of out1's / out2's monitor

MODES = {                                 # output -> input
    "work": {1: 1, 2: 2},
    "mini": {1: 2, 2: 1},
}


def cmd(s, c, timeout=2.0):
    """Send one command and wait for its echo (the command minus "SET ")."""
    s.reset_input_buffer()
    s.write((c + "\r\n").encode())
    expect = c[4:].encode()
    buf, deadline = b"", time.monotonic() + timeout
    while expect not in buf and time.monotonic() < deadline:
        buf += s.read(s.in_waiting or 1)
    return "ok" if expect in buf else f"NO ECHO (got {buf!r})"


def query(s, c):
    s.reset_input_buffer()
    s.write((c + "\r\n").encode())
    buf, deadline = b"", time.monotonic() + 1.0
    while time.monotonic() < deadline:
        chunk = s.read(s.in_waiting or 1)
        if chunk:
            buf += chunk
            deadline = time.monotonic() + 0.3
    return [l.split() for l in buf.decode(errors="replace").splitlines()]


def state(s):
    routes = {int(p[2][3:]): int(p[1][2:]) for p in query(s, "GET MP all")
              if len(p) == 3 and p[0] == "MP"}
    edids = {int(p[1][2:]): p[2] for p in query(s, "GET EDID all")
             if len(p) == 3 and p[0] == "EDID"}
    return routes, edids


def plan(routes, edids, target, parked):
    """Commands to get from (routes, edids) to target, skipping anything already set."""
    cmds = []
    for out, inp in target.items():                      # EDID first: one re-link anyway
        if edids.get(inp) != EDID_FOR[out]:
            cmds.append(f"SET EDID in{inp} {EDID_FOR[out]}")
    routes = dict(routes)
    todo = [o for o, i in target.items() if routes.get(o) != i]
    while todo:
        # Next, an output whose new input isn't showing on another output, so the
        # switch never puts one input on both outputs.
        free = [o for o in todo if target[o] not in (routes.get(x) for x in routes if x != o)]
        if free:
            o = free[0]
        elif parked:                                     # a true swap: park out1 first
            cmds.append(f"SET SW in{SPARE} out1")
            routes[1] = SPARE
            continue
        else:                                            # "direct": accept the overlap
            o = todo[0]
        cmds.append(f"SET SW in{target[o]} out{o}")
        routes[o] = target[o]
        todo.remove(o)
    return cmds


def main():
    args = sys.argv[1:]
    delay = int(args.pop()) if args and args[-1].isdigit() else 5
    name = args[0] if args else ""
    parked = "parked" in args[1:]
    if name not in (*MODES, "relink"):
        sys.exit("usage: swap_test.py {work|mini} [parked] [delay]  |  swap_test.py relink")

    with serial.Serial(PORT, 115200, timeout=0.05) as s:
        routes, edids = state(s)
        print("now:", ", ".join(f"out{o}=in{i}" for o, i in sorted(routes.items())),
              "| EDID", ", ".join(f"in{i}={p}" for i, p in sorted(edids.items())))

        if name == "relink":
            inp = routes.get(1)
            print(f"re-linking out1 (in{inp}): park on in{SPARE} for 6 s, then back")
            print(f"SET SW in{SPARE} out1 -> {cmd(s, f'SET SW in{SPARE} out1')}")
            time.sleep(6)
            print(f"SET SW in{inp} out1 -> {cmd(s, f'SET SW in{inp} out1')}")
            return

        cmds = plan(routes, edids, MODES[name], parked)
        if not cmds:
            print(f"already in {name} mode; nothing to send")
            return
        print(f"{name} ({'parked' if parked else 'direct'}): " + "; ".join(cmds))

        for n in range(delay, 0, -1):
            print(f"sending in {n}...", end="\r", flush=True)
            time.sleep(1)
        print("\a" + " " * 30)                 # beep: watch the screens now
        t0 = time.monotonic()
        for c in cmds:
            print(f"{time.monotonic() - t0:4.1f}s  {c:18s} -> {cmd(s, c)}")


if __name__ == "__main__":
    main()
