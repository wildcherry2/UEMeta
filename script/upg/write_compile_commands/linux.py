import re
import shlex
from pathlib import Path
from tempfile import TemporaryDirectory

from upg._toolchain.linux import get_clang_abi_compat_version, get_ubt_env
from upg._toolchain.linux_legacy_clang import legacy_linux_sysroot_args, legacy_linux_toolchain_bin
from utility import execute
from utility.execute import container_execution

from .common import database_is_current, filter_compile_commands, write_cc_file

__all__ = ["write_compile_commands"]


def write_compile_commands(major: int, minor: int, unreal_repo: Path, uproject: Path, platform: str, config: str) -> Path:
    if major < 4:
        raise NotImplementedError(f"No Linux compilation database support for UE {major}.{minor}.")

    cc_path = unreal_repo / "compile_commands.json"
    if database_is_current(cc_path, uproject):
        return cc_path

    if major == 4:
        entry = _get_ue4_compile_command(unreal_repo, uproject, config, minor=minor)
        return write_cc_file(cc_path, entry)

    script = unreal_repo / "GenerateProjectFiles.sh"
    execute([script, "-Mode=GenerateClangDatabase", "MetadataHarness", platform, config, f"-project={uproject}"],
            addl_env=get_ubt_env(major, minor, unreal_repo))
    return filter_compile_commands(cc_path)


def _get_ue4_compile_command(unreal_repo: Path, uproject: Path, config: str, *,
                            minor: int) -> dict[str, str | list[str]]:
    source = (uproject.parent / "Source/MetadataHarness/MetadataAnalysis.cpp").resolve()
    directory = (unreal_repo / "Engine/Source").resolve()
    build_root = uproject.parent / "Intermediate/Build/Linux"
    artifact, compiler, arguments = _read_ue4_compile_arguments(build_root, source, config, minor=minor)

    if minor <= 21:
        # Forward forced includes to the frontend to bypass adjacent .gch files.
        for index in reversed(range(len(arguments))):
            if arguments[index] == "-include" and (index == 0 or arguments[index - 1] != "-Xclang"):
                arguments[index:index + 1] = ["-Xclang", "-include", "-Xclang"]

    # UE4's Linux toolchain uses the bundled SDK directory as its sysroot.
    sysroot = next((arg.partition("=")[2] for arg in arguments if arg.startswith("--sysroot=")), None)
    if sysroot is None and container_execution.get() is not None:
        command = _native_container_compile_arguments(unreal_repo.parent, directory, arguments, compiler=compiler)
        return {"file": str(source), "arguments": command, "directory": str(directory)}

    toolchain = (directory / sysroot / "bin") if sysroot is not None else legacy_linux_toolchain_bin(minor, unreal_repo)
    if toolchain is None:
        raise FileNotFoundError(f"No clang++ for {artifact}")
    clang = (toolchain / "clang++").resolve()
    if not clang.is_file():
        raise FileNotFoundError(f"No Clang compiler at {clang} for {artifact}")
    if sysroot is None:
        arguments[:0] = legacy_linux_sysroot_args(toolchain)

    return {"file": str(source), "arguments": [str(clang), *arguments], "directory": str(directory)}


def _read_ue4_compile_arguments(build_root: Path, source: Path, config: str, *,
                                minor: int) -> tuple[Path, str | None, list[str]]:
    target_path = ("metadataharness", config.casefold(), "metadataharness")
    if minor <= 19:
        # Legacy Linux UBT can append a hexadecimal hash of the compiler arguments.
        response_name = re.compile(rf"{re.escape(source.name)}\.o(?:[0-9A-Fa-f]{{1,8}})?\.rsp")
    else:
        response_name = re.compile(rf"{re.escape(source.name)}\.o\.rsp")
    candidates = [
        path for path in build_root.rglob(f"{source.name}.o*.rsp")
        if response_name.fullmatch(path.name)
        and tuple(part.casefold() for part in path.parent.relative_to(build_root).parts[-3:]) == target_path
    ]
    if len(candidates) > 1:
        matches = "\n".join(str(path) for path in sorted(candidates))
        raise ValueError(
            f"Found {len(candidates)} matching Linux {config} response files for {source.name}.\n"
            f"{matches}. Clean the build after changing any flags!"
        )

    compiler = None
    if candidates:
        artifact, = candidates
        arguments = shlex.split(artifact.read_text(encoding="utf-8-sig"))
    elif minor <= 18:
        artifact, compiler, arguments = _read_action_history(build_root, source.name, config, minor=minor)
    else:
        raise FileNotFoundError(f"No Linux {config} response file for {source.name} under {build_root}")

    if str(source) not in arguments:
        raise ValueError(f"No compile command for {source} in {artifact}")
    return artifact, compiler, arguments


def _read_action_history(build_root: Path, source_name: str, config: str, *,
                         minor: int) -> tuple[Path, str, list[str]]:
    histories = list(build_root.glob("*/MetadataHarness/ActionHistory.bin"))
    if minor <= 3:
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


def _native_container_compile_arguments(intermediate: Path, directory: Path, arguments: list[str], *,
                                        compiler: str | None = None) -> list[str]:
    container = container_execution.get()
    assert container is not None
    if compiler is None:
        _, path = execute(["which", "clang++"], cwd=directory, close_stdin=True)
        compiler = path.strip()
    _, banner = execute([compiler, "--version"], cwd=directory, close_stdin=True)
    abi = get_clang_abi_compat_version(banner, compiler)

    # The host parser reads the same libc headers as the container's native compiler.
    sysroot = intermediate / ".uemeta" / "container-sysroots" / container.container_id[:12]
    if not (sysroot / "usr/include").is_dir():
        sysroot.parent.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(dir=sysroot.parent) as temp:
            staging = Path(temp) / "sysroot"
            (staging / "usr").mkdir(parents=True)
            execute(["cp", "-RL", "/usr/include", staging / "usr/include"], cwd=directory, close_stdin=True)
            staging.rename(sysroot)
    arguments = [argument for argument in arguments if argument != "-I/usr/include"]
    return [compiler, f"--sysroot={sysroot}", f"-fclang-abi-compat={abi}", *arguments]
