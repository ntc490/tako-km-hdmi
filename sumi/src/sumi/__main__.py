# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""`python -m sumi`: the `sumi` command (cli.py). The tray app is `sumi-ui`."""

import sys

from .cli import main

sys.exit(main())
