# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The daemon's local socket: where it is, and a blocking client for the CLI.

JSON lines, one object per line, both ways:

    client -> daemon   {"id": 1, "cmd": "state"}
    daemon -> client   {"id": 1, "ok": true, "state": {...}}
                       {"id": 2, "ok": false, "error": "why"}
    daemon -> client   {"event": "state", "state": {...}}         (subscribed clients)
                       {"event": "notify", "title": "...", "text": "..."}

Commands: see Daemon.handle() in daemon.py.
"""

import json
import os
import socket
import sys
from pathlib import Path


def socket_path() -> Path:
    if os.environ.get("SUMI_SOCKET"):
        return Path(os.environ["SUMI_SOCKET"])
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Caches" / "sumi" / "sumi.sock"
    runtime = os.environ.get("XDG_RUNTIME_DIR") or f"/tmp/sumi-{os.getuid()}"
    return Path(runtime) / "sumi.sock"


class DaemonError(Exception):
    """The daemon refused a command, or isn't there; the message says why."""


class Client:
    """A blocking connection for one-shot commands (the CLI)."""

    def __init__(self, path: Path | None = None, timeout: float = 10.0):
        self.path = path or socket_path()
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        try:
            self.sock.connect(str(self.path))
        except OSError:
            self.sock.close()
            raise DaemonError("the Sumi daemon isn't running (start it: sumi daemon, "
                              "or its systemd / launchd service)") from None
        self.file = self.sock.makefile("rwb")
        self._id = 0

    def call(self, cmd: str, **args) -> dict:
        self._id += 1
        line = json.dumps({"id": self._id, "cmd": cmd, **args}) + "\n"
        try:
            self.file.write(line.encode())
            self.file.flush()
            while True:
                raw = self.file.readline()
                if not raw:
                    raise DaemonError("the Sumi daemon closed the connection")
                msg = json.loads(raw)
                if msg.get("id") == self._id:
                    break
        except socket.timeout:
            raise DaemonError("the Sumi daemon didn't answer in time") from None
        if not msg.get("ok"):
            raise DaemonError(msg.get("error", "refused"))
        return msg

    def close(self) -> None:
        try:
            self.file.close()
        finally:
            self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
