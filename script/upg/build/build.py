import logging
from pathlib import Path
from shlex import join as shell_join, quote as shell_quote

import sys

from upg.build.get_bundled_dotnet import get_bundled_dotnet
from upg.build.get_legacy_linux_toolchain import patch_legacy_linux_clang_compatibility, patch_legacy_linux_host_includes
from upg.build.get_ubt_args import get_ubt_args
from upg.build.get_ubt_env import get_ubt_env
from upg.build.get_ubt_path import get_ubt_path
from upg.build.get_vcvars_command import get_vcvars_command
from utility import execute, ExecuteOutputOptions
from utility.execute import container_execution


def build(major: int, minor: int, patch: int, unreal_dir: Path, uproject_file: Path, platform: str, config: str, inject_vars_script: Path):
    build_str = f"{major}{minor}{patch}{unreal_dir}{uproject_file}{platform}{config}{inject_vars_script}"
    container = container_execution.get()
    if container is not None:
        build_str += f"\ncontainer={container.container_id}"
    if (uproject_file.parent / ".build").exists():
        with open(uproject_file.parent / ".build", "r") as file:
            if file.read() == build_str:
                logging.info("Build already completed!")
                return

    ubt = get_ubt_path(major, unreal_dir)
    args = [str(ubt), *get_ubt_args(major, minor, uproject_file, platform, config)]
    if major >= 5:
        args.insert(0, str(get_bundled_dotnet(major, minor, unreal_dir)))
    env = get_ubt_env(major, minor, unreal_root=unreal_dir)
    if container is not None and major == 4 and minor <= 19:
        args.append("-NoUBTMakefiles")
    if sys.platform == "linux" and (major, minor) <= (4, 4):
        source = patch_legacy_linux_clang_compatibility(unreal_dir, minor=minor)
        if source.is_file() and (not ubt.is_file() or source.stat().st_mtime_ns > ubt.stat().st_mtime_ns):
            project = source.parent.parent / "UnrealBuildTool_Mono.csproj"
            if not project.is_file():
                project = project.with_name("UnrealBuildTool.csproj")
            execute(["xbuild", project, "/property:Configuration=Development", "/property:TargetFrameworkVersion=v4.0",
                     "/verbosity:quiet", "/nologo"], cwd=unreal_dir / "Engine", addl_env=env)
    if "UEMETA_LEGACY_LINUX_SYSROOT" in env:
        source = patch_legacy_linux_host_includes(unreal_dir)
        if source.is_file() and (not ubt.is_file() or source.stat().st_mtime_ns > ubt.stat().st_mtime_ns):
            project = unreal_dir / "Engine/Source/Programs/UnrealBuildTool/UnrealBuildTool.csproj"
            execute(["xbuild", project, "/property:Configuration=Development", "/verbosity:quiet", "/nologo"],
                    cwd=unreal_dir / "Engine", addl_env=env)
        # Existing action graphs may still reference the compiler without its sysroot wrapper.
        args.append("-NoUBTMakefiles")
    if sys.platform == "win32":
        command = get_vcvars_command(inject_vars_script, args)
        if major == 4 and minor <= 12:
            # These branches only record C++ commands in the XGE graph. Export before
            # building, while the compile actions are still pending.
            execute(f"{command} -XGEExport", shell=True, addl_env=env)
    else:
        if major == 4:
            args.insert(0, "mono")
        command = f"{shell_quote(str(inject_vars_script))} && {shell_join(args)}"

    execute(command,
            success_msg=f"Successfully ran UBT/UHT for branch {(major, minor, patch)}.",
            fail_msg=f"Failed to run UBT/UHT for branch {(major, minor, patch)}.",
            output=ExecuteOutputOptions.FILE | ExecuteOutputOptions.STDOUT,
            shell=True,
            addl_env=env)

    with open(uproject_file.parent / ".build", "w") as file:
        file.write(build_str)
