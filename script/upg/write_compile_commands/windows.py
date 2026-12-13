import os
import re
from pathlib import Path, PureWindowsPath
from subprocess import list2cmdline
from xml.etree import ElementTree

from upg._toolchain.common import base_ubt_env
from upg._toolchain.windows import get_windows_command
from utility import ExecuteOutputOptions, execute

from .common import database_is_current, filter_compile_commands, write_cc_file

__all__ = ["write_compile_commands"]


def write_compile_commands(major: int, minor: int, unreal_repo: Path, uproject: Path, platform: str, config: str, *,
                           inject_vars_script: Path | str | None = None) -> Path:
    if major < 4:
        raise NotImplementedError(f"No Windows compilation database support for UE {major}.{minor}.")

    cc_path = unreal_repo / "compile_commands.json"
    if database_is_current(cc_path, uproject):
        return cc_path

    if major == 4:
        entry = _get_ue4_compile_command(minor, unreal_repo, uproject, platform, config)
        return write_cc_file(cc_path, entry)

    script = unreal_repo / "GenerateProjectFiles.bat"
    args = [str(script), "-Mode=GenerateClangDatabase", "MetadataHarness", platform, config, f"-project={uproject}"]
    env = _get_clang_database_env(major, minor)
    if inject_vars_script is None:
        execute(args, addl_env=env)
    else:
        command = get_windows_command(args, inject_vars_script)
        execute(command, cwd=unreal_repo, shell=True, addl_env=env)
    return filter_compile_commands(cc_path)


def _get_clang_database_env(major: int, minor: int) -> dict[str, str]:
    env = base_ubt_env()
    if (major, minor) != (5, 0) or os.environ.get("LLVM_PATH"):
        return env

    # UE 5.0 probes the LLVM directory, while newer VS installs put clang-cl under LLVM/x64.
    program_files = os.environ.get("ProgramFiles(x86)")
    if not program_files:
        return env
    vswhere = Path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if vswhere.is_file():
        _, output = execute([vswhere, "-products", "*", "-find", r"VC\Tools\Llvm\x64\bin\clang-cl.exe"],
                            output=ExecuteOutputOptions.SILENT, raise_on_error=None)
        for line in output.splitlines():
            clang = Path(line.strip())
            if clang.is_file():
                env["LLVM_PATH"] = str(clang.parent.parent)
                break
    return env


def _get_ue4_compile_command(minor: int, unreal_repo: Path, uproject: Path, platform: str,
                            config: str) -> dict[str, str]:
    source = uproject.parent / "Source/MetadataHarness/MetadataAnalysis.cpp"
    directory = unreal_repo / "Engine/Source"
    if minor <= 12:
        build_root = unreal_repo / "Engine/Intermediate/Build"
        args, directory = _read_xge_command(build_root, source.name, directory, platform, config)
    else:
        build_root = uproject.parent / "Intermediate/Build" / platform
        args = _read_response_command(build_root, source.name, config)

    return {"file": str(source.resolve()), "command": f"clang-cl.exe {args}",
            "directory": str(directory.resolve())}


def _read_response_command(build_root: Path, source_name: str, config: str) -> str:
    candidates = [path for path in build_root.rglob(f"{source_name}.obj.response")
                  if config.casefold() in {part.casefold() for part in path.relative_to(build_root).parts}]
    if not candidates:
        raise FileNotFoundError(f"No {config} compiler response file for {source_name} under {build_root}")

    response = max(candidates, key=lambda path: path.stat().st_mtime_ns)
    options = [line.strip() for line in response.read_text(encoding="utf-8-sig").splitlines()]
    if any(option.startswith("/Yu") for option in options):
        # Pass forced includes to the frontend to bypass adjacent MSVC .pch files.
        options = [f"-Xclang -include -Xclang {option[3:].lstrip()}" if option.startswith("/FI") else option
                   for option in options if not option.startswith(("/Yu", "/Fp"))]
    args = " ".join(options)

    if not args.strip():
        raise ValueError(f"Empty compiler response file at {response}")
    return args


def _read_xge_command(build_root: Path, source_name: str, default_directory: Path, platform: str,
                     config: str) -> tuple[str, Path]:
    exports = sorted(build_root.glob("UBTExport.*.xge.xml"), key=lambda path: path.stat().st_mtime_ns,
                     reverse=True)
    for export in exports:
        graph = ElementTree.parse(export)
        task = graph.find(f".//Task[@Caption='{source_name}']")
        if task is None:
            continue
        tool_name = task.get("Tool")
        tool = graph.find(f".//Tool[@Name='{tool_name}']")
        if tool is None or not (args := tool.get("Params", "").strip()):
            raise ValueError(f"No compiler arguments for {source_name} in {export}")
        if output := re.search(r'(?:^|\s)/Fo(?:"([^"]+)"|(\S+))', args, re.IGNORECASE):
            parts = {part.casefold() for part in PureWindowsPath(output[1] or output[2]).parts}
            if not {platform.casefold(), config.casefold()} <= parts:
                continue
        include = next((var.get("Value", "") for var in graph.findall(".//Variable")
                        if var.get("Name", "").casefold() == "include"), "")
        if include:
            include_paths = dict.fromkeys(path for path in include.split(";") if path)
            args += " " + list2cmdline([f"/imsvc{path}" for path in include_paths])
        working_dir = task.get("WorkingDir")
        return args, Path(working_dir) if working_dir else default_directory
    raise FileNotFoundError(f"No {platform} {config} XGE export contains {source_name} under {build_root}")
