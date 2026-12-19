# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The `sumi` command (also `python -m sumi`).

    sumi stats [day|week|month|year]   the pedometer report
    sumi tui [view]                    browse the pedometer
    sumi daemon                        the link to Tako (run it as a service)
    sumi emulators                     each computer on Tako: present, active, firmware
    sumi hid                           the keyboards and mice on the reader
    sumi diag                          the reader's and emulators' error counters
    sumi hdmi                          the HDMI matrix: mode, screens
    sumi mode [work|thinkpad|...]      show or change the desk mode
    sumi pbcopy / pbpaste              Tako's clipboard, from a shell
    sumi awake HOST on|off             keep a computer awake
    sumi sound on|off                  the reader's beeps
    sumi clear                         empty Tako's clipboard
    sumi bootloader reader|N           reboot a Pico into its bootloader

Device commands talk to the daemon (ipc.py); `stats` and `tui` read the
pedometer database and need nothing running. `--json` on the device commands
prints machine-readable output. The tray app is `sumi-ui`. No Qt here.
"""

import argparse
import json
import sys

from . import ipc, proto, report


def _state(client) -> dict:
    return client.call("state")["state"]


def _hosts(st: dict) -> tuple[bool, list, bool]:
    return proto.parse_hosts(bytes.fromhex(st["hosts"])) if st.get("hosts") else (False, [], True)


def _out(args, data, lines) -> None:
    if args.json:
        print(json.dumps(data, indent=2))
    else:
        print("\n".join(lines))


def _need_connected(st: dict) -> None:
    if not st["connected"]:
        raise ipc.DaemonError("the daemon isn't connected to Tako")


# ---- device commands -----------------------------------------------------------------
def cmd_emulators(args, client) -> int:
    st = _state(client)
    _need_connected(st)
    names = st["names"]
    live, hosts, _ = _hosts(st)
    emus = client.call("emulators")["result"]
    rows, data = [], []
    for i, h in enumerate(hosts):
        fw = emus[i]["version"] if i < len(emus) else ""
        present = h.reporting
        active = present and h.mounted and not h.asleep
        if not present:
            state = "not reporting"
        elif not h.mounted:
            state = "computer off or unplugged"
        elif h.asleep:
            state = "computer asleep"
        else:
            state = "in use" if h.selected else "on"
        awake = h.in_session and not h.selected
        entry = {"host": i + 1, "name": names[i] if i < len(names) else f"host {i + 1}",
                 "this": i == st["host"],
                 "present": present, "active": active, "selected": h.selected,
                 "sumi_running": h.sumi, "kept_awake": awake,
                 "lock_s": h.lock_s if present else None, "firmware": fw or None,
                 "sumi_os": (emus[i]["os"] or None) if i < len(emus) else None}
        data.append(entry)
        extra = []
        if awake:
            extra.append("kept awake")
        if present and h.lock_s:
            extra.append(f"locks after {h.lock_s // 60} min" if h.lock_s % 60 == 0
                         else f"locks after {h.lock_s} s")
        if present and h.sumi:
            extra.append("Sumi running")
        if fw:
            extra.append(f"firmware {fw}")
        elif present:
            extra.append("firmware older than 0.8.0")
        name = entry["name"] + ("  (this one)" if entry["this"] else "")
        rows.append(f"{i + 1}  {name:<24} {state}" + (" · " + " · ".join(extra) if extra else ""))
    head = f"Tako {'active' if live else 'idle'}; reader firmware {st['tako_fw']}"
    _out(args, {"tako_live": live, "reader_protocol": st["tako_version"],
                "reader_firmware": st["tako_fw"], "emulators": data},
         [head, ""] + rows)
    return 0


def cmd_hid(args, client) -> int:
    _need_connected(_state(client))
    itfs = client.call("hid")["result"]
    rows = [f"{'dev':>3} {'itf':>3}  {'VID:PID':<9}  {'kind':<8} {'reports':>9} {'failed':>7}"]
    for i in itfs:
        rid = "  (report IDs)" if i["report_id"] else ""
        rows.append(f"{i['dev']:>3} {i['itf']:>3}  {i['vid']:04x}:{i['pid']:04x}  {i['kind']:<8} "
                    f"{i['reports']:>9} {i['failed_polls']:>7}{rid}")
    if not itfs:
        rows = ["No HID devices on the reader."]
    else:
        rows.append("")
        rows.append("Counts since each interface mounted. Failed = polls that failed "
                    "(the old empty reports).")
    _out(args, itfs, rows)
    return 0


def cmd_diag(args, client) -> int:
    _need_connected(_state(client))
    counters = client.call("diag")["result"]
    rows, last = [], None
    for c in counters:
        if c["source"] != last:
            rows.append(("" if last is None else "\n") + c["source"])
            last = c["source"]
        rows.append(f"  {c['counter']:<18} {c['value']:>12}")
    _out(args, counters, rows or ["No counters."])
    return 0


def _desk(st: dict):
    return proto.Desk.parse(bytes.fromhex(st["desk"])) if st.get("desk") else None


def cmd_hdmi(args, client) -> int:
    st = _state(client)
    _need_connected(st)
    names = st["names"]
    d = _desk(st)
    if d is None:
        raise ipc.DaemonError("no word from the reader about the desk yet")
    def inp(n):
        if n == 0:
            return None
        return "spare input" if n == proto.SPARE_INPUT else names[n - 1]
    job = (f"switching to {proto.MODES[d.job_mode]}" if d.job == proto.JOB_MODE
           else "re-linking" if d.job == proto.JOB_RELINK else None)
    data = {"answering": d.answering, "mode": d.mode_name, "job": job,
            "outputs": [{"output": o + 1, "input": d.out_in[o] or None, "shows": inp(d.out_in[o])}
                        for o in range(2)],
            "keyboard_on": d.active_host + 1}
    lines = [f"Matrix: {'answering' if d.answering else 'not answering'}",
             f"Mode:   {d.mode_name}" + (f" ({job})" if job else "")]
    for o, label in enumerate(("central", "secondary")):
        n = d.out_in[o]
        lines.append(f"Out {o + 1} ({label}): " + (f"in{n}, {inp(n)}" if n else "unknown"))
    _out(args, data, lines)
    return 0


def cmd_mode(args, client) -> int:
    if not args.name:
        st = _state(client)
        _need_connected(st)
        d = _desk(st)
        name = d.mode_name if d else "unknown"
        _out(args, {"mode": name, "modes": proto.MODES}, [name])
        return 0
    client.call("apply_mode", mode=proto.MODES.index(args.name))
    if not args.json:
        print(f"asked for {args.name} mode")
    return 0


def cmd_pbcopy(args, client) -> int:
    text = sys.stdin.buffer.read().decode("utf-8", errors="replace")
    msg = client.call("pbcopy", text=text)
    if args.verbose:
        print(msg.get("message", "copied"), file=sys.stderr)
    return 0


def cmd_pbpaste(args, client) -> int:
    sys.stdout.write(client.call("pbpaste")["text"])
    return 0


def cmd_awake(args, client) -> int:
    client.call("set_awake", host=args.host - 1, on=args.state == "on")
    return 0


def cmd_sound(args, client) -> int:
    client.call("set_sound", on=args.state == "on")
    return 0


def cmd_clear(args, client) -> int:
    client.call("clear_slot")
    return 0


def cmd_bootloader(args, client) -> int:
    st = _state(client)
    _need_connected(st)
    if st["tako_version"] != proto.PROTO_VERSION:
        raise ipc.DaemonError("the reader speaks another protocol: flash it by hand (BOOTSEL)")
    target = proto.BOOT_READER if args.target == "reader" else int(args.target) - 1
    if target != proto.BOOT_READER and not 0 <= target < (st["n_hosts"] or 4):
        raise ipc.DaemonError(f"no emulator {args.target}")
    what = "the reader" if target == proto.BOOT_READER else f"emulator {args.target}"
    if not args.yes:
        stop = ("the keyboard and mouse stop until it's flashed and restarted"
                if target == proto.BOOT_READER else "that computer loses Tako until it's flashed")
        if input(f"Reboot {what} into its bootloader? {stop.capitalize()}. [y/N] ").lower() not in ("y", "yes"):
            return 1
    client.call("bootloader", target=target)
    print(f"{what} is rebooting into its bootloader: copy its .uf2 onto the RPI-RP2 drive"
          + (" (plug a computer into the reader's power port)" if target == proto.BOOT_READER else ""))
    return 0


DEVICE_COMMANDS = {
    "emulators": cmd_emulators, "hdmi": cmd_hdmi, "mode": cmd_mode, "pbcopy": cmd_pbcopy,
    "pbpaste": cmd_pbpaste, "awake": cmd_awake, "sound": cmd_sound, "clear": cmd_clear,
    "bootloader": cmd_bootloader, "hid": cmd_hid, "diag": cmd_diag,
}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="sumi", description="Command line for the Tako KM switch. "
                                 "The tray app is sumi-ui.")
    sub = ap.add_subparsers(dest="command", metavar="command")

    p = sub.add_parser("stats", help="pedometer report (today by default)",
                       description="Keyboard pedometer report from Sumi's history.")
    report.add_args(p)
    p = sub.add_parser("tui", help="browse the pedometer interactively",
                       description="Browse the pedometer: d/w/m/y, arrows, h, b, q.")
    report.add_args(p)

    p = sub.add_parser("daemon", help="run the link to Tako (one per computer)")
    p.add_argument("-v", "--verbose", action="store_true")

    def device(name, help_):
        p = sub.add_parser(name, help=help_)
        p.add_argument("--json", action="store_true", help="machine-readable output")
        return p

    device("emulators", "each computer on Tako: present, active, firmware")
    device("hid", "the keyboards and mice on the reader, with failed-poll counts")
    device("diag", "error counters: reader, bus, emulators")
    device("hdmi", "the HDMI matrix: mode and what each screen shows")
    device("mode", "show or change the desk mode").add_argument("name", nargs="?", choices=proto.MODES)
    p = device("pbcopy", "stdin to Tako's clipboard (this computer must be the active host)")
    p.add_argument("-v", "--verbose", action="store_true")
    device("pbpaste", "Tako's clipboard to stdout")
    p = device("awake", "keep a computer awake while it isn't selected")
    p.add_argument("host", type=int, choices=range(1, 5), metavar="HOST")
    p.add_argument("state", choices=("on", "off"))
    device("sound", "the reader's beeps").add_argument("state", choices=("on", "off"))
    device("clear", "empty Tako's clipboard")
    p = device("bootloader", "reboot a Pico into its bootloader, for flashing")
    p.add_argument("target", help="reader, or an emulator number (1-4)")
    p.add_argument("-y", "--yes", action="store_true", help="don't ask first")

    args = ap.parse_args(argv)
    if not args.command:
        ap.print_help()
        return 2
    if args.command in ("stats", "tui"):
        return report.run(args, interactive=args.command == "tui")
    if args.command == "daemon":
        from . import daemon
        return daemon.main(args.verbose)
    try:
        with ipc.Client(timeout=15) as client:
            return DEVICE_COMMANDS[args.command](args, client)
    except ipc.DaemonError as e:
        print(f"sumi {args.command}: {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
