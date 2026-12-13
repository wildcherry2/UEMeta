import os
from pathlib import Path
from subprocess import list2cmdline

from .common import base_ubt_env, latest_dotnet_host, unversioned_dotnet_host


def get_ubt_env(major: int, minor: int) -> dict[str, str]:
    env = base_ubt_env()
    if (major == 4 or (major, minor) == (5, 0)):
        # Separate UnrealHeaderTool builds also inherit this definition.
        defines = ["/DNTDDI_WIN10_GE=0x0A000010"]
        if major == 4 and minor in (20, 21):
            # The SDK tests this driver macro even when compiling user-mode sockets.
            defines.append("/DNDIS_MINIPORT_MAJOR_VERSION=0")
        cl_flags = os.environ.get("CL", "")
        missing_defines = [define for define in defines if define.lower() not in cl_flags.lower()]
        if missing_defines:
            env["CL"] = " ".join([cl_flags, *missing_defines]).strip()
    if (major, minor) == (4, 10):
        env.update(_get_ue410_sdk_env())
    return env


def _get_ue410_sdk_env() -> dict[str, str]:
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


def get_windows_command(args: list[str], vcvarsall: Path | str | None = None) -> str:
    if vcvarsall is not None and not Path(vcvarsall).is_file():
        raise FileNotFoundError(f"Visual Studio environment script not found at {vcvarsall}")

    command = list2cmdline(args)
    if vcvarsall is None:
        return command
    # CALL leaves the environment available for the next command in cmd.exe.
    return f"call {list2cmdline([str(vcvarsall), 'x64'])} && {command}"


def get_windows_sdk_version(major: int, minor: int) -> str:
    # SDK 19041's enum operators avoid C4577 with UE 4.20–4.21's DirectX headers.
    return "10.0.19041.0" if major == 4 and 20 <= minor <= 21 else "10.0.22621.0"


def get_bundled_dotnet(major: int, minor: int, unreal_root: Path) -> Path:
    version = (major, minor)
    if version == (5, 0):
        return unversioned_dotnet_host(unreal_root, Path("Windows/dotnet.exe"))

    if (5, 1) <= version <= (5, 4):
        return latest_dotnet_host(unreal_root, Path("windows/dotnet.exe"))
    return latest_dotnet_host(unreal_root, Path("win-x64/dotnet.exe"))
