import re
import shlex
from pathlib import Path, PureWindowsPath
from subprocess import list2cmdline
from xml.etree import ElementTree

from upg.build.get_legacy_linux_toolchain import legacy_linux_sysroot_args, legacy_linux_toolchain_bin
from upg.legacy_linux_container import native_container_compile_arguments
from utility.execute import container_execution


def get_ue4_linux_compile_command(unreal_repo: Path, uproject: Path, config: str, *, minor: int,
                                  force_text_headers: bool) -> dict[str, str | list[str]]:
    source = (uproject.parent / "Source/MetadataHarness/MetadataAnalysis.cpp").resolve()
    directory = (unreal_repo / "Engine/Source").resolve()
    build_root = uproject.parent / "Intermediate/Build/Linux"
    target_path = ("metadataharness", config.casefold(), "metadataharness")
    # Legacy Linux UBT appends a hexadecimal hash of the compiler arguments to the object name.
    suffix = r"(?:[0-9A-Fa-f]{1,8})?" if minor <= 19 else ""
    response_name = re.compile(rf"{re.escape(source.name)}\.o{suffix}\.rsp")
    candidates = [path for path in build_root.rglob(f"{source.name}.o*.rsp")
                  if response_name.fullmatch(path.name)
                  and tuple(part.casefold() for part in path.parent.relative_to(build_root).parts[-3:]) == target_path]
    if len(candidates) > 1:
        matches = "\n".join(str(path) for path in sorted(candidates))
        raise ValueError(f"Found {len(candidates)} matching Linux {config} response files for {source.name}.\n{matches}. Clean the build after changing any flags!")

    compiler = None
    if candidates:
        artifact, = candidates
        arguments = shlex.split(artifact.read_text(encoding="utf-8-sig"))
    elif minor <= 18:
        artifact, compiler, arguments = read_linux_action_history(
            build_root, source.name, config, legacy_platform_layout=minor <= 3
        )
    else:
        raise FileNotFoundError(f"No Linux {config} response file for {source.name} under {build_root}")
    if str(source) not in arguments:
        raise ValueError(f"No compile command for {source} in {artifact}")

    if force_text_headers:
        # Forward forced includes to the frontend to bypass adjacent .gch files.
        for index in reversed(range(len(arguments))):
            if arguments[index] == "-include" and (index == 0 or arguments[index - 1] != "-Xclang"):
                arguments[index:index + 1] = ["-Xclang", "-include", "-Xclang"]

    # UE4's Linux toolchain uses the bundled SDK directory as its sysroot.
    sysroot = next((arg.partition("=")[2] for arg in arguments if arg.startswith("--sysroot=")), None)
    if sysroot is None and container_execution.get() is not None:
        command = native_container_compile_arguments(unreal_repo.parent, directory, arguments, compiler=compiler)
        return {"file": str(source), "arguments": command, "directory": str(directory)}
    toolchain = (directory / sysroot / "bin") if sysroot is not None else legacy_linux_toolchain_bin(minor, unreal_repo)
    if toolchain is None:
        raise FileNotFoundError(f"No clang++ for {artifact}")
    if sysroot is None:
        arguments[:0] = legacy_linux_sysroot_args(toolchain)

    compiler = (toolchain / "clang++").resolve()
    if not compiler.is_file():
        raise FileNotFoundError(f"No Clang compiler at {compiler} for {artifact}")

    return {"file": str(source), "arguments": [str(compiler), *arguments], "directory": str(directory)}


def read_linux_action_history(build_root: Path, source_name: str, config: str, *,
                              legacy_platform_layout: bool = False) -> tuple[Path, str, list[str]]:
    histories = list(build_root.glob("*/MetadataHarness/ActionHistory.bin"))
    if legacy_platform_layout:
        # UE 4.3 and earlier concatenate the platform and architecture in the directory name.
        histories.extend(build_root.parent.glob(f"{build_root.name}*/MetadataHarness/ActionHistory.bin"))
    for history in sorted(histories, key=lambda path: path.stat().st_mtime_ns, reverse=True):
        output = history.parent / config / "MetadataHarness" / f"{source_name}.o"
        # UBT stores uppercase output paths as keys. The following BinaryObjectString
        # record (0x06) contains the command after its object ID and 7-bit string length.
        key = str(output).upper().encode("utf-8") + b"\x06"
        data = history.read_bytes()
        offset = data.find(key)
        if offset == -1:
            continue
        offset += len(key) + 4
        length = re.match(rb"[\x80-\xff]{0,4}[\x00-\x7f]", data[offset:offset + 5])
        if length is None:
            continue
        size = sum((byte & 0x7f) << (7 * index) for index, byte in enumerate(length[0]))
        start = offset + length.end()
        if start + size > len(data):
            continue
        command = shlex.split(data[start:start + size].decode("utf-8"))
        if str(output) in command[1:]:
            return history, command[0], command[1:]
    raise FileNotFoundError(f"No Linux {config} action history command for {source_name} under {build_root}")


def get_ue4_compile_command(minor: int, unreal_repo: Path, uproject: Path, platform: str,
                            config: str) -> dict[str, str]:
    source = uproject.parent / "Source/MetadataHarness/MetadataAnalysis.cpp"
    directory = unreal_repo / "Engine/Source"
    if minor <= 12:
        build_root = unreal_repo / "Engine/Intermediate/Build"
        args, directory = read_xge_command(build_root, source.name, directory, platform, config)
    else:
        build_root = uproject.parent / "Intermediate/Build" / platform
        candidates = [path for path in build_root.rglob(f"{source.name}.obj.response")
                      if config.casefold() in {part.casefold() for part in path.relative_to(build_root).parts}]
        if not candidates:
            raise FileNotFoundError(f"No {config} compiler response file for {source.name} under {build_root}")
        response = max(candidates, key=lambda path: path.stat().st_mtime_ns)
        options = [line.strip() for line in response.read_text(encoding="utf-8-sig").splitlines()]
        if any(option.startswith("/Yu") for option in options):
            # Pass forced includes to the frontend so the driver cannot pick up an adjacent MSVC .pch.
            options = [f"-Xclang -include -Xclang {option[3:].lstrip()}" if option.startswith("/FI") else option
                       for option in options if not option.startswith(("/Yu", "/Fp"))]
        args = " ".join(options)
        if not args.strip():
            raise ValueError(f"Empty compiler response file at {response}")

    return {"file": str(source.resolve()), "command": f"clang-cl.exe {args}",
            "directory": str(directory.resolve())}


def read_xge_command(build_root: Path, source_name: str, default_directory: Path, platform: str,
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
