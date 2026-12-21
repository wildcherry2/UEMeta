"""Write MetadataHarness sources and generate its Unreal project files."""

import sys
from pathlib import Path

from . import linux, windows

__all__ = ["write_project_files"]


def write_project_files(major: int, minor: int, patch: int, unreal_root: Path, headers: list[str],
                        modules: list[str], inject_vars_script: Path | str | None = None, additional_project_statements: str = "") -> Path:
    if sys.platform not in ("win32", "linux"):
        raise NotImplementedError(f"Unreal project generation is unsupported on {sys.platform!r}.")

    implementation = windows if sys.platform == "win32" else linux
    return implementation.write_project_files(major, minor, patch, unreal_root, headers, modules, inject_vars_script, additional_project_statements)
