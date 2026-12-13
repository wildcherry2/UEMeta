from pathlib import Path
from shlex import join as shell_join, quote as shell_quote

from upg._toolchain.common import get_ubt_path
from upg._toolchain.linux import get_bundled_dotnet, get_ubt_env
from upg._toolchain.linux_legacy_clang import patch_legacy_linux_clang_compatibility, patch_legacy_linux_host_includes
from utility import execute
from utility.execute import container_execution

from .common import base_ubt_args, build_is_current, build_marker_text, run_ubt

__all__ = ["build"]


def build(major: int, minor: int, patch: int, unreal_dir: Path, uproject_file: Path, platform: str, config: str,
          inject_vars_script: Path | str | None = None) -> None:
    if (major, minor) < (4, 0):
        raise ValueError(f"Unsupported Unreal build version {major}.{minor}.{patch}.")

    version = (major, minor, patch)
    container = container_execution.get()
    marker = uproject_file.parent / ".build"
    marker_contents = build_marker_text(version, unreal_dir, uproject_file, platform, config, inject_vars_script)
    if container is not None:
        marker_contents += f"\ncontainer={container.container_id}"
    if build_is_current(marker, marker_contents):
        return

    ubt = get_ubt_path(major, unreal_dir)
    args = [str(ubt), *base_ubt_args(uproject_file, platform, config)]
    if major == 4:
        args.insert(0, "mono")
    elif major >= 5:
        args.insert(0, str(get_bundled_dotnet(major, minor, unreal_dir)))
        # UE 5.0–5.1 use the full target triple as the SDK directory name.
        if (major, minor) >= (5, 2):
            args.append("-architecture=x64")
        if major == 5 and minor <= 5:
            # UBA can hide generated ISPC headers from Linux compile actions.
            args.extend(["-NoUBA", "-NoUBALocal"])

    env = get_ubt_env(major, minor, unreal_dir)
    if major == 4 and minor <= 4:
        _rebuild_patched_legacy_ubt(minor, unreal_dir, ubt, env)

    if major == 4 and minor <= 19:
        if container is not None:
            args.append("-NoUBTMakefiles")
        elif "UEMETA_LEGACY_LINUX_SYSROOT" in env:
            _rebuild_ubt_for_sdk(unreal_dir, ubt, env)
            # Cached action graphs may still reference the compiler without its sysroot wrapper.
            args.append("-NoUBTMakefiles")

    command = shell_join(args)
    if inject_vars_script is not None:
        command = f"{shell_quote(str(inject_vars_script))} && {command}"
    run_ubt(command, version, env)
    marker.write_text(marker_contents)


def _rebuild_patched_legacy_ubt(minor: int, unreal_dir: Path, ubt: Path, env: dict[str, str]) -> None:
    source = patch_legacy_linux_clang_compatibility(unreal_dir, minor=minor)
    if _ubt_needs_rebuild(ubt, source):
        project = source.parent.parent / "UnrealBuildTool_Mono.csproj"
        if not project.is_file():
            project = project.with_name("UnrealBuildTool.csproj")
        execute(["xbuild", project, "/property:Configuration=Development", "/property:TargetFrameworkVersion=v4.0",
                 "/verbosity:quiet", "/nologo"], cwd=unreal_dir / "Engine", addl_env=env)


def _rebuild_ubt_for_sdk(unreal_dir: Path, ubt: Path, env: dict[str, str]) -> None:
    source = patch_legacy_linux_host_includes(unreal_dir)
    if _ubt_needs_rebuild(ubt, source):
        project = unreal_dir / "Engine/Source/Programs/UnrealBuildTool/UnrealBuildTool.csproj"
        execute(["xbuild", project, "/property:Configuration=Development", "/verbosity:quiet", "/nologo"],
                cwd=unreal_dir / "Engine", addl_env=env)


def _ubt_needs_rebuild(ubt: Path, source: Path) -> bool:
    return source.is_file() and (not ubt.is_file() or source.stat().st_mtime_ns > ubt.stat().st_mtime_ns)
