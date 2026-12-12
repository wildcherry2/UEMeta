import re
import sys
from contextlib import nullcontext
from pathlib import Path

import psutil

from upg.build import build
from upg.legacy_linux_container import legacy_linux_container
from upg.setup import setup
from upg.write_compile_commands import write_compile_commands
from upg.write_project_files import write_project_files
from utility import Git
from utility.execute import container_execution

import logging

logging.basicConfig(
    level=logging.INFO,
    format="%(message)s",
    force=True,
)

tag_heuristic = re.compile(r"^(?P<version>(?P<major>\d+)\.(?P<minor>\d+)(\.(?P<patch>\d+))?)(-(?P<tag>.+))?$", flags=re.MULTILINE)

#todo platform/config should be enums from config
def generate_compile_commands(version_or_tag: str, intermediate_dir: Path, platform: str, config: str, pat: str,
                              headers: list[str], modules: list[str], inject_vars_script: Path, *,
                              cleanup_container: bool = False) -> Path:
    if sys.platform == "win32" and platform.casefold() != "win64":
        raise ValueError(f"Win64 is the only supported Windows target, got {platform!r}.")
    intermediate_dir = intermediate_dir.resolve()
    intermediate_dir.mkdir(parents=True, exist_ok=True)
    # Steps:
    # 1. git checkout the unreal branch, Git class should handle making sure we don't do extra work; prevent hooks to
    # prevent issues on earlier versions
    # 1.1. Run/patch setup if needed
    # 2. Generate the project structure in intermediate_dir
    # 3. Patch build tools/environment/config if needed
    # 4. Build the project with the platform and config, with PDB/debug info regardless
    # 5. Return or synthesize compile_commands.json as a string or path to the json file
    # Version specific handling is needed from step 1.1 onwards

    tag_result = tag_heuristic.match(version_or_tag)
    if tag_result is None:
        raise ValueError(f"Version could not be extracted from: {version_or_tag}")
    is_tag = tag_result.group("tag") is not None
    patch = tag_result.group("patch")

    major = int(tag_result.group("major"))
    minor = int(tag_result.group("minor"))
    patch = int(patch or 0)
    use_container = sys.platform == "linux" and (major, minor) <= (5, 0)
    if not use_container:
        kill_net_hosts()

    context = (
        legacy_linux_container((major, minor), version_or_tag, intermediate_dir, cleanup_container=cleanup_container)
        if use_container else nullcontext()
    )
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
            uproject_file = write_project_files(major, minor, patch, git.root, headers, modules, inject_vars_script)
            build(major, minor, patch, git.root, uproject_file, platform, config, inject_vars_script)
            return write_compile_commands(major, minor, git.root, uproject_file, platform, config)
        finally:
            container_execution.reset(token)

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
