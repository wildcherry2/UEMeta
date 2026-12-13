from pathlib import Path

from upg._toolchain.common import get_ubt_path
from upg._toolchain.windows import get_bundled_dotnet, get_ubt_env, get_windows_command
from utility import execute

from .common import base_ubt_args, build_is_current, build_marker_text, run_ubt

__all__ = ["build"]


def build(major: int, minor: int, patch: int, unreal_dir: Path, uproject_file: Path, platform: str, config: str,
          inject_vars_script: Path | str | None = None) -> None:
    if (major, minor) < (4, 0):
        raise ValueError(f"Unsupported Unreal build version {major}.{minor}.{patch}.")

    version = (major, minor, patch)
    marker = uproject_file.parent / ".build"
    marker_contents = build_marker_text(version, unreal_dir, uproject_file, platform, config, inject_vars_script)
    if build_is_current(marker, marker_contents):
        return

    ubt = get_ubt_path(major, unreal_dir)
    args = [str(ubt), *base_ubt_args(uproject_file, platform, config)]
    if major == 4:
        if 6 <= minor <= 10:
            args.extend(["-NoPCH", "-NoSharedPCH"])
        if minor == 9:
            args.append("-2013")
        elif 10 <= minor <= 19:
            args.append("-2015")
    elif major >= 5:
        args.insert(0, str(get_bundled_dotnet(major, minor, unreal_dir)))
        args.append("-architecture=x64")
        if major == 5 and minor <= 2:
            args.extend(["-CompilerVersion=14.29.30159", "-Compiler=VisualStudio2022"])

    env = get_ubt_env(major, minor)
    command = get_windows_command(args, inject_vars_script)
    if major == 4 and minor <= 12:
        # These branches record C++ commands in the XGE graph. Export it while compile actions are pending.
        execute(f"{command} -XGEExport", shell=True, addl_env=env)
    run_ubt(command, version, env)
    marker.write_text(marker_contents)
