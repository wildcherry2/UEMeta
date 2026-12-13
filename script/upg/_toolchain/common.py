import re
from pathlib import Path

from utility import log_exc


def base_ubt_env() -> dict[str, str]:
    return {"MSBUILDDISABLENODEREUSE": "1", "UseSharedCompilation": "false"}


def get_ubt_path(major: int, unreal_root: Path) -> Path:
    dotnet_root = unreal_root / "Engine/Binaries/DotNET"
    if major >= 5:
        return dotnet_root / "UnrealBuildTool/UnrealBuildTool.dll"
    return dotnet_root / "UnrealBuildTool.exe"


def _dotnet_root(unreal_root: Path) -> Path:
    dotnet_root = unreal_root / "Engine/Binaries/ThirdParty/DotNet"
    if not dotnet_root.exists():
        log_exc("Failed to find ThirdParty/DotNet for UnrealEngine.")
    return dotnet_root


def unversioned_dotnet_host(unreal_root: Path, executable: Path) -> Path:
    host = _dotnet_root(unreal_root) / executable
    if not host.is_file():
        log_exc(f"Failed to find bundled DotNet for UnrealEngine at {host}.")
    return host.resolve()


def versioned_dotnet_hosts(unreal_root: Path, executable: Path) -> list[Path]:
    sdks = [
        sdk for sdk in _dotnet_root(unreal_root).iterdir()
        if sdk.is_dir() and re.fullmatch(r"(\d+\.)+\d+", sdk.name) and (sdk / executable).exists()
    ]
    sdks.sort(key=lambda sdk: tuple(map(int, sdk.name.split("."))), reverse=True)
    return [sdk / executable for sdk in sdks]


def latest_dotnet_host(unreal_root: Path, executable: Path) -> Path:
    hosts = versioned_dotnet_hosts(unreal_root, executable)
    if not hosts:
        log_exc("Failed to find bundled DotNet for UnrealEngine.")
    return hosts[0].resolve()
