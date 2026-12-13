"""Write the compilation database for MetadataAnalysis.cpp."""

import sys
from pathlib import Path

from . import linux, windows

__all__ = ["write_compile_commands"]


def write_compile_commands(major: int, minor: int, unreal_repo: Path, uproject: Path, platform: str, config: str, *,
                           inject_vars_script: Path | str | None = None) -> Path:
    if sys.platform not in ("win32", "linux"):
        raise NotImplementedError(f"Unreal compilation database generation is unsupported on {sys.platform!r}.")

    if sys.platform == "win32":
        return windows.write_compile_commands(major, minor, unreal_repo, uproject, platform, config,
                                              inject_vars_script=inject_vars_script)
    return linux.write_compile_commands(major, minor, unreal_repo, uproject, platform, config)
