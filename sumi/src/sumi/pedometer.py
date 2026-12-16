# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Keyboard pedometer history, from the counts the Tako reader keeps.

The reader counts key presses and clicks per computer (never which keys) in
minutes since it booted, tagged with a random boot id. It has no clock and
keeps only 24 h. Sumi turns minutes into wall time and keeps the history here,
in SQLite, so every computer running Sumi has a full record for the times it
was running. Copies on different computers aren't synced; each is complete on
its own because the reader counts the whole desk.
"""

import bisect
import datetime
import os
import sqlite3
import struct
import sys
import time

from . import proto


def data_dir() -> str:
    if os.environ.get("SUMI_DATA_DIR"):
        return os.environ["SUMI_DATA_DIR"]
    if sys.platform == "darwin":
        return os.path.expanduser("~/Library/Application Support/Sumi")
    return os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "sumi")


class Pedometer:
    RING_MIN = 1440                 # minutes the reader keeps

    def __init__(self, path: str | None = None):
        path = path or os.path.join(data_dir(), "pedometer.db")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self.db = sqlite3.connect(path)
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS boots (boot INTEGER PRIMARY KEY, t0 REAL NOT NULL);
            CREATE TABLE IF NOT EXISTS minutes (
                boot INTEGER, minute INTEGER, host INTEGER,
                keys INTEGER, clicks INTEGER, start REAL,
                PRIMARY KEY (boot, minute, host));
            CREATE INDEX IF NOT EXISTS minutes_start ON minutes (start);
            -- minutes of each boot Sumi has seen (could fetch), so reports can
            -- tell "no data" from "no typing"
            CREATE TABLE IF NOT EXISTS seen (boot INTEGER PRIMARY KEY, first INTEGER, last INTEGER);
        """)
        self.boot = None            # the reader's current boot id
        self.minute = 0             # its current minute
        self.totals = {}            # host -> (keys, clicks, wheel, motion) since it booted
        self._coverage = None       # cached coverage() spans

    # ---- messages from the reader -------------------------------------------------
    def on_stats(self, p: bytes, now: float | None = None) -> bool:
        """STATS. True when this is the first part of a fresh poll (time to ask
        for history)."""
        if len(p) < 14:
            return False
        boot, minute, uptime, first, n = struct.unpack_from("<IIIBB", p)
        for i in range(n):
            if 14 + (i + 1) * 16 <= len(p):
                self.totals[first + i] = struct.unpack_from("<IIII", p, 14 + i * 16)
        if first != 0:
            return False
        now = time.time() if now is None else now
        self.boot, self.minute = boot, minute
        # minute 0 started at about now - uptime; keep the first estimate per boot
        self.db.execute("INSERT OR IGNORE INTO boots VALUES (?, ?)", (boot, now - uptime))
        self.db.execute(
            "INSERT INTO seen VALUES (?, ?, ?) ON CONFLICT (boot) DO UPDATE SET "
            "first = MIN(first, excluded.first), last = MAX(last, excluded.last)",
            (boot, max(0, minute - (self.RING_MIN - 1)), minute))
        self.db.commit()
        self._coverage = None
        return True

    def history_from(self) -> int:
        """Minute to ask history from: the last one stored (it may have been
        partial), or as far back as the reader keeps."""
        row = self.db.execute("SELECT MAX(minute) FROM minutes WHERE boot = ?", (self.boot,)).fetchone()
        oldest = max(0, self.minute - (self.RING_MIN - 1))
        return max(oldest, row[0]) if row and row[0] is not None else oldest

    def on_history(self, p: bytes) -> None:
        if len(p) < 6:
            return
        boot, flags, n = struct.unpack_from("<IBB", p)
        row = self.db.execute("SELECT t0 FROM boots WHERE boot = ?", (boot,)).fetchone()
        if not row:
            return                  # no STATS for this boot yet: it comes next poll
        t0 = row[0]
        rows = []
        for i in range(n):
            off = 6 + i * proto.HIST_ENTRY
            if off + proto.HIST_ENTRY > len(p):
                break
            minute, host, keys, clicks = struct.unpack_from("<IBHH", p, off)
            rows.append((boot, minute, host, keys, clicks, t0 + minute * 60))
        self.db.executemany("INSERT OR REPLACE INTO minutes VALUES (?, ?, ?, ?, ?, ?)", rows)
        self.db.commit()

    # ---- summaries ----------------------------------------------------------------
    def day(self, when: datetime.date | None = None) -> dict:
        """{"keys", "clicks", "active_min", "hosts": {host: (keys, clicks)}} for a local day."""
        when = when or datetime.date.today()
        start = datetime.datetime.combine(when, datetime.time()).timestamp()
        end = start + 86400
        keys, clicks = self.db.execute(
            "SELECT COALESCE(SUM(keys), 0), COALESCE(SUM(clicks), 0) FROM minutes "
            "WHERE start >= ? AND start < ?", (start, end)).fetchone()
        active = self.db.execute(
            "SELECT COUNT(*) FROM (SELECT DISTINCT boot, minute FROM minutes "
            "WHERE start >= ? AND start < ? AND keys + clicks > 0)", (start, end)).fetchone()[0]
        hosts = {h: (k, c) for h, k, c in self.db.execute(
            "SELECT host, SUM(keys), SUM(clicks) FROM minutes WHERE start >= ? AND start < ? "
            "GROUP BY host ORDER BY host", (start, end))}
        return {"keys": keys, "clicks": clicks, "active_min": active, "hosts": hosts}


    # ---- ranges, for reports --------------------------------------------------------
    def coverage(self) -> list[tuple[float, float]]:
        """Wall-time spans Sumi has history for, merged. Outside them a quiet
        stretch means nothing was recorded, not that nothing was typed."""
        if self._coverage is None:
            rows = self.db.execute("""
                SELECT b.t0, COALESCE(s.first, m.lo), COALESCE(s.last, m.hi)
                FROM boots b LEFT JOIN seen s USING (boot)
                LEFT JOIN (SELECT boot, MIN(minute) lo, MAX(minute) hi
                           FROM minutes GROUP BY boot) m USING (boot)""").fetchall()
            spans = sorted((t0 + lo * 60, t0 + (hi + 1) * 60) for t0, lo, hi in rows if lo is not None)
            merged = []
            for a, b in spans:
                if merged and a <= merged[-1][1] + 120:
                    merged[-1] = (merged[-1][0], max(merged[-1][1], b))
                else:
                    merged.append((a, b))
            self._coverage = merged
        return self._coverage

    def covered(self, start: float, end: float) -> bool:
        return any(a < end and b > start for a, b in self.coverage())

    def series(self, edges: list[float]) -> list[dict]:
        """Totals for each [edges[i], edges[i+1]): {"keys", "clicks", "active",
        "hosts": {host: [keys, clicks, active]}}. Active = minutes with any key
        or click (per host for the host split)."""
        out = [{"keys": 0, "clicks": 0, "active": 0, "hosts": {}} for _ in edges[:-1]]
        if len(edges) < 2:
            return out
        seen = [set() for _ in out]
        for boot, minute, host, keys, clicks, start in self.db.execute(
                "SELECT boot, minute, host, keys, clicks, start FROM minutes "
                "WHERE start >= ? AND start < ?", (edges[0], edges[-1])):
            i = bisect.bisect_right(edges, start) - 1
            if not 0 <= i < len(out):
                continue
            b = out[i]
            b["keys"] += keys
            b["clicks"] += clicks
            h = b["hosts"].setdefault(host, [0, 0, 0])
            h[0] += keys
            h[1] += clicks
            if keys + clicks:
                h[2] += 1
                if (boot, minute) not in seen[i]:
                    seen[i].add((boot, minute))
                    b["active"] += 1
        return out


if __name__ == "__main__":                  # python -m sumi.pedometer: same as sumi-stats week
    from .report import main
    main(["week"])
