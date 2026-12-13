import logging
from pathlib import Path

from utility import ExecuteOutputOptions, execute


def base_ubt_args(uproject_file: Path, platform: str, config: str) -> list[str]:
    return ["MetadataHarness", platform, config, f"-project={uproject_file}", "-WaitMutex"]


def build_marker_text(version: tuple[int, int, int], unreal_dir: Path, uproject_file: Path,
                      platform: str, config: str, inject_vars_script: Path | str | None) -> str:
    major, minor, patch = version
    return f"{major}{minor}{patch}{unreal_dir}{uproject_file}{platform}{config}{inject_vars_script}"


def build_is_current(marker: Path, contents: str) -> bool:
    if marker.exists() and marker.read_text() == contents:
        logging.info("Build already completed!")
        return True
    return False


def run_ubt(command: str, version: tuple[int, int, int], env: dict[str, str]) -> None:
    execute(command,
            success_msg=f"Successfully ran UBT/UHT for branch {version}.",
            fail_msg=f"Failed to run UBT/UHT for branch {version}.",
            output=ExecuteOutputOptions.FILE | ExecuteOutputOptions.STDOUT,
            shell=True,
            addl_env=env)
