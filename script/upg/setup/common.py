import json
import logging
import shutil
import zipfile
from pathlib import Path
from urllib.request import Request, urlopen

from .constants import LOCAL_GIT_DEPS, REMOTE_GIT_DEPS


def setup_is_current(marker: Path) -> bool:
    if marker.exists():
        logging.info("Repo already setup for this version!")
        return True
    return False


def extract_release_dependencies(major: int, minor: int, patch: int, repo_root: Path, pat: str) -> None:
    if not repo_root.is_dir():
        raise NotADirectoryError(f"{repo_root} is not an existing directory!")

    for archive in download_deps_from_github(major, minor, patch, repo_root.parent / "zips", pat):
        unzip(archive, repo_root)


def patch_gitdeps(major: int, minor: int, patch: int, root: Path):
    target = root / "Engine/Build/Commit.gitdeps.xml"
    if not target.is_file():
        raise Exception(f"No repo gitdeps for version {major}.{minor}.{patch}")

    if major == 4:
        # A UE4 minor branch points at its latest patch release.
        version_file = root / "Engine/Build/Build.version"
        if version_file.is_file():
            version = json.loads(version_file.read_text(encoding="utf-8-sig"))
            if (version["MajorVersion"], version["MinorVersion"]) == (major, minor):
                patch = version["PatchVersion"]
    path = LOCAL_GIT_DEPS.get(major, {}).get(minor, {}).get(patch)
    if path is None:
        raise Exception(f"No local gitdeps for version {major}.{minor}.{patch}")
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


def download_deps_from_github(major: int, minor: int, patch: int, cache_dir: Path, pat: str) -> list[Path]:
    urls = REMOTE_GIT_DEPS.get(major, {}).get(minor, {}).get(patch)
    if not urls:
        raise Exception(f"No known remote git deps for version {major}.{minor}.{patch}!")
    version_cache = cache_dir / f"{major}.{minor}.{patch}"
    paths = [version_cache / f"Required_{index}of{len(urls)}.zip" for index in range(1, len(urls) + 1)]
    if not pat:
        if any(not path.exists() for path in paths):
            raise ValueError("A GitHub PAT is required to fetch older Unreal dependencies.")
        return paths

    version_cache.mkdir(exist_ok=True, parents=True)
    for url, out_path in zip(urls, paths):
        logging.info(f"Downloading dependency from {url} to {out_path}...")
        if out_path.exists():
            continue
        request = Request(url, headers={"Accept": "application/octet-stream", "User-Agent": "curl"})
        request.add_unredirected_header("Authorization", f"token {pat}")
        download_path = out_path.with_suffix(".download")
        with urlopen(request) as response, download_path.open("wb") as download_file:
            shutil.copyfileobj(response, download_file)
        download_path.replace(out_path)

    logging.info("Downloaded dependencies from github!")
    return paths


def unzip(in_zip: Path, out_dir: Path):
    if not in_zip.is_file():
        raise FileNotFoundError(f"{in_zip} is not an existing file!")
    if in_zip.suffix != ".zip":
        raise Exception(f"{in_zip} is not a zip file!")
    if not out_dir.is_dir():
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
