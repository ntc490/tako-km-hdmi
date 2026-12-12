#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo

"""Talk to the HDMI 2.0 Matrix Switch over RS232.

Default: send "GET MP all"<CR><LF> to /dev/ttyUSB0 @ 115200 8N1 and echo the reply.

Modes:
  (default)      send one command, print the reply
  --loopback     self-test: jumper TX->RX, sent bytes should echo back
  --listen       dump everything the device sends (capture power-cycle banner)
  -i/--interactive   type commands live, see replies (great echo test)

Link-layer knobs (for when the wiring is proven good but there's still no reply):
  --rtscts       hardware (RTS/CTS) flow control
  --xonxoff      software (XON/XOFF) flow control
  --dtr on|off   force DTR line state
  --rts on|off   force RTS line state
  --char-delay MS  pace transmit one byte at a time (cheap MCUs drop fast bursts)
"""

import argparse
import re
import sys
import threading
import time

try:
    import serial  # pyserial
except ImportError:
    sys.exit("pyserial not installed. Install with:  pip install pyserial")

EOL_MAP = {"crlf": "\r\n", "cr": "\r", "lf": "\n", "none": ""}

# Internal EDID presets (from the B-660-MTRX-4X2 API, "SET EDID in<n> <prm>").
EDID_PRESETS = {
    1: "Restore Defaults (pass through the display's EDID -- the SLOW default)",
    2: "Copy EDID from HDMI out1 (snapshot of that display, then fixed)",
    3: "Copy EDID from HDMI out2 (snapshot of that display, then fixed)",
    4: "4K@60Hz 4:4:4, 2.0ch, HDR",
    5: "4K@60Hz 4:4:4, 5.1ch, HDR",
    6: "4K@60Hz 4:4:4, 7.1ch, HDR",
    7: "4K@30Hz 4:4:4, 2.0ch, HDR + 4:2:0",
    8: "4K@30Hz 4:4:4, 7.1ch, HDR + 4:2:0",
    9: "1080P@60Hz, 2.0ch",
    10: "1080P@60Hz, 5.1ch",
    11: "1080P@60Hz, 7.1ch",
}


def open_serial(args, timeout):
    """Open the port with the requested framing, flow control, and line states."""
    try:
        ser = serial.Serial(
            port=args.port,
            baudrate=args.baud,
            bytesize=serial.EIGHTBITS,     # 8
            parity=serial.PARITY_NONE,     # N
            stopbits=serial.STOPBITS_ONE,  # 1
            timeout=timeout,
            rtscts=args.rtscts,
            xonxoff=args.xonxoff,
        )
    except serial.SerialException as e:
        sys.exit(f"Could not open {args.port}: {e}")

    # Only force modem-control lines if explicitly asked (leave adapter default otherwise).
    if args.dtr is not None:
        ser.dtr = (args.dtr == "on")
    if args.rts is not None:
        ser.rts = (args.rts == "on")
    return ser


def send(ser, data, char_delay_ms):
    """Write bytes, optionally paced one at a time to survive slow UART parsers."""
    if char_delay_ms and char_delay_ms > 0:
        gap = char_delay_ms / 1000.0
        for byte in data:
            ser.write(bytes([byte]))
            ser.flush()
            time.sleep(gap)
    else:
        ser.write(data)
        ser.flush()


def drain(ser, timeout, quiet_extend=0.3):
    """Collect bytes until the device goes quiet for `quiet_extend` seconds."""
    chunks = bytearray()
    deadline = time.time() + timeout
    while time.time() < deadline:
        n = ser.in_waiting
        if n:
            chunks.extend(ser.read(n))
            deadline = time.time() + quiet_extend
        else:
            time.sleep(0.05)
    return chunks


def loopback_test(args):
    """Prove the adapter + our path work: with TX jumpered to RX, sent bytes echo back."""
    probe = b"LOOPBACK-TEST-12345\r\n"
    ser = open_serial(args, args.timeout)
    with ser:
        time.sleep(0.1)
        ser.reset_input_buffer()
        print(f">>> Loopback: writing {probe!r} at {args.baud} baud")
        send(ser, probe, args.char_delay)
        time.sleep(0.3)
        got = ser.read(len(probe) + 8)
    if got == probe:
        print("<<< PASS: adapter echoed the bytes back. Adapter + software are good.")
        print("    => Any remaining fault is beyond the adapter (cable, device config, or command).")
    elif got:
        print(f"<<< PARTIAL: got {got!r} (expected {probe!r}). Flaky wire or baud mismatch.")
    else:
        print("<<< FAIL: nothing came back with TX jumpered to RX. Check the jumper / adapter.")


def listen(args):
    """Dump everything the device sends. Good for capturing the power-cycle banner."""
    ser = open_serial(args, 0.2)
    print(f"Listening on {args.port} @ {args.baud} 8N1. Power-cycle the switch now. Ctrl-C to stop.\n")
    with ser:
        try:
            while True:
                data = ser.read(256)
                if not data:
                    continue
                if args.raw:
                    sys.stdout.write(data.hex(" ") + " ")
                else:
                    sys.stdout.write(data.decode("ascii", errors="replace"))
                sys.stdout.flush()
        except KeyboardInterrupt:
            print("\n[stopped]")


def interactive(args, eol):
    """Type a command, see the reply. eol is appended to each line you enter."""
    ser = open_serial(args, 0.2)
    stop = threading.Event()

    def reader():
        while not stop.is_set():
            data = ser.read(256)
            if data:
                if args.raw:
                    sys.stdout.write(data.hex(" ") + " ")
                else:
                    sys.stdout.write(data.decode("ascii", errors="replace"))
                sys.stdout.flush()

    with ser:
        t = threading.Thread(target=reader, daemon=True)
        t.start()
        print(f"Interactive on {args.port} @ {args.baud} 8N1 (eol={args.eol}). "
              f"Type a command; Ctrl-C to quit. Tip: type a single char to test echo.")
        try:
            while True:
                line = input()
                send(ser, (line + eol).encode("ascii"), args.char_delay)
        except (KeyboardInterrupt, EOFError):
            stop.set()
            print("\n[bye]")


def send_and_read(ser, text, args):
    """Send one command line and return the decoded reply."""
    ser.reset_input_buffer()
    send(ser, (text + EOL_MAP[args.eol]).encode("ascii"), args.char_delay)
    time.sleep(0.15)
    return drain(ser, args.timeout).decode("ascii", errors="replace")


def parse_mapping(text):
    """Parse 'MP in1 out1 / MP in2 out2 ...' into {output: input}."""
    out_to_in = {}
    for inp, out in re.findall(r"in(\d+)\s+out(\d+)", text, re.IGNORECASE):
        out_to_in[int(out)] = int(inp)
    return out_to_in


def format_map(d):
    return ", ".join(f"out{o}<-in{d[o]}" for o in sorted(d)) if d else "(unknown)"


def toggle(args):
    """Stateless flip between two crossbar states, deciding from the current mapping.

    State A: out1<-inI, out2<-inJ    State B: out1<-inJ, out2<-inI

    Speed: one quick read to decide direction, then both SET SW commands are fired
    back-to-back (no reply-wait between them) so the two outputs re-link in parallel.
    """
    i, j = args.pair
    ser = open_serial(args, args.timeout)
    eol = EOL_MAP[args.eol]
    with ser:
        time.sleep(0.05)
        current = parse_mapping(send_and_read(ser, "GET MP all", args))
        print(f">>> Current: {format_map(current)}")

        # If out1 currently shows input i we're in state A -> go to B; otherwise land in A.
        target = "B" if current.get(1) == i else "A"
        plan = [(i, 1), (j, 2)] if target == "A" else [(j, 1), (i, 2)]

        # Blast both switches immediately; the matrix re-links both outputs together.
        ser.reset_input_buffer()
        for inp, out in plan:
            send(ser, (f"SET SW in{inp} out{out}" + eol).encode("ascii"), args.char_delay)

        print(f"<<< Switching to state {target}: " + ", ".join(f"out{o}<-in{n}" for n, o in plan))

        if args.verify:
            time.sleep(0.3)
            new = parse_mapping(drain(ser, args.timeout))
            print(f"    Verified: {format_map(new)}")


def fix_edid(args):
    """Pin every input to a fixed internal EDID so sources stop renegotiating on switch."""
    n = args.fix_edid
    if n not in EDID_PRESETS:
        print("Choose an EDID preset with --fix-edid N:")
        for k, v in EDID_PRESETS.items():
            print(f"  {k:2}  {v}")
        return
    ser = open_serial(args, args.timeout)
    with ser:
        time.sleep(0.1)
        print(f">>> Setting all inputs to EDID {n}: {EDID_PRESETS[n]}")
        for k in (1, 2, 3, 4):
            reply = send_and_read(ser, f"SET EDID in{k} {n}", args)
            print(f"    SET EDID in{k} {n}  ->  {reply.strip().replace(chr(13) + chr(10), ' ')}")
    print("Done. With a fixed EDID the source no longer re-handshakes on each switch.")


def monitor(args, eol):
    """Repeatedly send the command and tally good replies vs dropouts. Wiggle-test for flaky contacts."""
    tx = (args.command + eol).encode("ascii")
    ser = open_serial(args, args.timeout)
    ok = 0
    bad = 0
    print(f"Monitoring: sending {args.command!r} every {args.interval}s. Flex the connector; Ctrl-C for summary.\n")
    with ser:
        try:
            n = 0
            while args.repeat == 0 or n < args.repeat:
                n += 1
                ser.reset_input_buffer()
                send(ser, tx, args.char_delay)
                time.sleep(0.15)
                chunks = drain(ser, args.timeout)
                reply = chunks.decode("ascii", errors="replace").strip().replace("\r\n", " | ")
                if chunks:
                    ok += 1
                    print(f"[{n:4}] OK   {reply}")
                else:
                    bad += 1
                    print(f"[{n:4}] ---- NO REPLY")
                time.sleep(args.interval)
        except KeyboardInterrupt:
            pass
    total = ok + bad
    print(f"\nSummary: {ok}/{total} good, {bad} dropouts.", end=" ")
    print("Contact looks solid." if bad == 0 and total else "Dropouts seen -> contact still marginal.")


def query(args, eol):
    """Send one command and print whatever comes back."""
    tx = (args.command + eol).encode("ascii")
    ser = open_serial(args, args.timeout)
    with ser:
        time.sleep(0.1)
        ser.reset_input_buffer()
        ser.reset_output_buffer()
        print(f">>> Sending (eol={args.eol}): {args.command!r}  as bytes {tx!r}")
        send(ser, tx, args.char_delay)
        time.sleep(0.2)
        chunks = drain(ser, args.timeout)

    if not chunks:
        print("<<< No response received.")
        print("    With wiring proven good, try: --char-delay 5, --rtscts, a different --eol,")
        print("    or double-check the exact command string/terminator in the device docs.")
        return

    print("<<< Response:")
    print(chunks.decode("ascii", errors="replace"))
    if args.raw:
        print("--- Raw hex ---")
        print(chunks.hex(" "))


def main():
    ap = argparse.ArgumentParser(description="Talk to the HDMI matrix switch over RS232.")
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0", help="Serial port (default: /dev/ttyUSB0)")
    ap.add_argument("-b", "--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    ap.add_argument("-c", "--command", default="GET MP all", help='Command to send (default: "GET MP all")')
    ap.add_argument("-t", "--timeout", type=float, default=2.0, help="Read timeout in seconds (default: 2.0)")
    ap.add_argument("--eol", default="crlf", choices=list(EOL_MAP),
                    help="Line ending to append (default: crlf = \\r\\n)")
    ap.add_argument("--raw", action="store_true", help="Also show a hex dump of the raw reply bytes")
    # link-layer knobs
    ap.add_argument("--rtscts", action="store_true", help="Enable RTS/CTS hardware flow control")
    ap.add_argument("--xonxoff", action="store_true", help="Enable XON/XOFF software flow control")
    ap.add_argument("--dtr", choices=["on", "off"], default=None, help="Force DTR line state")
    ap.add_argument("--rts", choices=["on", "off"], default=None, help="Force RTS line state")
    ap.add_argument("--char-delay", type=float, default=0.0, metavar="MS",
                    help="Per-byte transmit delay in ms (helps slow UART parsers)")
    # modes
    ap.add_argument("--loopback", action="store_true", help="Loopback self-test (jumper TX->RX)")
    ap.add_argument("--listen", action="store_true", help="Listen-only: dump device output. Ctrl-C to stop.")
    ap.add_argument("-i", "--interactive", action="store_true", help="Interactive command session")
    ap.add_argument("--monitor", action="store_true",
                    help="Repeatedly send the command, tally good replies vs dropouts (wiggle test)")
    ap.add_argument("--repeat", type=int, default=0, metavar="N",
                    help="Monitor: number of iterations (0 = until Ctrl-C)")
    ap.add_argument("--interval", type=float, default=0.5, metavar="S",
                    help="Monitor: seconds between sends (default: 0.5)")
    ap.add_argument("--toggle", action="store_true",
                    help="Stateless flip between out1<-inI/out2<-inJ and the swap (reads GET MP all first)")
    ap.add_argument("--pair", nargs=2, type=int, default=[1, 2], metavar=("I", "J"),
                    help="Inputs to swap for --toggle (default: 1 2)")
    ap.add_argument("--verify", action="store_true",
                    help="After --toggle, read back and print the new mapping (adds a round-trip)")
    ap.add_argument("--fix-edid", type=int, nargs="?", const=0, default=None, metavar="N",
                    help="Pin all inputs to internal EDID preset N (1-11) for fast switching; omit N to list presets")
    args = ap.parse_args()

    eol = EOL_MAP[args.eol]

    if args.loopback:
        loopback_test(args)
    elif args.listen:
        listen(args)
    elif args.interactive:
        interactive(args, eol)
    elif args.monitor:
        monitor(args, eol)
    elif args.toggle:
        toggle(args)
    elif args.fix_edid is not None:
        fix_edid(args)
    else:
        query(args, eol)


if __name__ == "__main__":
    main()
