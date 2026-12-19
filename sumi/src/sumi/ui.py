# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""The tray app: the `sumi-ui` script. A client of the daemon (`sumi daemon`),
which has to be running for it to show anything but "not running".

Config (optional): ~/.config/sumi/config.toml
    [hosts]                 # names for Tako's host numbers (Hyper+H 1..4)
    1 = "ThinkPad"
    [paste]                 # app id -> chord, on top of the built-in table
    "org.kde.konsole" = "ctrl+shift+v"
"""

import argparse
import logging
import os
import signal
import socket
import sys
import threading

from PySide6.QtCore import QSocketNotifier
from PySide6.QtWidgets import QApplication, QSystemTrayIcon

from . import theme
from .config import load_config
from .remote import RemoteSumi
from .tray import Tray

def quit_on_signals(app) -> None:
    """Ctrl+C / SIGTERM quit cleanly; a second one, or a hung shutdown, exits hard.

    Python only runs signal handlers when the interpreter gets control, which
    Qt's event loop may not give it. The wakeup fd makes the loop wake on any
    signal, so the handler runs at once.
    """
    rsock, wsock = socket.socketpair()
    rsock.setblocking(False)
    wsock.setblocking(False)
    signal.set_wakeup_fd(wsock.fileno())
    notifier = QSocketNotifier(rsock.fileno(), QSocketNotifier.Read, app)
    notifier.activated.connect(lambda *_: rsock.recv(64))
    app._signal_socks = (rsock, wsock, notifier)          # keep them alive

    def handler(signum, frame):
        if getattr(app, "_quitting", False):
            os._exit(130)
        app._quitting = True
        logging.info("%s: quitting", signal.Signals(signum).name)
        app.quit()
        watchdog = threading.Timer(3.0, lambda: os._exit(130))   # if shutdown hangs
        watchdog.daemon = True
        watchdog.start()

    signal.signal(signal.SIGINT, handler)
    signal.signal(signal.SIGTERM, handler)


def main() -> int:
    ap = argparse.ArgumentParser(prog="sumi-ui", description="Tray app for the Tako KM switch")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(name)s: %(message)s", datefmt="%H:%M:%S")

    config = load_config()
    if sys.platform.startswith("linux"):
        # Qt only reads the desktop's dark/light setting (the portal's
        # color-scheme) through this theme plugin, which compositors like Niri
        # don't select. With it, Sumi follows the system, live.
        os.environ.setdefault("QT_QPA_PLATFORMTHEME", "xdgdesktopportal")
    app = QApplication(sys.argv)
    theme.apply(app, config)
    app.setApplicationName("Sumi")
    app.setDesktopFileName("sumi")          # Wayland app id: the Niri rule for the popover
    app.setQuitOnLastWindowClosed(False)
    quit_on_signals(app)

    if not QSystemTrayIcon.isSystemTrayAvailable():
        logging.warning("no system tray found (Waybar needs a \"tray\" module); "
                        "running without an icon")

    sumi = RemoteSumi(config)
    tray = Tray(sumi)  # noqa: F841 (kept alive)
    sumi.connect_daemon()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
