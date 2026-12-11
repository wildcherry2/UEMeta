import json
import re
import sys
from pathlib import Path

from upg.build.get_ubt_path import get_ubt_path
from utility import log_exc

def get_bundled_dotnet(major: int, minor: int, unreal_repo: Path):
    dotnet_root = unreal_repo / "Engine" / "Binaries" / "ThirdParty" / "DotNet"
    if not dotnet_root.exists():
        log_exc("Failed to find ThirdParty/DotNet for UnrealEngine.")

    dotnet_exe = f"dotnet{'.exe' if sys.platform == 'win32' else ''}"
    platform_dir = get_platform_dict(major, minor)[sys.platform]

    if (major, minor) == (5, 0):
        bundled_dotnet = dotnet_root / platform_dir / dotnet_exe
        if not bundled_dotnet.is_file():
            log_exc(f"Failed to find bundled DotNet for UnrealEngine at {bundled_dotnet}.")
        return bundled_dotnet.resolve()

    def entry_is_dotnet(entry: Path):
        return (entry.is_dir()
                and re.search(r"^(\d+\.)+\d+$", entry.name, re.RegexFlag.M)
                and (entry / platform_dir / dotnet_exe).exists())

    def dotnet_version(entry: Path) -> tuple[int, ...]:
        return tuple(int(part) for part in entry.name.split("."))

    bundled_dotnet_versions: list[Path] = [entry for entry in dotnet_root.iterdir() if entry_is_dotnet(entry)]
    bundled_dotnet_versions.sort(key=dotnet_version, reverse=True)
    if sys.platform == "linux" and major == 5 and 1 <= minor <= 4: #todo remove version reqs? might not be needed with docker either
        # Engine checkouts can retain SDKs from newer branches. Check the host's
        # installed runtime against the framework the built UBT actually targets.
        runtime_config = get_ubt_path(major, unreal_repo).with_suffix(".runtimeconfig.json")
        framework = json.loads(runtime_config.read_text(encoding="utf-8"))["runtimeOptions"]["framework"]
        minimum = tuple(int(part) for part in framework["version"].split("."))
        for sdk in bundled_dotnet_versions:
            host_dir = sdk / platform_dir
            runtime_dir = host_dir / "shared" / framework["name"]
            for runtime in runtime_dir.glob("*"):
                if runtime.is_dir() and re.fullmatch(r"\d+\.\d+\.\d+", runtime.name):
                    installed = dotnet_version(runtime)
                    if installed[0] == minimum[0] and installed >= minimum:
                        return (host_dir / dotnet_exe).resolve()
        log_exc(f"No bundled Linux .NET host provides {framework['name']} {framework['version']} "
                f"required by {runtime_config}.")

    if len(bundled_dotnet_versions) == 0:
        log_exc("Failed to find bundled DotNet for UnrealEngine.")
    return (bundled_dotnet_versions[0] / platform_dir / dotnet_exe).resolve()

def get_platform_dict(major: int, minor: int):
    if major == 5 and minor >= 5:
        return {"win32": "win-x64", 'linux': 'linux-x64', 'darwin': 'mac-x64'}
    if major == 5 and 1 <= minor <= 4:
        return {'linux': 'linux', 'darwin': 'mac-x64', 'win32': 'windows'}
    return {'linux': 'Linux', 'darwin': 'Mac', 'win32': 'Windows'}
