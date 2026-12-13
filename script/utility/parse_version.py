import re


_VERSION_PATTERN = re.compile(r"(\d+)\.(\d+)(?:\.(\d+))?(?:-\S+)?")


def parse_version(version: str) -> tuple[int, int, int]:
    """Parse a version or tag into major, minor, and patch. Default the patch to zero."""
    match = _VERSION_PATTERN.fullmatch(version)
    if match is None:
        raise ValueError(f"Invalid version {version!r}. Expected major.minor[.patch][-tag].")

    major, minor, patch = match.groups()
    return int(major), int(minor), int(patch or "0")
