import json
import shlex
import subprocess
from pathlib import Path

from upg._toolchain.linux import get_clang_abi_compat_version

__all__ = ["get_parser_clang_args"]


def get_parser_clang_args(version: tuple[int, int, int], *, compile_commands: Path | None) -> list[str]:
    major, minor, _ = version
    clang_args = []
    if major == 4 and minor <= 13:
        # TSubclassOf's serializer appears before UClass is complete in ObjectBase.h.
        clang_args.append("-fdelayed-template-parsing")
    if compile_commands is None:
        return clang_args

    entry, = json.loads(compile_commands.read_text(encoding="utf-8"))
    command = entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])
    # Keep the ABI compatibility flag already present in the compile command.
    if any(argument.startswith("-fclang-abi-compat=") for argument in command[1:]):
        return clang_args
    compiler = command[0]
    banner = subprocess.check_output([compiler, "--version"], cwd=entry["directory"], text=True)
    abi = get_clang_abi_compat_version(banner, compiler)
    clang_args.append(f"-fclang-abi-compat={abi}")
    return clang_args
