"""Build MetadataHarness with the host platform's UnrealBuildTool."""

import sys
from pathlib import Path

from . import linux, windows

__all__ = ["build"]


def build(major: int, minor: int, patch: int, unreal_dir: Path, uproject_file: Path, platform: str, config: str,
          inject_vars_script: Path | str | None = None) -> None:
    if sys.platform not in ("win32", "linux"):
        raise NotImplementedError(f"Unreal builds are unsupported on {sys.platform!r}.")

    implementation = windows if sys.platform == "win32" else linux
    implementation.build(major, minor, patch, unreal_dir, uproject_file, platform, config, inject_vars_script)
