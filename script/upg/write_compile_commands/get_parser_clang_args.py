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
    if sys.platform == "linux" and compile_commands is not None:
        entry, = json.loads(compile_commands.read_text(encoding="utf-8"))
        command = entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])
        if any(argument.startswith("-fclang-abi-compat=") for argument in command[1:]): #keep compat arg if it already exists
            return []
        compiler = command[0]
        banner = subprocess.check_output([compiler, "--version"], cwd=entry["directory"], text=True)
        clang_version = re.search(r"\bclang version (\d+)\b", banner)
        if clang_version is None:
            raise ValueError(f"Could not determine the Clang version for {compiler!r}.")
        # Modern Clang ABI compatibility levels use the major release number.
        return [f"-fclang-abi-compat={clang_version[1]}"]
    return []
