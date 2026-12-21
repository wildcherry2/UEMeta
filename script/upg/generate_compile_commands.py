import logging
import sys
from contextlib import nullcontext
from pathlib import Path

import psutil

from upg.build import build
from upg.legacy_linux_container import legacy_linux_container
from upg.setup import setup
from upg.write_compile_commands import write_compile_commands
from upg.write_project_files import write_project_files
from utility import Git, parse_version
from utility.execute import container_execution

logging.basicConfig(
    level=logging.INFO,
    format="%(message)s",
    force=True,
)

#todo platform/config should be enums from config
def generate_compile_commands(version_or_tag: str, intermediate_dir: Path, platform: str, config: str, pat: str,
                              headers: list[str], modules: list[str], inject_vars_script: Path | str | None = None, *,
                              cleanup_container: bool = False, additional_project_statements: str = "") -> Path:
    if sys.platform not in ("win32", "linux"):
        raise NotImplementedError(f"Unreal build pipeline is unsupported on {sys.platform!r}.")
    if sys.platform == "win32" and platform.casefold() != "win64":
        raise ValueError(f"Win64 is the only supported Windows target, got {platform!r}.")

    major, minor, patch = parse_version(version_or_tag)
    is_tag = "-" in version_or_tag
    version = (major, minor)
    if major < 4:
        raise NotImplementedError(f"Unreal build pipeline is unsupported for UE {major}.{minor}.{patch}.")

    intermediate_dir = intermediate_dir.resolve()
    intermediate_dir.mkdir(parents=True, exist_ok=True)
    if sys.platform == "linux" and version <= (5, 0):
        context = legacy_linux_container(version, version_or_tag, intermediate_dir, cleanup_container=cleanup_container)
    else:
        kill_net_hosts()
        context = nullcontext()

    with context as container:
        git = Git(intermediate_dir, "git@github.com:EpicGames/UnrealEngine.git")
        if git.checkout(version_or_tag, prevent_hooks=True, is_tag=is_tag) == (0, "Branch is already checked out!"):
            logging.info("Reusing existing git branch checkout...")
            if not (git.root / ".setup").exists():
                logging.info("Branch is correct, but setup hasn't run yet, resetting this branch...")
                git.reset()

        token = container_execution.set(container)
        try:
            setup(major, minor, patch, git.root, pat)
            uproject_file = write_project_files(major, minor, patch, git.root, headers, modules, inject_vars_script, additional_project_statements)
            build(major, minor, patch, git.root, uproject_file, platform, config, inject_vars_script)
            database = write_compile_commands(major, minor, git.root, uproject_file, platform, config,
                                              inject_vars_script=inject_vars_script)
        finally:
            container_execution.reset(token)

    return database


def kill_net_hosts():
    # Loop through all running processes
    for proc in psutil.process_iter(['pid', 'name']):
        try:
            name = proc.info['name']
            # Check if name starts with NETHost (case-insensitive if needed)
            if name and (name.lower().startswith('nethost') or name.lower().startswith('dotnet')):
                print(f'Terminating process: {name} (PID: {proc.info["pid"]})')
                proc.kill()  # Or use proc.terminate() for a graceful exit
        except (psutil.NoSuchProcess, psutil.AccessDenied, psutil.ZombieProcess):
            pass
