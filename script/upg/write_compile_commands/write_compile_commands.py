import json
import logging
import sys
from pathlib import Path

from upg.write_compile_commands.get_clang_database_env import get_clang_database_env
from upg.write_compile_commands.get_ue4_compile_command import get_ue4_compile_command, get_ue4_linux_compile_command
from utility import execute


def write_compile_commands(major: int, minor: int, unreal_repo: Path, uproject: Path, platform: str, config: str) -> Path:
    cc_path = unreal_repo / "compile_commands.json"
    ue4_linux = major == 4 and sys.platform == "linux"
    force_text_headers = ue4_linux and minor <= 21

    if cc_path.is_file():
        database_modified = cc_path.stat().st_mtime_ns
        markers = (unreal_repo / ".setup", uproject.parent / ".proj", uproject.parent / ".build")
        if all(marker.is_file() and marker.stat().st_mtime_ns < database_modified for marker in markers):
            logging.info(f"compile_commands.json already exists at {cc_path}")
            return cc_path
    if major == 5:
        generate_project_files = unreal_repo / f"GenerateProjectFiles.{"bat" if sys.platform == "win32" else "sh"}"
        execute([generate_project_files, "-Mode=GenerateClangDatabase", "MetadataHarness", platform, config, f"-project={uproject}"],
                addl_env=get_clang_database_env(major, minor, unreal_repo))
        return filter_compile_commands(cc_path)
    if major == 4 and sys.platform == "win32":
        entry = get_ue4_compile_command(minor, unreal_repo, uproject, platform, config)
        cc_path.write_text(json.dumps([entry], indent=2) + "\n", encoding="utf-8")
        return cc_path
    if ue4_linux:
        entry = get_ue4_linux_compile_command(unreal_repo, uproject, config, minor=minor, force_text_headers=force_text_headers)
        cc_path.write_text(json.dumps([entry], indent=2) + "\n", encoding="utf-8")
        return cc_path

    raise NotImplementedError()

def filter_compile_commands(cc_path: Path):
    with open(cc_path, 'r+') as cc_file:
        cc: list[dict[str, str]] = json.load(cc_file)
        cc = [entry for entry in cc if entry["file"].endswith("MetadataAnalysis.cpp") ]
        cc_file.seek(0)
        cc_file.write(json.dumps(cc))
        cc_file.truncate()
    return cc_path
