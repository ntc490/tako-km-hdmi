# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Pedometer report: `sumi stats` and `sumi tui` (also `sumi-stats`).

    sumi stats                  today, hour by hour, vs. yesterday and the week
    sumi stats week             this week day by day, vs. last week
    sumi stats month            this month week by week, vs. last month
    sumi stats year             this year month by month, vs. last year
    sumi stats week --ago 1     last week (any view)
    sumi stats --hosts          add the split by computer
    sumi stats --bars clicks    bars for clicks or active time instead of keys
    sumi tui                    browse it: d/w/m/y, arrows, h, b, q

Reads the history Sumi keeps (pedometer.py); Sumi needn't be running. Plain
text, no Qt, so it works over SSH and the same on every platform. Stretches
Sumi never saw (it wasn't running for a day, or the reader rebooted before a
fetch) show as "no data", not as zero.
"""

import argparse
import datetime as dt
import sys
import time

from .config import host_name, load_config
from .pedometer import Pedometer

VIEWS = ("day", "week", "month", "year")
METRICS = ("keys", "clicks", "active")
BAR_W = 24
NUM_W = (9, 8, 12)                      # keys, clicks, active columns
LABEL_W = 25


# ---- periods ---------------------------------------------------------------------

def _ts(d: dt.date | dt.datetime) -> float:
    if not isinstance(d, dt.datetime):
        d = dt.datetime.combine(d, dt.time())
    return d.timestamp()


def _add_months(d: dt.date, n: int) -> dt.date:
    m = d.year * 12 + d.month - 1 + n
    return dt.date(m // 12, m % 12 + 1, 1)


def _day(d: dt.date) -> str:
    return f"{d:%a} {d.day} {d:%b}"


class Period:
    """One screen: a span cut into buckets (rows), and what it's compared with."""

    def __init__(self, view: str, ago: int, today: dt.date):
        self.view = view
        if view == "day":
            d = today - dt.timedelta(days=ago)
            self.start, self.end = d, d + dt.timedelta(days=1)
            self.title = "Today" if ago == 0 else "Yesterday" if ago == 1 else f"{d:%A} {d.day} {d:%B %Y}"
            base = dt.datetime.combine(d, dt.time())
            self.edges = [base + dt.timedelta(hours=h) for h in range(25)]
            self.labels = [f"{h:02d}:00" for h in range(24)]
            self.unit = "this day"
            prev = d - dt.timedelta(days=1)
            self.compare = [("Yesterday" if ago == 0 else "Day before", prev, d, False),
                            ("Same day last week", d - dt.timedelta(days=7), d - dt.timedelta(days=6), False),
                            ("7-day average", d - dt.timedelta(days=7), d, True)]
        elif view == "week":
            mon = today - dt.timedelta(days=today.weekday() + 7 * ago)
            self.start, self.end = mon, mon + dt.timedelta(days=7)
            self.title = ("This week" if ago == 0 else "Last week" if ago == 1 else "Week") + f" (from {_day(mon)})"
            days = [mon + dt.timedelta(days=i) for i in range(8)]
            self.edges, self.labels = days, [_day(x) for x in days[:-1]]
            self.unit = "week"
            self.compare = [("Week before", mon - dt.timedelta(days=7), mon, True),
                            ("4 weeks before", mon - dt.timedelta(days=28), mon, True)]
        elif view == "month":
            first = _add_months(today.replace(day=1), -ago)
            nxt = _add_months(first, 1)
            self.start, self.end = first, nxt
            self.title = f"{first:%B %Y}"
            edges, d = [first], first + dt.timedelta(days=7 - first.weekday())
            while d < nxt:
                edges.append(d)
                d += dt.timedelta(days=7)
            edges.append(nxt)
            self.edges = edges
            self.labels = [f"{a.day}–{(b - dt.timedelta(days=1)).day} {a:%b}" for a, b in zip(edges, edges[1:])]
            self.unit = "month"
            prev = _add_months(first, -1)
            self.compare = [(f"{prev:%B}", prev, first, True),
                            ("3 months before", _add_months(first, -3), first, True)]
        else:
            first = dt.date(today.year - ago, 1, 1)
            self.start, self.end = first, dt.date(first.year + 1, 1, 1)
            self.title = str(first.year)
            self.edges = [_add_months(first, i) for i in range(13)]
            self.labels = [f"{x:%B}" for x in self.edges[:-1]]
            self.unit = "year"
            self.compare = [(str(first.year - 1), dt.date(first.year - 1, 1, 1), first, True)]


# ---- numbers ---------------------------------------------------------------------

def _active(m: int) -> str:
    return f"{m // 60:,} h {m % 60:02d} m"


def _cols(keys, clicks, active) -> str:
    vals = (f"{round(keys):,}", f"{round(clicks):,}", _active(round(active)))
    return "".join(v.rjust(w) for v, w in zip(vals, NUM_W))


def _pct(cur: float, prev: float) -> str:
    if not prev:
        return ""
    return f"{(cur - prev) / prev * 100:+.0f}%"


def _bar(value: float, top: float, ascii_only: bool) -> str:
    if top <= 0 or value <= 0:
        return ""
    eighths = max(1, round(value / top * BAR_W * 8))
    if ascii_only:
        return "#" * max(1, eighths // 8)
    full, part = divmod(eighths, 8)
    return "█" * full + (" ▏▎▍▌▋▊▉"[part] if part else "")


def _metric(s: dict, metric: str) -> int:
    return s[metric]


def _covered_days(ped: Pedometer, a: dt.date, b: dt.date, today: dt.date) -> int:
    """Days in [a, b) up to today that Sumi has any history for."""
    n, d = 0, a
    while d < b and d <= today:
        if ped.covered(_ts(d), _ts(d + dt.timedelta(days=1))):
            n += 1
        d += dt.timedelta(days=1)
    return n


def _span(ped: Pedometer, a: dt.date, b: dt.date) -> dict:
    return ped.series([_ts(a), _ts(b)])[0]


# ---- rendering ---------------------------------------------------------------------

def render(ped: Pedometer, view: str = "day", ago: int = 0, hosts: bool = False,
           bars: str = "keys", config: dict | None = None, now: float | None = None,
           ascii_only: bool = False) -> list[str]:
    config = config or {}
    now = time.time() if now is None else now
    today = dt.date.fromtimestamp(now)
    p = Period(view, ago, today)
    edges = [_ts(e) for e in p.edges]
    rows = ped.series(edges)
    total = ped.series([edges[0], edges[-1]])[0]

    out = [p.title, ""]
    head = "".join(h.rjust(w) for h, w in zip(("keys", "clicks", "active"), NUM_W))
    out.append(" " * LABEL_W + head)

    shown = list(range(len(rows)))
    if view == "day":                   # just the hours with typing, and the gaps between
        busy = [i for i, r in enumerate(rows) if r["keys"] + r["clicks"]]
        shown = list(range(busy[0], busy[-1] + 1)) if busy else []
    top = max((_metric(rows[i], bars) for i in shown), default=0)
    for i in shown:
        r, a, b = rows[i], edges[i], edges[i + 1]
        label = p.labels[i].ljust(LABEL_W)
        if a > now:
            out.append(label.rstrip())
        elif not r["keys"] + r["clicks"] and not ped.covered(a, b):
            out.append(label + "no data".rjust(NUM_W[0]))
        else:
            out.append((label + _cols(r["keys"], r["clicks"], r["active"]) + "  "
                        + _bar(_metric(r, bars), top, ascii_only)).rstrip())
    if view == "day" and not shown:
        out.append("  no typing recorded" if ped.covered(edges[0], edges[-1]) else "  no data")

    out.append("")
    days = _covered_days(ped, p.start, p.end, today)
    cur = (total["keys"], total["clicks"], total["active"])
    out.append("Total".ljust(LABEL_W) + _cols(*cur))
    per_day = tuple(v / days for v in cur) if days else None
    if view != "day":
        out.append(f"  per day ({days} day{'s' * (days != 1)})".ljust(LABEL_W) + (_cols(*per_day) if per_day else "no data".rjust(NUM_W[0])))

    for label, a, b, daily in p.compare:
        s = _span(ped, a, b)
        n = _covered_days(ped, a, b, today)
        if not n:
            out.append(label.ljust(LABEL_W) + "no data".rjust(NUM_W[0]))
            continue
        vals = (s["keys"], s["clicks"], s["active"])
        if view == "day" and daily:     # 7-day average: a day's worth
            vals = tuple(v / n for v in vals)
            base, mine = vals, cur
        elif view == "day":
            base, mine = vals, cur
        else:                           # periods: compare per day, fair to a partial one
            base, mine = tuple(v / n for v in vals), per_day
            vals = base
            label = f"{label}, per day"
        pct = "  ".join(_pct(m, v).rjust(5) for m, v in zip(mine or (0, 0, 0), base)) if mine else ""
        out.append((label.ljust(LABEL_W) + _cols(*vals) + "  " + pct).rstrip())

    if hosts and total["hosts"]:
        out += ["", "By computer"]
        htop = max(v[METRICS.index(bars)] for v in total["hosts"].values())
        for h, (k, c, a) in sorted(total["hosts"].items()):
            share = f"{k / total['keys'] * 100:.0f}%" if total["keys"] else ""
            v = (k, c, a)[METRICS.index(bars)]
            out.append(f"  {host_name(config, h)}"[:LABEL_W].ljust(LABEL_W) + _cols(k, c, a) + "  "
                       + share.rjust(4) + " " + _bar(v, htop, ascii_only))
    return out


# ---- TUI ---------------------------------------------------------------------------

TUI_HELP = "d/w/m/y view  ←/→ older/newer  t now  h computers  b bars  q quit"


def tui(ped: Pedometer, view: str, ago: int, hosts: bool, bars: str, config: dict) -> None:
    import curses
    import locale
    locale.setlocale(locale.LC_ALL, "")

    def run(scr):
        nonlocal view, ago, hosts, bars
        curses.curs_set(0)
        scr.timeout(60_000)             # redraw every minute: Sumi keeps adding
        scroll = 0
        while True:
            ped._coverage = None
            lines = render(ped, view, ago, hosts, bars, config)
            h, w = scr.getmaxyx()
            scr.erase()
            body = h - 2
            scroll = max(0, min(scroll, len(lines) - body))
            for y, line in enumerate(lines[scroll:scroll + body]):
                attr = curses.A_BOLD if y + scroll == 0 else 0
                try:
                    scr.addnstr(y, 0, line, w - 1, attr)
                except curses.error:
                    pass
            status = f" {view} · bars: {bars} · {TUI_HELP}"
            try:
                scr.addnstr(h - 1, 0, status.ljust(w - 1), w - 1, curses.A_REVERSE)
            except curses.error:
                pass
            scr.refresh()
            k = scr.getch()
            if k == ord("q"):
                return
            if k in (ord("d"), ord("w"), ord("m"), ord("y")):
                view, ago, scroll = {"d": "day", "w": "week", "m": "month", "y": "year"}[chr(k)], 0, 0
            elif k in (curses.KEY_LEFT, ord("p"), ord("[")):
                ago += 1
            elif k in (curses.KEY_RIGHT, ord("n"), ord("]")):
                ago = max(0, ago - 1)
            elif k == ord("t"):
                ago = 0
            elif k == ord("h"):
                hosts = not hosts
            elif k == ord("b"):
                bars = METRICS[(METRICS.index(bars) + 1) % len(METRICS)]
            elif k in (curses.KEY_DOWN, ord("j")):
                scroll += 1
            elif k in (curses.KEY_UP, ord("k")):
                scroll = max(0, scroll - 1)

    curses.wrapper(run)


def add_args(ap: argparse.ArgumentParser) -> None:
    """The report's options, shared by `sumi stats`, `sumi tui` and `sumi-stats`."""
    ap.add_argument("view", nargs="?", default="day", choices=VIEWS + ("today",))
    ap.add_argument("--ago", type=int, default=0, metavar="N", help="N periods back (1 = yesterday / last week ...)")
    ap.add_argument("--hosts", action="store_true", help="split by computer")
    ap.add_argument("--bars", default="keys", choices=METRICS)
    ap.add_argument("--db", help="pedometer.db to read (default: Sumi's)")


def run(args: argparse.Namespace, interactive: bool) -> int:
    view = "day" if args.view == "today" else args.view
    ped = Pedometer(args.db)
    config = load_config()
    if interactive:
        tui(ped, view, max(0, args.ago), args.hosts, args.bars, config)
        return 0
    enc = (sys.stdout.encoding or "").lower()
    print("\n".join(render(ped, view, max(0, args.ago), args.hosts, args.bars, config,
                           ascii_only="utf" not in enc)))
    return 0


def main(argv: list[str] | None = None) -> int:
    """`sumi-stats`: kept as an alias of `sumi stats` / `sumi tui` for now."""
    ap = argparse.ArgumentParser(prog="sumi-stats", description="Keyboard pedometer report from Sumi's history "
                                 "(now `sumi stats` / `sumi tui`).")
    add_args(ap)
    ap.add_argument("--tui", action="store_true", help="browse interactively (`sumi tui`)")
    args = ap.parse_args(argv)
    return run(args, args.tui)


if __name__ == "__main__":
    sys.exit(main())
