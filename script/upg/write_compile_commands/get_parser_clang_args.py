import json
import re
import shlex
import subprocess
import sys
from pathlib import Path


def get_parser_clang_args(version: str, *, compile_commands: Path | None = None) -> list[str]:
    engine_version = version.partition("-")[0].split(".")[:2]
    if sys.platform == "win32" and (engine_version[0] == "4" or engine_version == ["5", "0"]):
        return ["/clang:-Wno-c++11-narrowing"]
    if sys.platform != "linux":
        return []

    clang_args = []
    if (len(engine_version) == 2 and engine_version[0] == "4"
            and engine_version[1].isdecimal() and int(engine_version[1]) <= 13):
        # TSubclassOf's serializer appears before UClass is complete in ObjectBase.h. (linux only)
        clang_args.append("-fdelayed-template-parsing")
    if compile_commands is None:
        return clang_args

    entry, = json.loads(compile_commands.read_text(encoding="utf-8"))
    command = entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])
    if any(argument.startswith("-fclang-abi-compat=") for argument in command[1:]): # Keep compat flag if set by Unreal
        return clang_args
    compiler = command[0]
    banner = subprocess.check_output([compiler, "--version"], cwd=entry["directory"], text=True)
    clang_version = re.search(r"\bclang version (\d+)\b", banner)
    if clang_version is None:
        raise ValueError(f"Could not determine the Clang version for {compiler!r}.")
    # Modern Clang ABI compatibility levels use the major release number.
    clang_args.append(f"-fclang-abi-compat={clang_version[1]}")
    return clang_args
