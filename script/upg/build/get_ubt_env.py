import os
import sys
from pathlib import Path

from upg.build.get_legacy_linux_openssl import get_legacy_linux_openssl


def get_ubt_env(major: int = 5, minor: int | None = None, *, unreal_root: Path | None = None) -> dict[str, str]:
    env = {"MSBUILDDISABLENODEREUSE": "1", "UseSharedCompilation": "false"}
    if sys.platform == "linux" and (major, minor) == (5, 0):
        # UE 5.0's bundled .NET SDK cannot load newer system ICU releases.
        env["DOTNET_SYSTEM_GLOBALIZATION_INVARIANT"] = "1"
        if unreal_root is not None:
            openssl = get_legacy_linux_openssl(unreal_root)
            inherited = os.environ.get("LD_LIBRARY_PATH")
            env["LD_LIBRARY_PATH"] = f"{openssl}:{inherited}" if inherited else str(openssl)
    if sys.platform == "win32" and (major == 4 or (major, minor) == (5, 0)):
        # Separate UnrealHeaderTool builds also inherit this definition.
        defines = ["/DNTDDI_WIN10_GE=0x0A000010"]
        if major == 4 and minor in (20, 21):
            # The SDK tests this driver macro even when compiling user-mode sockets.
            defines.append("/DNDIS_MINIPORT_MAJOR_VERSION=0")
        cl_flags = os.environ.get("CL", "")
        missing_defines = [define for define in defines if define.lower() not in cl_flags.lower()]
        if missing_defines:
            env["CL"] = " ".join([cl_flags, *missing_defines]).strip()
    if sys.platform == "win32" and (major, minor) == (4, 10):
        env.update(get_ue410_sdk_env())
    return env


def get_ue410_sdk_env() -> dict[str, str]:
    roots = [os.environ.get("UniversalCRTSdkDir"), os.environ.get("WindowsSdkDir")]
    if program_files := os.environ.get("ProgramFiles(x86)"):
        roots.append(str(Path(program_files) / "Windows Kits/10"))

    for root in dict.fromkeys(roots):
        if not root or not (include_root := Path(root) / "Include").is_dir():
            continue
        versions = []
        for candidate in include_root.iterdir():
            parts = candidate.name.split(".")
            if len(parts) != 4 or not all(part.isdecimal() for part in parts):
                continue
            version = tuple(map(int, parts))
            if version <= (10, 0, 19041, 0) and (candidate / "ucrt").is_dir():
                versions.append((version, candidate.name))
        if versions:
            return {"UEMETA_WINDOWS_SDK_10_DIR": root, "UEMETA_WINDOWS_SDK_10_VERSION": max(versions)[1]}
    raise FileNotFoundError("UE 4.10 requires a Windows 10 SDK with UCRT at or below 10.0.19041.0.")
