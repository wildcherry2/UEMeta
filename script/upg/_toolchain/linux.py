import json
import os
import re
from pathlib import Path

from utility import log_exc
from utility.execute import container_execution

from .common import base_ubt_env, get_ubt_path, latest_dotnet_host, unversioned_dotnet_host, versioned_dotnet_hosts
from .linux_legacy_clang import legacy_linux_driver_dir, legacy_linux_toolchain_bin
from .linux_legacy_openssl import get_legacy_linux_openssl


def get_clang_abi_compat_version(banner: str, compiler: str) -> str:
    version = re.search(r"\bclang version (\d+)(?:\.(\d+))?\b", banner)
    if version is None or (version[1] == "3" and version[2] is None):
        raise ValueError(f"Could not determine the Clang ABI compatibility version for {compiler!r}.")

    major, minor = version.groups()
    # Clang accepts 3.x and, starting with 4, accepts the major alone or major.0.
    if major == "3" or minor == "0":
        return f"{major}.{minor}"
    return major


def get_ubt_env(major: int, minor: int, unreal_root: Path) -> dict[str, str]:
    env = base_ubt_env()
    if container_execution.get() is not None:
        # Legacy containers supply their own tools and libraries.
        return env

    if major == 4 and minor <= 27:
        mono_root = unreal_root.resolve() / "Engine/Binaries/ThirdParty/Mono/Linux"
        if (mono_root / "bin/mono").is_file():
            # Build runs after GenerateProjectFiles.sh's Mono environment has exited.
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
                    raise FileNotFoundError(
                        f"Missing an executable {name} in {toolchain}. Run Unreal setup to restore the Clang 5.0 SDK."
                    )
            inherited = env.get("PATH", os.environ.get("PATH", os.defpath))
            env["PATH"] = f"{legacy_linux_driver_dir(toolchain)}:{toolchain}:{inherited}"
            env["UEMETA_LEGACY_LINUX_SYSROOT"] = str(toolchain.parent)
            libraries = os.environ.get("LIBRARY_PATH")
            sdk_libraries = toolchain.parent / "usr/lib64"
            env["LIBRARY_PATH"] = f"{sdk_libraries}:{libraries}" if libraries else str(sdk_libraries)
    elif (major, minor) == (5, 0):
        # UE 5.0's bundled .NET SDK cannot load newer system ICU or OpenSSL releases.
        env["DOTNET_SYSTEM_GLOBALIZATION_INVARIANT"] = "1"
        openssl = get_legacy_linux_openssl(unreal_root)
        inherited = os.environ.get("LD_LIBRARY_PATH")
        env["LD_LIBRARY_PATH"] = f"{openssl}:{inherited}" if inherited else str(openssl)

    return env


def get_bundled_dotnet(major: int, minor: int, unreal_root: Path) -> Path:
    version = (major, minor)
    if version == (5, 0):
        return unversioned_dotnet_host(unreal_root, Path("Linux/dotnet"))
    if (5, 1) <= version <= (5, 4):
        hosts = versioned_dotnet_hosts(unreal_root, Path("linux/dotnet"))
        runtime_config = get_ubt_path(major, unreal_root).with_suffix(".runtimeconfig.json")
        return _dotnet_host_for_ubt_runtime(hosts, runtime_config)

    return latest_dotnet_host(unreal_root, Path("linux-x64/dotnet"))


def _dotnet_host_for_ubt_runtime(hosts: list[Path], runtime_config: Path) -> Path:
    # A checkout can retain SDKs from other branches. Match the framework UBT targets.
    framework = json.loads(runtime_config.read_text(encoding="utf-8"))["runtimeOptions"]["framework"]
    minimum = tuple(map(int, framework["version"].split(".")))
    for host in hosts:
        runtime_dir = host.parent / "shared" / framework["name"]
        for runtime in runtime_dir.glob("*"):
            if runtime.is_dir() and re.fullmatch(r"\d+\.\d+\.\d+", runtime.name):
                installed = tuple(map(int, runtime.name.split(".")))
                if installed[0] == minimum[0] and installed >= minimum:
                    return host.resolve()
    log_exc(f"No bundled Linux .NET host provides {framework['name']} {framework['version']} "
            f"required by {runtime_config}.")
