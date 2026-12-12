import json
import logging
import os
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path
from tempfile import TemporaryDirectory
from upg.build.get_ubt_env import get_ubt_env
from upg.build.get_legacy_linux_toolchain import install_legacy_linux_toolchain, legacy_linux_toolchain_bin
from upg.setup.constants import LOCAL_GIT_DEPS, CDN_DEPS, REMOTE_GIT_DEPS
from utility import execute, ExecuteOutputOptions
from utility.execute import container_execution
from urllib.request import Request, urlopen

# versions 4.11 to 5.1 (patches included) have broken gitdeps that need replacement before running setup
# versions 4.6 to 4.10 (patches included) have broken gitdeps and use manually extracted dependencies
# prior versions have their dependencies in the release assets
# versions 5.2+ have working setup scripts

# Setup refers to the step of running the setup script after unreal checks out/clones, usually done via git hooks,
# but it's very buggy on a majority of versions that are more than a year old so we manually patch versions < 5.2
def setup(major: int, minor: int, patch: int, repo_root: Path, pat: str,
          env: dict[str, str] | None = None):
    if (repo_root / ".setup").exists():
        logging.info("Repo already setup for this version!")
        return
    if major == 5:
        env = get_ubt_env() | (env or {})
    version = (major, minor)
    if version >= (4, 11):
        if version < (5, 2):
            patch_gitdeps(major, minor, patch, repo_root)
        if sys.platform == "linux" and version <= (4, 20) and container_execution.get() is None:
            patch_ue420_linux_mono_packages(repo_root)
            if minor <= 19:
                patch_legacy_linux_desktop_tools(repo_root)
            if toolchain := legacy_linux_toolchain_bin(minor, repo_root):
                install_legacy_linux_toolchain(toolchain)
                patch_legacy_linux_toolchain_packages(repo_root)
                env = get_ubt_env(major, minor, unreal_root=repo_root) | (env or {})
        run_setup_script(repo_root, env, force=not (sys.platform == "linux" and version <= (5, 0)))
    elif major == 4 and 6 <= minor < 11:
        path = download_deps_from_cdn(major, minor, repo_root.parent / "zips")
        untar(path, repo_root)
    elif major == 4 and minor < 6:
        for path in download_deps_from_github(major, minor, patch, repo_root.parent / "zips", pat):
            unzip(path, repo_root)
    else:
        raise Exception(f"Unhandled version {major}-{minor}-{patch}")

    with open(repo_root / ".setup", "w") as setup_file:
        pass


def patch_ue420_linux_mono_packages(root: Path) -> None:
    if not shutil.which("apt-cache"):
        return
    package = subprocess.run(["apt-cache", "show", "mono-devel"], capture_output=True, text=True)
    if package.returncode or not re.search(r"^Depends:.*\bmono-libraries\b", package.stdout, re.MULTILINE):
        return

    script = root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    contents = script.read_text(encoding="utf-8")
    # Consolidated Mono packages supply these tools and assemblies via mono-devel.
    patched = re.sub(r'DEPS="[^"]*"',
                     lambda match: re.sub(r"\b(?:mono-xbuild|mono-dmcs|libmono-[\w.-]+)(?=\s)", "", match[0]),
                     contents)
    if patched != contents:
        script.write_text(patched, encoding="utf-8")


def patch_legacy_linux_toolchain_packages(root: Path) -> None:
    script = root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    contents = script.read_text(encoding="utf-8")
    marker = "# Use the locally provisioned Epic Clang and LLD."
    if marker not in contents:
        loop = "    for DEP in $DEPS; do\n"
        if loop not in contents:
            raise ValueError(f"Could not locate the APT dependency loop in {script}")
        script.write_text(contents.replace(loop, loop + f"      {marker}\n"
                                           '      case "$DEP" in clang-[0-9]*|lld-[0-9]*|llvm) continue ;; esac\n', 1),
                          encoding="utf-8")


def patch_legacy_linux_desktop_tools(root: Path) -> None:
    script = root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    if not script.is_file():
        return
    contents = script.read_text(encoding="utf-8")
    # Desktop caches are optional on headless builders, where these tools may be absent.
    patched = re.sub(
        r"^([ \t]*)(update-(?:desktop|mime)-database)([ \t]+[^\n]+)$",
        lambda match: f"{match[1]}if command -v {match[2]} >/dev/null 2>&1; then {match[2]}{match[3]}; fi",
        contents,
        flags=re.MULTILINE,
    )
    if patched != contents:
        script.write_text(patched, encoding="utf-8")

def run_setup_script(root: Path, env: dict[str, str] | None = None, *, force: bool = True):
    # Older Linux Setup.sh adds --prompt itself. GitDependencies rejects it with --force.
    args = ["--force"] if force else []
    if sys.platform == "win32":
        execute([root / "Setup.bat", *args], cwd=root, addl_env=env)
    elif sys.platform == "linux":
        execute([root / "Setup.sh", *args], cwd=root, addl_env=env)

def patch_gitdeps(major: int, minor: int, patch: int, root: Path):
    if major == 4:
        # A UE4 minor branch points at its latest patch release.
        version_file = root / "Engine/Build/Build.version"
        if version_file.is_file():
            version = json.loads(version_file.read_text(encoding="utf-8-sig"))
            if (version["MajorVersion"], version["MinorVersion"]) == (major, minor):
                patch = version["PatchVersion"]
    path = LOCAL_GIT_DEPS[major][minor].get(patch)
    if path is None:
        raise Exception(f"No local gitdeps for version {major}.{minor}.{patch}")
    target = root / "Engine" / "Build" / "Commit.gitdeps.xml"
    if not target.exists() or not target.is_file():
        raise Exception(f"No repo gitdeps for version {major}.{minor}.{patch}")
    shutil.copy2(path, target)

    # Epic's CDN returns 403 for this pack, which contains only the Avid license PDF.
    if b'<Pack Hash="60079f44b8b7b6c3f432fb78bff5b16074a33000"' not in path.read_bytes():
        return

    rule = "/Engine/Source/ThirdParty/Licenses/Avid_DNxHD_v2.5.2.37_License.pdf"
    ignore_path = root / ".gitdepsignore"
    rules = ignore_path.read_text(encoding="utf-8-sig") if ignore_path.exists() else ""
    if rule not in rules.splitlines():
        separator = "\n" if rules and not rules.endswith("\n") else ""
        with ignore_path.open("a", encoding="utf-8") as ignore_file:
            ignore_file.write(f"{separator}{rule}\n")

def download_deps_from_cdn(major: int, minor: int, cache_dir: Path) -> Path:
    out_path = cache_dir / f"{major}-{minor}.tar.zst"
    for archive in (out_path, cache_dir / f"UE_{major}.{minor}_setup.tar.zst"):
        if archive.is_file():
            return archive

    cache_dir.mkdir(parents=True, exist_ok=True)
    logging.info("Downloading UE %d.%d dependencies from MEGA...", major, minor)
    with TemporaryDirectory(dir=cache_dir) as download_dir:
        execute([get_mega_get(), CDN_DEPS[major][minor], download_dir],
                fail_msg="MEGAcmd download failed", output=ExecuteOutputOptions.FILE | ExecuteOutputOptions.STDOUT,
                capture_to_file=True, close_stdin=True, on_host=True)
        files = [path for path in Path(download_dir).rglob("*") if path.is_file()]
        if len(files) != 1:
            raise ValueError(f"MEGAcmd downloaded {len(files)} files for UE {major}.{minor}, expected one.")
        files[0].replace(out_path)
    return out_path


def get_mega_get() -> Path:
    candidates = [os.environ.get("UEMETA_MEGA_GET"), shutil.which("mega-get")]
    for key in ("LOCALAPPDATA", "ProgramFiles", "ProgramFiles(x86)"):
        if root := os.environ.get(key):
            candidates.append(str(Path(root) / "MEGAcmd/mega-get.bat"))
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return Path(candidate)
    raise FileNotFoundError("Install MEGAcmd or set UEMETA_MEGA_GET to its mega-get command.")

# fetch from github
def download_deps_from_github(major: int, minor: int, patch: int, cache_dir: Path, pat: str) -> list[Path]:
    urls = REMOTE_GIT_DEPS[major][minor].get(patch)
    if not urls:
        raise Exception(f"No known remote git deps for version {major}.{minor}.{patch}!")
    version_cache = cache_dir / f"{major}.{minor}.{patch}"
    version_cache.mkdir(exist_ok=True, parents=True)
    paths = []
    for index, url in enumerate(urls, start=1):
        out_path = version_cache / f"Required_{index}of{len(urls)}.zip"
        logging.info(f"Downloading dependency from {url} to {out_path}...")
        if not out_path.exists():
            if not pat:
                raise ValueError("A GitHub PAT is required to fetch older Unreal dependencies.")
            headers = {"Accept": "application/octet-stream", "User-Agent": "curl", "Authorization": f"token {pat}"}
            download_path = out_path.with_suffix(".download")
            with urlopen(Request(url, headers=headers)) as response:
                with download_path.open("wb") as download_file:
                    shutil.copyfileobj(response, download_file)
            download_path.replace(out_path)
        paths.append(out_path)
    logging.info(f"Downloaded dependencies from github!")
    return paths

def untar(in_tar_zst: Path, out_dir: Path):
    if not in_tar_zst.exists() or not in_tar_zst.is_file():
        raise FileNotFoundError(f"{in_tar_zst} is not an existing file!")
    if in_tar_zst.suffix != ".zst":
        raise Exception(f"{in_tar_zst} is not a tar.zst file!")
    if not out_dir.exists() or not out_dir.is_dir():
        raise NotADirectoryError(f"{out_dir} is not an existing directory!")

    logging.info(f"Extracting {in_tar_zst}...")
    with tarfile.open(in_tar_zst, mode="r:zst") as tar:
        tar.extractall(out_dir)

def unzip(in_zip: Path, out_dir: Path):
    if not in_zip.exists() or not in_zip.is_file():
        raise FileNotFoundError(f"{in_zip} is not an existing file!")
    if not in_zip.suffix == ".zip":
        raise Exception(f"{in_zip} is not a zip file!")
    if not out_dir.exists() or not out_dir.is_dir():
        raise NotADirectoryError(f"{out_dir} is not an existing directory!")
    logging.info(f"Extracting {in_zip}...")
    with zipfile.ZipFile(in_zip, mode="r") as archive:
        for member in archive.infolist():
            try:
                archive.extract(member, out_dir)
            except zipfile.BadZipFile as error:
                if not str(error).startswith("Bad CRC-32"):
                    raise
                logging.warning(f"Bad CRC in {in_zip.name} for {member.filename}. Continuing with the other entries.")
