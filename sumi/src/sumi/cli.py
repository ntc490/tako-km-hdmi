# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The `sumi` command (also `python -m sumi`).

    sumi stats [day|week|month|year]   the pedometer report
    sumi tui [view]                    browse the pedometer

The tray app is `sumi-ui`. No Qt here: the CLI installs and runs without it.
More subcommands arrive with the daemon (docs/plan-sumi-cli.md).
"""

import argparse
import sys

from . import report


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="sumi", description="Command line for the Tako KM switch. "
                                 "The tray app is sumi-ui.")
    sub = ap.add_subparsers(dest="command", metavar="command")

    p = sub.add_parser("stats", help="pedometer report (today by default)",
                       description="Keyboard pedometer report from Sumi's history.")
    report.add_args(p)
    p.set_defaults(func=lambda a: report.run(a, interactive=False))

    p = sub.add_parser("tui", help="browse the pedometer interactively",
                       description="Browse the pedometer: d/w/m/y, arrows, h, b, q.")
    report.add_args(p)
    p.set_defaults(func=lambda a: report.run(a, interactive=True))

    args = ap.parse_args(argv)
    if not args.command:
        ap.print_help()
        return 2
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
