# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""How long this computer takes to lock when idle.

Tako's emulator keeps a computer awake only until just before it would lock,
so it needs the real value. Order: the config's [keep_awake] lock_minutes,
then the OS's own settings, else None (the emulator keeps its 5 min default).
"""

import glob
import logging
import os
import re
import subprocess
import sys

log = logging.getLogger(__name__)

LOCK_WORDS = ("lock", "suspend", "hibernate")     # commands that end with a locked screen


def _run(*cmd) -> str:
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=3)
        return r.stdout + r.stderr
    except (OSError, subprocess.SubprocessError):
        return ""


# ---- Linux -----------------------------------------------------------------------
def hypridle_timeout(text: str) -> int | None:
    """Shortest listener timeout whose on-timeout locks or suspends."""
    best = None
    for block in re.findall(r"listener\s*\{(.*?)\}", text, re.S):
        t = re.search(r"^\s*timeout\s*=\s*(\d+)", block, re.M)
        cmd = re.search(r"^\s*on-timeout\s*=\s*(.+)$", block, re.M)
        if t and cmd and any(w in cmd.group(1) for w in LOCK_WORDS):
            best = min(best or 10**9, int(t.group(1)))
    return best


def swayidle_timeout(argv: list[str]) -> int | None:
    """Shortest `timeout N 'cmd'` in a swayidle command line that locks or suspends."""
    best = None
    for i, a in enumerate(argv[:-2]):
        if a == "timeout" and argv[i + 1].isdigit() and any(w in argv[i + 2] for w in LOCK_WORDS):
            best = min(best or 10**9, int(argv[i + 1]))
    return best


def _proc_cmdlines():
    for path in glob.glob("/proc/[0-9]*/cmdline"):
        try:
            with open(path, "rb") as f:
                argv = [a.decode(errors="replace") for a in f.read().split(b"\0") if a]
        except OSError:
            continue
        if argv:
            yield argv


def linux() -> tuple[int | None, str]:
    for argv in _proc_cmdlines():
        name = os.path.basename(argv[0])
        if name == "hypridle":
            conf = os.path.expanduser("~/.config/hypr/hypridle.conf")
            if "-c" in argv[:-1]:
                conf = os.path.expanduser(argv[argv.index("-c") + 1])
            try:
                t = hypridle_timeout(open(conf).read())
            except OSError:
                t = None
            if t:
                return t, "hypridle"
        elif name == "swayidle":
            t = swayidle_timeout(argv)
            if t:
                return t, "swayidle"
    return None, ""


# ---- macOS -----------------------------------------------------------------------
def mac_parse(screensaver_idle: str, managed_idle: str, pmset: str, screenlock: str) -> int | None:
    """Idle seconds until the screen locks, from the outputs of:
    defaults -currentHost read com.apple.screensaver idleTime
    defaults read "/Library/Managed Preferences/com.apple.screensaver" idleTime
    pmset -g
    sysadminctl -screenLock status
    The screen saver or display sleep starts first, then the password delay."""
    starts = []
    for text in (screensaver_idle, managed_idle):
        m = re.search(r"^\s*(\d+)\s*$", text, re.M)
        if m and int(m.group(1)) > 0:
            starts.append(int(m.group(1)))
    for key in ("displaysleep", "sleep"):
        m = re.search(rf"^\s*{key}\s+(\d+)", pmset, re.M)
        if m and int(m.group(1)) > 0:
            starts.append(int(m.group(1)) * 60)
    if not starts or re.search(r"screenLock is off", screenlock):
        return None
    m = re.search(r"screenLock delay is (\d+) seconds", screenlock)
    if "immediate" in screenlock:
        delay = 0
    else:
        delay = int(m.group(1)) if m else 0
    return min(starts) + delay


def mac() -> tuple[int | None, str]:
    t = mac_parse(_run("defaults", "-currentHost", "read", "com.apple.screensaver", "idleTime"),
                  _run("defaults", "read", "/Library/Managed Preferences/com.apple.screensaver",
                       "idleTime"),
                  _run("pmset", "-g"),
                  _run("sysadminctl", "-screenLock", "status"))
    return t, "macOS settings" if t else ""


# ---- entry ------------------------------------------------------------------------
def detect(config: dict) -> tuple[int | None, str]:
    """(seconds, where it came from), or (None, "") to keep Tako's default."""
    minutes = config.get("keep_awake", {}).get("lock_minutes")
    if isinstance(minutes, (int, float)) and minutes > 0:
        return int(minutes * 60), "Sumi config"
    try:
        return mac() if sys.platform == "darwin" else linux()
    except Exception:                       # never let detection take the app down
        log.exception("lock time detection failed")
        return None, ""


if __name__ == "__main__":                  # python -m sumi.locktime
    print(detect({}))

