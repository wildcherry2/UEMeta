from pathlib import Path
from subprocess import list2cmdline


def get_vcvars_command(vcvarsall: Path, args: list[str]) -> str:
    if not vcvarsall.is_file():
        raise FileNotFoundError(f"Visual Studio environment script not found at {vcvarsall}")
    # CALL leaves the environment available for the next command in cmd.exe.
    return f"call {list2cmdline([str(vcvarsall), 'x64'])} && {list2cmdline(args)}"
