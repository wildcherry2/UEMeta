import os
import sys
from pathlib import Path

from upg.build.get_legacy_linux_openssl import get_legacy_linux_openssl
from upg.build.get_legacy_linux_toolchain import legacy_linux_driver_dir, legacy_linux_toolchain_bin
from utility.execute import container_execution


def get_ubt_env(major: int = 5, minor: int | None = None, *, unreal_root: Path | None = None) -> dict[str, str]:
    env = {"MSBUILDDISABLENODEREUSE": "1", "UseSharedCompilation": "false"}
    # Legacy containers supply their own tools and libraries through their profiles.
    host_linux = sys.platform == "linux" and container_execution.get() is None
    if host_linux and major == 4 and minor is not None and minor <= 27 and unreal_root is not None:
        mono_root = unreal_root.resolve() / "Engine/Binaries/ThirdParty/Mono/Linux"
        if (mono_root / "bin/mono").is_file():
            # The build runs after GenerateProjectFiles.sh's Mono environment has exited.
            env["MONO_CFG_DIR"] = str(mono_root / "etc")
            for variable, directory in (("PATH", "bin"), ("MONO_PATH", "lib/mono/4.5"),
                                        ("LD_LIBRARY_PATH", "x86_64-unknown-linux-gnu/lib")):
                inherited = os.environ.get(variable)
                prefix = str(mono_root / directory)
                env[variable] = f"{prefix}:{inherited}" if inherited else prefix
        toolchain = legacy_linux_toolchain_bin(minor, unreal_root)
        if toolchain is not None:
            for name in ("clang++", "ld.lld", "llvm-ar"):
                if not os.access(toolchain / name, os.X_OK):
                    raise FileNotFoundError(f"Missing an executable {name} in {toolchain}. Run Unreal setup to restore the Clang 5.0 SDK.")
            inherited = env.get("PATH", os.environ.get("PATH", os.defpath))
            env["PATH"] = f"{legacy_linux_driver_dir(toolchain)}:{toolchain}:{inherited}"
            env["UEMETA_LEGACY_LINUX_SYSROOT"] = str(toolchain.parent)
            libraries = os.environ.get("LIBRARY_PATH")
            sdk_libraries = toolchain.parent / "usr/lib64"
            env["LIBRARY_PATH"] = f"{sdk_libraries}:{libraries}" if libraries else str(sdk_libraries)
    if host_linux and (major, minor) == (5, 0):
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
