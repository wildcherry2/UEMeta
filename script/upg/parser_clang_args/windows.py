import json
import os
import re
from pathlib import Path
from subprocess import list2cmdline

__all__ = ["get_parser_clang_args"]


def get_parser_clang_args(version: tuple[int, int, int], *, compile_commands: Path | None = None) -> list[str]:
    command = _read_compile_command(compile_commands) if compile_commands is not None else ""

    clang_args = ["-fms-extensions", "-fms-compatibility", "-fc++-abi=microsoft"]
    if not re.search(r'(?:^|[\s"])(?:/Zc:twoPhase|(?:/clang:)?-fno-delayed-template-parsing)(?=[\s"]|$)', command):
        clang_args.append("-fdelayed-template-parsing")

    target = re.search(r'(?:^|[\s"])(?:/clang:)?--?target[=\s]+"?([^\s"]+)', command)
    if target is None:
        clang_args.append("--target=x86_64-pc-windows-msvc")

    # A command can set the MSVC version through a Clang flag or a versioned target triple.
    version_flag = re.search(r'(?:^|[\s"])(?:/clang:)?-f(?:msc-version|ms-compatibility-version)=', command)
    if version_flag is None and (target is None or not re.search(r'-msvc\d', target[1])):
        if msvc_version := _get_msvc_version(version, command):
            clang_args.append(f"-fms-compatibility-version={msvc_version}")

    major, minor, _ = version
    if major == 4 or (major, minor) == (5, 0):
        clang_args.append("-Wno-c++11-narrowing")
    return [f"/clang:{arg}" for arg in clang_args]


def _read_compile_command(compile_commands: Path) -> str:
    entry, = json.loads(compile_commands.read_text(encoding="utf-8-sig"))
    command = list2cmdline(entry["arguments"]) if "arguments" in entry else entry["command"]
    # UnrealBuildTool can put the compiler options in a response file referenced by the command.
    for response in re.finditer(r'(?:^|\s)(?:"@([^"]+)"|@"([^"]+)"|@([^\s"]+))(?=\s|$)', command):
        path = Path(entry["directory"]) / (response[1] or response[2] or response[3])
        if path.is_file():
            content = path.read_bytes()
            encoding = "utf-16" if content.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
            command += "\n" + content.decode(encoding)
    return command


def _get_msvc_version(version: tuple[int, int, int], command: str) -> str | None:
    if toolset := re.search(r'[/\\]VC[/\\]Tools[/\\]MSVC[/\\]14\.(\d+(?:\.\d+)?)(?=[/\\\s"]|$)', command, re.IGNORECASE):
        # The versioned MSVC toolset directories use 14.x for the 19.x compiler.
        return f"19.{toolset[1]}"
    if legacy := re.search(r'Microsoft Visual Studio (12|14)\.0[/\\]VC[/\\]', command, re.IGNORECASE):
        return "18.00" if legacy[1] == "12" else "19.00"

    # Older compilation databases may omit the toolset paths selected by the build pipeline.
    engine_version = version[:2]
    if engine_version < (4, 10):
        return "18.00"
    if engine_version < (4, 20):
        return "19.00"
    if engine_version < (4, 23):
        return "19.16"
    if engine_version <= (5, 2):
        return "19.29"

    if toolset := re.fullmatch(r'14\.(\d+(?:\.\d+)?)', os.environ.get("VCToolsVersion", "").strip()):
        return f"19.{toolset[1]}"
    return None
