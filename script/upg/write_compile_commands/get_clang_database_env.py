import os
import sys
from pathlib import Path

from upg.build.get_ubt_env import get_ubt_env
from utility import execute, ExecuteOutputOptions


def get_clang_database_env(major: int, minor: int, unreal_root: Path) -> dict[str, str]:
    env = get_ubt_env(major, minor, unreal_root=unreal_root) if sys.platform == "linux" else get_ubt_env()
    if (major, minor) != (5, 0) or sys.platform != "win32" or os.environ.get("LLVM_PATH"):
        return env

    # UE 5.0 probes the LLVM directory, while newer VS installs put clang-cl under LLVM/x64.
    program_files = os.environ.get("ProgramFiles(x86)")
    if not program_files:
        return env
    vswhere = Path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if vswhere.is_file():
        _, output = execute([vswhere, "-products", "*", "-find", r"VC\Tools\Llvm\x64\bin\clang-cl.exe"],
                            output=ExecuteOutputOptions.SILENT, raise_on_error=None)
        for line in output.splitlines():
            clang = Path(line.strip())
            if clang.is_file():
                env["LLVM_PATH"] = str(clang.parent.parent)
                break
    return env
