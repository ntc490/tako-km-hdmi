#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo

"""Time how the ThinkPad sees HDMI-matrix mode-change sequences.

Run on the ThinkPad (niri), with the matrix's RS-232 on a USB-serial adapter.
For each sequence it:
  1. puts the matrix in a known baseline (ThinkPad on out1 with EDID 2, the
     "other" machine on out2) and waits for niri's outputs to settle;
  2. sends the sequence, waiting for each command's echo;
  3. polls `niri msg --json outputs` every 50 ms and records each time the
     external monitor drops, comes back, or changes identity.

It reports how many times the link dropped and how long until the outputs were
stable on the expected monitor, so we can pick the order Tako should use.

Sequences never route one input to both outputs: out1 is parked on a spare
(unused) input before the ThinkPad takes out2, as Tako will do.

Example:
  .venv/bin/python edid_timing.py --input 2 --other 3 --spare 4 --trials 3
"""

import argparse
import json
import subprocess
import sys
import threading
import time

try:
    import serial  # pyserial
except ImportError:
    sys.exit("pyserial not installed (use .venv/bin/python)")

POLL_S = 0.05
STABLE_S = 4.0          # outputs unchanged this long = settled
SETTLE_TIMEOUT_S = 30.0
ECHO_TIMEOUT_S = 3.0

SEQUENCES = {
    "edid-first":  ["SET EDID in{k} 3", "SET SW in{spare} out1", "SET SW in{k} out2"],
    "edid-middle": ["SET SW in{spare} out1", "SET EDID in{k} 3", "SET SW in{k} out2"],
    "edid-last":   ["SET SW in{spare} out1", "SET SW in{k} out2", "SET EDID in{k} 3"],
}
# From the end state of any sequence (out1=spare, out2=k) back to the baseline,
# again without ever putting one input on both outputs.
BASELINE = ["SET SW in{other} out2", "SET SW in{k} out1", "SET EDID in{k} 2"]


# ---------------------------------------------------------------- niri side --
def external_identity():
    """(make, model, serial) of the first non-built-in output with a mode, or None."""
    try:
        out = subprocess.run(["niri", "msg", "--json", "outputs"],
                             capture_output=True, text=True, timeout=2).stdout
        outputs = json.loads(out)
    except (subprocess.SubprocessError, json.JSONDecodeError):
        return "?"
    for name, o in sorted(outputs.items()):
        if name.startswith("eDP") or o.get("current_mode") is None:
            continue
        return (o.get("make"), o.get("model"), o.get("serial"))
    return None


class Watcher(threading.Thread):
    """Polls niri; keeps a timestamped log of identity changes."""

    def __init__(self):
        super().__init__(daemon=True)
        self.lock = threading.Lock()
        self.current = external_identity()
        self.changed_at = time.monotonic()
        self.events = []            # (t, identity)
        self.running = True

    def run(self):
        while self.running:
            ident = external_identity()
            now = time.monotonic()
            with self.lock:
                if ident != self.current:
                    self.current = ident
                    self.changed_at = now
                    self.events.append((now, ident))
            time.sleep(POLL_S)

    def reset_log(self):
        with self.lock:
            self.events = []

    def wait_stable(self, since, expect=None):
        """Wait until nothing has changed for STABLE_S, counted from `since` (when
        the commands went out) so a change that hasn't started yet can't be
        mistaken for "settled", and the output is `expect` if given."""
        deadline = time.monotonic() + SETTLE_TIMEOUT_S
        while time.monotonic() < deadline:
            with self.lock:
                quiet = time.monotonic() - max(self.changed_at, since)
                ident = self.current
            if quiet >= STABLE_S and ident not in (None, "?") and expect in (None, ident):
                return ident
            time.sleep(0.1)
        return None


# -------------------------------------------------------------- matrix side --
def command(ser, cmd):
    """Send one command and wait for its echo (the command minus 'SET ')."""
    expect = cmd[4:] if cmd.startswith("SET ") else cmd
    ser.reset_input_buffer()
    ser.write((cmd + "\r\n").encode())
    ser.flush()
    buf = b""
    deadline = time.monotonic() + ECHO_TIMEOUT_S
    while time.monotonic() < deadline:
        buf += ser.read(ser.in_waiting or 1)
        if expect.encode() in buf:
            return True
    print(f"    !! no echo for {cmd!r} (got {buf!r})")
    return False


def query(ser, cmd):
    """Send a GET and collect its reply lines."""
    ser.reset_input_buffer()
    ser.write((cmd + "\r\n").encode())
    ser.flush()
    buf = b""
    deadline = time.monotonic() + 1.0
    while time.monotonic() < deadline:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            buf += chunk
            deadline = time.monotonic() + 0.3
    return [l.strip() for l in buf.decode(errors="replace").splitlines() if l.strip()]


def restore(ser, routes, edid_k, k, spare):
    """Put routing and the ThinkPad's EDID back, never sharing one input on both outputs."""
    want = {}
    for line in routes:                              # "MP in3 out1"
        parts = line.split()
        if len(parts) == 3 and parts[0] == "MP":
            want[parts[2]] = parts[1]
    if set(want) == {"out1", "out2"} and want["out1"] != want["out2"]:
        command(ser, f"SET SW in{spare} out1")       # park out1 on the spare
        command(ser, f"SET SW {want['out2']} out2")
        command(ser, f"SET SW {want['out1']} out1")
    if edid_k:
        command(ser, f"SET EDID in{k} {edid_k}")


def run_cmds(ser, cmds, fmt, gap_s):
    for c in cmds:
        command(ser, c.format(**fmt))
        if gap_s:
            time.sleep(gap_s)


def fmt_ident(i):
    return "none (disconnected)" if i is None else " ".join(str(x) for x in i if x)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0")
    ap.add_argument("--input", type=int, required=True, help="matrix input the ThinkPad is on")
    ap.add_argument("--other", type=int, required=True,
                    help="input normally on out2 (e.g. the Mac mini); restored for the baseline")
    ap.add_argument("--spare", type=int, required=True, help="an unused input, to park out1 on")
    ap.add_argument("--trials", type=int, default=3)
    ap.add_argument("--gap-ms", type=int, default=0, help="pause after each command's echo")
    ap.add_argument("--only", choices=list(SEQUENCES), action="append",
                    help="run just these sequences (repeatable)")
    args = ap.parse_args()
    if len({args.input, args.other, args.spare}) != 3:
        sys.exit("--input, --other and --spare must be three different inputs")

    fmt = {"k": args.input, "other": args.other, "spare": args.spare}
    names = args.only or list(SEQUENCES)
    ser = serial.Serial(args.port, 115200, timeout=0.05)

    orig_routes = query(ser, "GET MP all")
    orig_edid = None
    for line in query(ser, "GET EDID all"):          # "EDID in3 2"
        parts = line.split()
        if len(parts) == 3 and parts[0] == "EDID" and parts[1] == f"in{args.input}":
            orig_edid = parts[2]
    print(f"Matrix now: {', '.join(orig_routes) or '?'}; in{args.input} EDID {orig_edid or '?'}")

    w = Watcher()
    w.start()

    print("Baseline, then learning the out1 monitor's identity...")
    t = time.monotonic()
    run_cmds(ser, BASELINE, fmt, 0)
    out1_ident = w.wait_stable(t)
    print(f"  out1 EDID -> {fmt_ident(out1_ident)}")

    results = {n: [] for n in names}
    expected = None
    for trial in range(1, args.trials + 1):
        for name in names:
            t = time.monotonic()
            run_cmds(ser, BASELINE, fmt, 0)
            if w.wait_stable(t, expect=out1_ident) is None:
                print("  !! baseline never settled back on the out1 monitor; skipping")
                continue
            w.reset_log()
            t0 = time.monotonic()
            run_cmds(ser, SEQUENCES[name], fmt, args.gap_ms / 1000)
            t_sent = time.monotonic() - t0
            final = w.wait_stable(t0, expect=expected)
            with w.lock:
                events = list(w.events)
            drops = sum(1 for _, i in events if i is None)
            t_last = (events[-1][0] - t0) if events else 0.0
            if expected is None and final not in (None, out1_ident):
                expected = final
            ok = final == expected and final != out1_ident
            results[name].append((drops, t_last, ok))
            print(f"[{trial}] {name:12s} sent in {t_sent:4.1f}s  drops={drops}  "
                  f"settled at {t_last:4.1f}s  final={fmt_ident(final)}{'' if ok else '  <-- unexpected'}")
            for t, i in events:
                print(f"        {t - t0:5.2f}s  {fmt_ident(i)}")

    print("Restoring the original routing...")
    restore(ser, orig_routes, orig_edid, args.input, args.spare)
    w.running = False

    print("\nSummary (per sequence: drops / seconds to settle, each trial)")
    for name, rs in results.items():
        cells = "  ".join(f"{d}/{t:.1f}s{'' if ok else '!'}" for d, t, ok in rs)
        print(f"  {name:12s} {cells}")
    print("Fewest drops wins; then shortest time. '!' = didn't end on the out2 monitor.")


if __name__ == "__main__":
    main()
