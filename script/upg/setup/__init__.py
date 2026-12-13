"""Provision dependencies for the Unreal Engine checkout."""

import sys
from pathlib import Path

from . import linux, windows

__all__ = ["setup"]


def setup(major: int, minor: int, patch: int, repo_root: Path, pat: str,
          env: dict[str, str] | None = None) -> None:
    if sys.platform not in ("win32", "linux"):
        raise NotImplementedError(f"Unreal setup is unsupported on {sys.platform!r}.")

    implementation = windows if sys.platform == "win32" else linux
    implementation.setup(major, minor, patch, repo_root, pat, env)
