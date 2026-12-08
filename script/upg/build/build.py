import logging
import os
from pathlib import Path
from shlex import join as shell_join, quote as shell_quote
from subprocess import list2cmdline

import sys

from upg.build.get_bundled_dotnet import get_bundled_dotnet
from upg.build.get_ubt_args import get_ubt_args
from upg.build.get_ubt_env import get_ubt_env
from upg.build.get_ubt_path import get_ubt_path
from utility import execute, ExecuteOutputOptions


def build(major: int, minor: int, patch: int, unreal_dir: Path, uproject_file: Path, platform: str, config: str, inject_vars_script: Path):
    build_str = f"{major}{minor}{patch}{unreal_dir}{uproject_file}{platform}{config}{inject_vars_script}"
    if (uproject_file.parent / ".build").exists():
        with open(uproject_file.parent / ".build", "r") as file:
            if file.read() == build_str:
                logging.info("Build already completed!")
                return

    dotnet = get_bundled_dotnet(major, minor, patch, unreal_dir)
    ubt = get_ubt_path(major, unreal_dir)
    args = [str(dotnet), str(ubt), *get_ubt_args(major, minor, uproject_file, platform, config)]
    env = get_ubt_env()
    if sys.platform == "win32":
        if (major, minor) == (5, 0):
            # The separate UnrealHeaderTool target inherits the MSVC environment.
            define = "/DNTDDI_WIN10_GE=0x0A000010"
            cl_flags = os.environ.get("CL", "")
            if define.lower() not in cl_flags.lower():
                env["CL"] = f"{cl_flags} {define}".strip()

        # CALL keeps the batch script's environment available to the build command.
        setup_command = list2cmdline([str(inject_vars_script), "x64"])
        command = f"call {setup_command} && {list2cmdline(args)}"
    else:
        command = f"{shell_quote(str(inject_vars_script))} && {shell_join(args)}"

    execute(command,
            success_msg=f"Successfully ran UBT/UHT for branch {(major, minor, patch)}.",
            fail_msg=f"Failed to run UBT/UHT for branch {(major, minor, patch)}.",
            output=ExecuteOutputOptions.FILE | ExecuteOutputOptions.STDOUT,
            shell=True,
            addl_env=env)

    with open(uproject_file.parent / ".build", "w") as file:
        file.write(build_str)
