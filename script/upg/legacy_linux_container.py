import hashlib
import logging
import os
import re
import shutil
from contextlib import contextmanager
from pathlib import Path
from tempfile import TemporaryDirectory

from utility.execute import ContainerExecution, container_execution, execute


def linux_container_profile(version: tuple[int, int]) -> str:
    if version <= (4, 5):
        return "ue4-through-5.yaml"
    if version <= (4, 18):
        return "ue4-6-through18.yaml"
    if version <= (4, 20):
        return "ue4-19-to-20.yaml"
    if version < (5, 0):
        return "ue4-21-and-later.yaml"
    return "ue5-0.yaml"


@contextmanager
def legacy_linux_container(version: tuple[int, int], version_name: str, intermediate: Path, *,
                           cleanup_container: bool = False):
    if shutil.which("docker") is None:
        raise RuntimeError("Install the Docker CLI and Compose plugin for legacy Linux builds.")
    try:
        from python_on_whales import ClientNotFoundError, DockerClient, DockerException
    except ImportError as exc:
        raise RuntimeError("Install script/requirements.txt to use the legacy Linux Docker build.") from exc

    intermediate = intermediate.resolve()
    repository = Path(__file__).resolve().parents[2]
    compose_dir = Path(__file__).resolve().with_name("docker")
    uid, gid = os.getuid(), os.getgid()
    fingerprint = hashlib.sha256(repr((version_name, intermediate, repository, uid, gid)).encode()).hexdigest()[:12]
    version_slug = re.sub(r"[^a-z0-9_-]", "-", version_name.lower())[:40]
    name = f"uemeta-linux-{version_slug}-{fingerprint}"
    settings = {
        "UEMETA_REPOSITORY": str(repository),
        "UEMETA_INTERMEDIATE": str(intermediate),
        "UEMETA_ENGINE_VERSION": version_name,
        "UEMETA_UID": str(uid),
        "UEMETA_GID": str(gid),
    }
    with TemporaryDirectory(prefix="uemeta-compose-") as directory:
        env_file = Path(directory) / "mounts.env"
        # Single-quoted Compose env values preserve spaces and literal dollar signs.
        env_file.write_text("".join(key + "='" + value.replace("'", "\\'") + "'\n"
                                    for key, value in settings.items()), encoding="utf-8")
        client = DockerClient(compose_files=[compose_dir / "compose.yaml", compose_dir / linux_container_profile(version)],
                              compose_env_files=[env_file], compose_project_name=name)
        completed = False
        try:
            try:
                client.compose.up(detach=True, build=True)
                container, = client.compose.ps(services=["unreal"])
            except (ClientNotFoundError, DockerException, OSError) as exc:
                raise RuntimeError(f"Could not start Docker Compose project {name}: {exc}") from exc

            logging.info("Using Docker container %s (Compose project %s)", container.name, name)
            yield ContainerExecution(container.id, f"{uid}:{gid}")
            completed = True
        finally:
            if cleanup_container:
                try:
                    client.compose.down(remove_images="local")
                except (ClientNotFoundError, DockerException, OSError) as exc:
                    message = f"Could not remove Docker Compose project {name} and its image: {exc}"
                    if completed:
                        raise RuntimeError(message) from exc
                    logging.warning(message)


def native_container_compile_arguments(intermediate: Path, directory: Path, arguments: list[str], *,
                                       compiler: str | None = None) -> list[str]:
    container = container_execution.get()
    assert container is not None
    if compiler is None:
        _, path = execute(["which", "clang++"], cwd=directory, close_stdin=True)
        compiler = path.strip()
    _, banner = execute([compiler, "--version"], cwd=directory, close_stdin=True)
    version = re.search(r"\bclang version (\d+)\.(\d+)\b", banner)
    if version is None:
        raise ValueError(f"Could not determine Clang ABI for {compiler!r} in the container")
    abi = f"{version[1]}.{version[2]}" if int(version[1]) < 4 else version[1]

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
