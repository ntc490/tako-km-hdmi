# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""`sumi daemon`: the one process on this computer that talks to Tako.

It owns the USB link (link.py) and runs the core (core.py): the HELLO
heartbeat, Hyper+C / Hyper+V, keep-awake and lock time, the pedometer
history. Clients (sumi-ui, the `sumi` commands) talk to it over a local
socket (ipc.py). No Qt.

Notifications go to the clients that asked for them (the tray shows them);
with none connected, the daemon shows them itself (notify-send / osascript).
"""

import asyncio
import json
import logging
import os
import shutil
import signal
import subprocess
import sys

from . import ipc, proto
from .config import load_config
from .core import Core, Signal

log = logging.getLogger(__name__)


def desktop_notify(title: str, text: str) -> None:
    """Show a notification with no tray around."""
    try:
        if sys.platform == "darwin":
            script = f"display notification {json.dumps(text)} with title {json.dumps(title)}"
            subprocess.Popen(["osascript", "-e", script], stdin=subprocess.DEVNULL,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        elif shutil.which("notify-send"):
            subprocess.Popen(["notify-send", "--app-name=Sumi", "--expire-time=4000", title, text],
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, start_new_session=True)
    except OSError:
        log.exception("showing a notification")
    log.info("notify: %s: %s", title, text)


class Session:
    """One connected client."""

    def __init__(self, writer):
        self.writer = writer
        self.subscribed = False     # gets {"event": "state"} on every change
        self.notify = False         # shows notifications (the tray)

    def send(self, obj: dict) -> None:
        if not self.writer.is_closing():
            self.writer.write((json.dumps(obj) + "\n").encode())


class Daemon:
    def __init__(self, core: Core, path=None):
        self.core = core
        self.path = path or ipc.socket_path()
        self.sessions: set[Session] = set()
        self.server = None
        self._state_pending = False
        core.changed.connect(self._changed)
        core.notify.connect(self._notify)

    # ---- pushing to clients ---------------------------------------------------
    def _changed(self) -> None:
        # Coalesce bursts (a HOSTS and a DESK in the same moment) into one push.
        if not self._state_pending:
            self._state_pending = True
            self.core.loop.call_soon(self._push_state)

    def _push_state(self) -> None:
        self._state_pending = False
        subs = [s for s in self.sessions if s.subscribed]
        if subs:
            msg = {"event": "state", "state": self.core.snapshot()}
            for s in subs:
                s.send(msg)

    def _notify(self, title: str, text: str) -> None:
        shown = [s for s in self.sessions if s.notify]
        for s in shown:
            s.send({"event": "notify", "title": title, "text": text})
        if not shown:
            desktop_notify(title, text)

    # ---- serving ----------------------------------------------------------------
    async def start(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        if self.path.exists():
            try:
                ipc.Client(self.path, timeout=1).close()
            except ipc.DaemonError:
                self.path.unlink()              # a stale socket from a crash
            else:
                raise SystemExit(f"sumi daemon: already running ({self.path})")
        self.server = await asyncio.start_unix_server(self._serve, path=str(self.path))
        os.chmod(self.path, 0o600)
        log.info("listening on %s", self.path)

    async def stop(self) -> None:
        if self.server:
            self.server.close()
            for s in list(self.sessions):
                s.writer.close()
            await self.server.wait_closed()
        try:
            self.path.unlink()
        except FileNotFoundError:
            pass

    async def _serve(self, reader, writer) -> None:
        session = Session(writer)
        self.sessions.add(session)
        try:
            while line := await reader.readline():
                try:
                    req = json.loads(line)
                    rid = req.get("id")
                except ValueError:
                    session.send({"ok": False, "error": "not JSON"})
                    continue
                def reply(ok=True, rid=rid, **fields):
                    session.send({"id": rid, "ok": ok, **fields})
                try:
                    self.handle(session, req, reply)
                except Exception as e:          # a bad request mustn't take the daemon down
                    log.exception("handling %r", req)
                    reply(False, error=str(e))
                await writer.drain()
        except (ConnectionError, asyncio.IncompleteReadError):
            pass
        finally:
            self.sessions.discard(session)
            writer.close()

    def handle(self, session: Session, req: dict, reply) -> None:
        """One request. reply(ok, **fields) may be called later (pbcopy, pbpaste)."""
        c = self.core
        cmd = req.get("cmd")
        if cmd == "hello":                      # {"subscribe": bool, "notify": bool}
            session.subscribed = bool(req.get("subscribe"))
            session.notify = bool(req.get("notify"))
            return reply(state=c.snapshot())
        if cmd == "state":
            return reply(state=c.snapshot())
        if cmd in ("apply_mode", "relink", "set_awake", "set_sound", "clear_slot",
                   "bootloader", "poll_stats") and not c.connected:
            return reply(False, error="not connected to Tako")
        if cmd == "apply_mode":
            mode = int(req["mode"])
            if not 0 <= mode < len(proto.MODES):
                return reply(False, error=f"no mode {mode}")
            c.apply_mode(mode)
        elif cmd == "relink":
            c.relink()
        elif cmd == "set_awake":
            c.set_awake(int(req["host"]), bool(req["on"]))
        elif cmd == "set_sound":
            c.set_sound(bool(req["on"]))
        elif cmd == "clear_slot":
            c.clear_slot()
        elif cmd == "bootloader":
            c.bootloader(int(req["target"]))
        elif cmd == "poll_stats":
            c.poll_stats()
        elif cmd == "pbcopy":
            if not (c.connected and c.host is not None):
                return reply(False, error="not connected to Tako")
            if not c.is_active_host():
                return reply(False, error="this computer isn't the active host "
                             "(switch the keyboard here first)")
            text = req.get("text")
            if not isinstance(text, str) or not text:
                return reply(False, error="nothing to copy")
            return c.upload_text(text, lambda ok, msg: reply(ok, message=msg) if ok
                                 else reply(False, error=msg))
        elif cmd in QUERIES:                    # one request to the reader, parsed replies
            key, parse = QUERIES[cmd]
            def done(parts, err):
                if err:
                    return reply(False, error=err)
                reply(result=parse(b"".join(parts) if cmd != "diag" else parts))
            return c.request(key, done=done)
        elif cmd == "pbpaste":
            return c.fetch_text(lambda text, err: reply(text=text) if err is None
                                else reply(False, error=err))
        else:
            return reply(False, error=f"unknown command {cmd!r}")
        reply()


def _diag(parts):
    rows = [r for p in parts for r in proto.parse_diag(p)]
    return [{"source": "reader" if src == proto.DIAG_SRC_READER else f"emulator {src + 1}",
             "counter": name, "value": val} for src, name, val in rows]


QUERIES = {
    "diag": (proto.DIAG_COUNTERS, _diag),
    "hid": (proto.HID_LIST, lambda p: [vars(i) for i in proto.parse_hid_list(p)]),
    "emulators": (proto.EMULATORS, lambda p: [dict(vars(e), version=e.version)
                                              for e in proto.parse_emulators(p)]),
}


class LoopLink:
    """The link as Core sees it: HidLink's signals fire on its reader thread;
    these fire on the asyncio loop. Core runs only there (its pedometer's SQLite
    connection, timers and sessions are the loop's)."""

    def __init__(self, link, loop):
        self._link = link
        self.message, self.connected = Signal(), Signal()
        link.message.connect(lambda m: loop.call_soon_threadsafe(self.message.emit, m))
        link.connected.connect(lambda up: loop.call_soon_threadsafe(self.connected.emit, up))

    def send(self, report: bytes) -> None:
        self._link.send(report)

    def send_many(self, reports) -> None:
        self._link.send_many(reports)


def main(verbose: bool = False) -> int:
    logging.basicConfig(level=logging.DEBUG if verbose else logging.INFO,
                        format="%(asctime)s %(name)s: %(message)s", datefmt="%H:%M:%S")
    from .link import HidLink               # hidapi: only the daemon needs it

    async def run() -> None:
        loop = asyncio.get_running_loop()
        link = HidLink()
        core = Core(LoopLink(link, loop), load_config(), loop)
        daemon = Daemon(core)
        await daemon.start()
        stop = asyncio.Event()
        for sig in (signal.SIGINT, signal.SIGTERM):
            loop.add_signal_handler(sig, stop.set)
        link.start()
        await stop.wait()
        log.info("stopping")
        await daemon.stop()
        await loop.run_in_executor(None, link.stop)

    asyncio.run(run())
    return 0
