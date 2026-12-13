import json
import logging
from pathlib import Path


def database_is_current(cc_path: Path, uproject: Path) -> bool:
    if not cc_path.is_file():
        return False
    database_modified = cc_path.stat().st_mtime_ns
    markers = (cc_path.parent / ".setup", uproject.parent / ".proj", uproject.parent / ".build")
    if all(marker.is_file() and marker.stat().st_mtime_ns < database_modified for marker in markers):
        logging.info(f"compile_commands.json already exists at {cc_path}")
        return True
    return False


def write_cc_file(cc_path: Path, entry: dict[str, str | list[str]]) -> Path:
    cc_path.write_text(json.dumps([entry], indent=2) + "\n", encoding="utf-8")
    return cc_path


def filter_compile_commands(cc_path: Path) -> Path:
    with cc_path.open("r+") as cc_file:
        entries = json.load(cc_file)
        analysis_entries = [entry for entry in entries if entry["file"].endswith("MetadataAnalysis.cpp")]
        cc_file.seek(0)
        json.dump(analysis_entries, cc_file)
        cc_file.truncate()
    return cc_path
