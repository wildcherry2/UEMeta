import re
import sys
from pathlib import Path
from subprocess import run


def generate_proto() -> None:
    build = Path(__file__).resolve().parent.parent.parent / "proto" / "build.py"
    dest = Path(__file__).resolve().parent.parent / "proto"

    dest.mkdir(parents=True, exist_ok=True)
    run([sys.executable, str(build), "--language", "python", "--output", str(dest)],
        cwd=build.parent, check=True)

    siblings = {path.stem for path in dest.glob("*_pb2.py")}
    for path in dest.glob("*_pb2.py*"):
        source = path.read_text(encoding="utf-8")
        for sibling in sorted(siblings):
            source = re.sub(rf"^import {re.escape(sibling)} as ", f"from . import {sibling} as ", source,
                            flags=re.MULTILINE)
        path.write_text(source, encoding="utf-8")

    (dest / "__init__.py").write_text(
        "from . import TopLevel_pb2\nfrom . import Enums_pb2\nfrom . import VersionedPrimitives_pb2\n",
        encoding="utf-8",
    )
