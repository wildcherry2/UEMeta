from pathlib import Path

from upg._toolchain.linux import get_ubt_env
from upg._toolchain.linux_legacy_clang import patch_legacy_linux_clang_compatibility
from utility import execute

from .common import write_harness_sources

__all__ = ["write_project_files"]


def write_project_files(major: int, minor: int, patch: int, unreal_root: Path, headers: list[str],
                        modules: list[str], inject_vars_script: Path | str | None, additional_project_statements: str) -> Path:
    version = (major, minor)
    if version < (4, 0):
        raise ValueError(f"Unsupported Unreal project version {major}.{minor}.{patch}.")

    uproject, marker_contents = write_harness_sources(major, minor, patch, unreal_root, headers, modules, additional_project_statements)
    if marker_contents is None:
        return uproject

    script = unreal_root / "GenerateProjectFiles.sh"
    args = [str(script), f"-project={uproject}", "-game"]
    if version <= (5, 1):
        # Older Linux UBT can dereference a missing compiler path in its VS Code generator.
        args.append("-Makefile")
    args.append("engine")

    if major == 4 and minor <= 5:
        _patch_legacy_linux_project_generator(unreal_root)
    if major == 4 and minor <= 4:
        patch_legacy_linux_clang_compatibility(unreal_root, minor=minor)

    env = None
    if major >= 5 or (major == 4 and minor <= 19):
        env = get_ubt_env(major, minor, unreal_root)
    execute(args, addl_env=env)

    (uproject.parent / ".proj").write_text(marker_contents)
    return uproject


def _patch_legacy_linux_project_generator(unreal_root: Path) -> None:
    script = unreal_root / "Engine/Build/BatchFiles/Linux/GenerateProjectFiles.sh"
    if not script.is_file():
        return
    contents = script.read_text(encoding="utf-8")
    # Xenial moved the .NET Framework 4.0 reference assemblies to a separate package.
    patched = contents.replace("libmono-corlib4.0-cil", "mono-reference-assemblies-4.0", 1)
    # Setup already extracted the release archives using the host's authenticated downloader.
    patched = patched.replace('\nif [ "$IS_GITHUB_BUILD" = true ]; then\n',
                              '\nif [ -f ../.setup ]; then\n'
                              '  echo "Using extracted release dependencies"\n'
                              'elif [ "$IS_GITHUB_BUILD" = true ]; then\n', 1)
    if patched != contents:
        script.write_text(patched, encoding="utf-8")
