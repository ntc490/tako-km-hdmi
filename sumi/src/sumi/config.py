# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Nathan Crapo
"""Sumi's optional config file, ~/.config/sumi/config.toml (see README)."""

import logging
import tomllib
from pathlib import Path

CONFIG = Path.home() / ".config" / "sumi" / "config.toml"


def load_config() -> dict:
    try:
        return tomllib.loads(CONFIG.read_text())
    except FileNotFoundError:
        return {}
    except tomllib.TOMLDecodeError as e:
        logging.warning("ignoring %s: %s", CONFIG, e)
        return {}


def host_name(config: dict, index: int) -> str:
    """Name for a host index (0-based), from [hosts] (keyed 1-based)."""
    return config.get("hosts", {}).get(str(index + 1), f"host {index + 1}")
