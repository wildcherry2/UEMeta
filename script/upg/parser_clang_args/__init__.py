"""Select Clang arguments for parsing metadata on the host."""

import sys
from pathlib import Path

from utility import parse_version

from . import linux, windows

__all__ = ["get_parser_clang_args"]


def get_parser_clang_args(version: str, *, compile_commands: Path | None = None) -> list[str]:
    if sys.platform not in ("win32", "linux"):
        return []

    engine_version = parse_version(version)
    if sys.platform == "win32":
        return windows.get_parser_clang_args(engine_version, compile_commands=compile_commands)
    return linux.get_parser_clang_args(engine_version, compile_commands=compile_commands)
