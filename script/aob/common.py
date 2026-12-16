from pathlib import Path
from tempfile import NamedTemporaryFile

from google.protobuf.json_format import MessageToJson, Parse

from proto.TopLevel_pb2 import FunctionLocations, MangledNames


def parse_mangled_targets(targets_path: Path) -> MangledNames:
    suffix = targets_path.suffix.casefold()
    if suffix == ".json":
        return Parse(targets_path.read_text(encoding="utf-8"), MangledNames())
    if suffix == ".bin":
        return MangledNames.FromString(targets_path.read_bytes())
    raise ValueError(f"Unsupported mangled targets file type {targets_path.suffix!r}.")


def write_resolved_targets(targets_path: Path, locations: FunctionLocations) -> None:
    suffix = targets_path.suffix.casefold()
    if suffix == ".json":
        payload = (MessageToJson(locations) + "\n").encode("utf-8")
    elif suffix == ".bin":
        payload = locations.SerializeToString()
    else:
        raise ValueError(f"Unsupported resolved targets file type {targets_path.suffix!r}.")

    temporary = NamedTemporaryFile(dir=targets_path.parent, delete=False)
    temporary_path = Path(temporary.name)
    try:
        with temporary:
            temporary.write(payload)
        temporary_path.replace(targets_path)
    finally:
        temporary_path.unlink(missing_ok=True)
