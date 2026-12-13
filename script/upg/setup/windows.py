from pathlib import Path

from upg._toolchain.common import base_ubt_env
from utility import execute

from .common import extract_release_dependencies, patch_gitdeps, setup_is_current

__all__ = ["setup"]


def setup(major: int, minor: int, patch: int, repo_root: Path, pat: str, env: dict[str, str] | None) -> None:
    version = (major, minor)
    if version < (4, 0):
        raise ValueError(f"Unhandled version {major}-{minor}-{patch}")

    marker = repo_root / ".setup"
    if setup_is_current(marker):
        return

    if version <= (4, 10):
        extract_release_dependencies(major, minor, patch, repo_root, pat)
    else:
        if (4, 11) <= version <= (5, 1):
            patch_gitdeps(major, minor, patch, repo_root)

        if major >= 5:
            env = base_ubt_env() | (env or {})
        execute([repo_root / "Setup.bat", "--force"], cwd=repo_root, addl_env=env)

    marker.write_text("", encoding="utf-8")
