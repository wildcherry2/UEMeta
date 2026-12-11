import sys
from pathlib import Path


def get_ubt_args(major: int, minor: int, uproject_file: Path, platform: str, config: str) -> list[str]:
    args = ["MetadataHarness", platform, config, f"-project={uproject_file}", "-WaitMutex"]

    if major >= 5:
        native_linux = sys.platform == "linux"
        # UE 5.0–5.1 use the full Linux target triple as the SDK directory name.
        if not (native_linux and (major, minor) <= (5, 1)):
            args.append("-architecture=x64")
        if (major, minor) <= (5, 5) and native_linux:
            # UBA can hide generated ISPC headers from the Linux compile actions.
            args.extend(["-NoUBA", "-NoUBALocal"])
        if major == 5 and minor <= 2 and sys.platform == "win32":
            args.extend(["-CompilerVersion=14.29.30159", "-Compiler=VisualStudio2022"])
    elif major == 4 and sys.platform == "win32":
        if 6 <= minor <= 10:
            args.extend(["-NoPCH", "-NoSharedPCH"])
        if 9 <= minor <= 19:
            args.append("-2013" if minor == 9 else "-2015")

    return args
