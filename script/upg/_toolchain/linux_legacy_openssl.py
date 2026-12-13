import hashlib
import logging
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.request import urlopen


# Debian bullseye-security libssl1.1 (1.1.1w-0+deb11u8, amd64).
PACKAGE_URL = "https://snapshot.debian.org/file/65ba06d39628536d27e45867f4c937c5df361309"
PACKAGE_SHA256 = "dcc68a543de6cb955a57077b66dcdb15f61d1e31e072f2c6cc4082c37da1b00d"
LIBRARIES = ("libcrypto.so.1.1", "libssl.so.1.1")


def get_legacy_linux_openssl(unreal_root: Path) -> Path:
    lib_dir = unreal_root.parent / ".uemeta" / "openssl-1.1.1w-deb11u8-amd64"
    if all((lib_dir / name).is_file() for name in LIBRARIES):
        return lib_dir

    lib_dir.mkdir(parents=True, exist_ok=True)
    logging.info("Downloading OpenSSL 1.1 for the UE 5.0 Linux .NET SDK")
    with TemporaryDirectory(dir=lib_dir) as directory:
        staging = Path(directory)
        package = staging / "libssl1.1.deb"
        with urlopen(PACKAGE_URL, timeout=30) as response:
            package.write_bytes(response.read())
        with package.open("rb") as archive:
            if hashlib.file_digest(archive, "sha256").hexdigest() != PACKAGE_SHA256:
                raise ValueError("OpenSSL 1.1 compatibility package did not match the Debian SHA-256 checksum.")
        subprocess.run(["dpkg-deb", "-x", package, staging], check=True)
        extracted = staging / "usr/lib/x86_64-linux-gnu"
        for name in LIBRARIES:
            (extracted / name).replace(lib_dir / name)
    return lib_dir
