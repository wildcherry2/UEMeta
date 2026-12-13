import re
import shutil
import subprocess
from pathlib import Path

from upg._toolchain.common import base_ubt_env
from upg._toolchain.linux import get_ubt_env
from upg._toolchain.linux_legacy_clang import install_legacy_linux_toolchain, legacy_linux_toolchain_bin
from utility import execute
from utility.execute import container_execution

from .common import extract_release_dependencies, patch_gitdeps, setup_is_current

__all__ = ["setup"]


def setup(major: int, minor: int, patch: int, repo_root: Path, pat: str, env: dict[str, str] | None) -> None:
    version = (major, minor)
    if version < (4, 0):
        raise ValueError(f"Unhandled version {major}-{minor}-{patch}")

    marker = repo_root / ".setup"
    if setup_is_current(marker):
        return
    if (4, 6) <= version <= (4, 10):
        raise NotImplementedError(f"UE {major}.{minor} dependency archives are available only for Windows.")

    if version <= (4, 5):
        extract_release_dependencies(major, minor, patch, repo_root, pat)
    else:
        _run_setup_script(major, minor, patch, repo_root, env)

    marker.write_text("", encoding="utf-8")


def _run_setup_script(major: int, minor: int, patch: int, repo_root: Path, env: dict[str, str] | None) -> None:
    version = (major, minor)
    if (4, 11) <= version <= (5, 1):
        patch_gitdeps(major, minor, patch, repo_root)

    if major == 4 and 11 <= minor <= 20 and container_execution.get() is None:
        _patch_ue420_linux_mono_packages(repo_root)
        if minor <= 19:
            _patch_legacy_linux_desktop_tools(repo_root)
            toolchain = legacy_linux_toolchain_bin(minor, repo_root)
            if toolchain is not None:
                install_legacy_linux_toolchain(toolchain)
                _patch_legacy_linux_toolchain_packages(repo_root)
                env = get_ubt_env(major, minor, repo_root) | (env or {})

    if major >= 5:
        env = base_ubt_env() | (env or {})
    args = [repo_root / "Setup.sh"]
    # Older Linux Setup.sh adds --prompt, which GitDependencies rejects with --force.
    if version >= (5, 1):
        args.append("--force")
    execute(args, cwd=repo_root, addl_env=env)


def _patch_ue420_linux_mono_packages(root: Path) -> None:
    if not shutil.which("apt-cache"):
        return
    package = subprocess.run(["apt-cache", "show", "mono-devel"], capture_output=True, text=True)
    if package.returncode or not re.search(r"^Depends:.*\bmono-libraries\b", package.stdout, re.MULTILINE):
        return

    script = root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    contents = script.read_text(encoding="utf-8")
    # Consolidated Mono packages supply these tools and assemblies via mono-devel.
    patched = re.sub(r'DEPS="[^"]*"',
                     lambda match: re.sub(r"\b(?:mono-xbuild|mono-dmcs|libmono-[\w.-]+)(?=\s)", "", match[0]),
                     contents)
    if patched != contents:
        script.write_text(patched, encoding="utf-8")


def _patch_legacy_linux_toolchain_packages(root: Path) -> None:
    script = root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    contents = script.read_text(encoding="utf-8")
    marker = "# Use the locally provisioned Epic Clang and LLD."
    if marker in contents:
        return
    loop = "    for DEP in $DEPS; do\n"
    if loop not in contents:
        raise ValueError(f"Could not locate the APT dependency loop in {script}")

    replacement = loop + f"      {marker}\n" '      case "$DEP" in clang-[0-9]*|lld-[0-9]*|llvm) continue ;; esac\n'
    script.write_text(contents.replace(loop, replacement, 1), encoding="utf-8")


def _patch_legacy_linux_desktop_tools(root: Path) -> None:
    script = root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    if not script.is_file():
        return
    contents = script.read_text(encoding="utf-8")
    # Desktop caches are optional on headless builders, where these tools may be absent.
    patched = re.sub(
        r"^([ \t]*)(update-(?:desktop|mime)-database)([ \t]+[^\n]+)$",
        lambda match: f"{match[1]}if command -v {match[2]} >/dev/null 2>&1; then {match[2]}{match[3]}; fi",
        contents,
        flags=re.MULTILINE,
    )
    if patched != contents:
        script.write_text(patched, encoding="utf-8")
