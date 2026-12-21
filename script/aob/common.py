from collections import defaultdict
from pathlib import Path
from tempfile import NamedTemporaryFile

from google.protobuf.json_format import MessageToJson, Parse

from proto.TopLevel_pb2 import FunctionLocations, MangledNames
from utility.hashable import HashableFunctionLocation, HashableId

from .masking import MaskType, generate_patterns


LocationTargets = set[tuple[HashableFunctionLocation, bool]]

_NO_OPERANDS = MaskType.NO_IMM | MaskType.NO_MEM_DSP
_NO_EMBEDDED_OPERANDS = _NO_OPERANDS | MaskType.NO_ENCODED_OPERAND
_PATTERN_MASKS = {MaskType.NO_IMM, _NO_OPERANDS, _NO_EMBEDDED_OPERANDS}


def index_locations(mangled_names: MangledNames, locations: FunctionLocations) -> dict[str, LocationTargets]:
    mangle_map: dict[str, LocationTargets] = defaultdict(set)
    by_id: dict[HashableId, HashableFunctionLocation] = {}
    for target in mangled_names.mangled_names:
        if not target.mangled_name and not target.mangled_c2:
            continue
        decl_id = HashableId(target.decl_id)
        location = by_id.get(decl_id)
        if location is None:
            message = locations.function_locations.add()
            message.decl_id.CopyFrom(target.decl_id)
            location = by_id[decl_id] = HashableFunctionLocation(message)
        if target.mangled_name:
            mangle_map[target.mangled_name].add((location, False))
        if target.mangled_c2:
            mangle_map[target.mangled_c2].add((location, True))
    return mangle_map


def make_aob(raw: bytes, rva: int) -> FunctionLocations.FunctionLocation.AOB:
    patterns = generate_patterns(raw, rva, _PATTERN_MASKS)
    return FunctionLocations.FunctionLocation.AOB(
        raw=raw,
        ip=rva,
        no_immediates=patterns[MaskType.NO_IMM] or "",
        no_operands=patterns[_NO_OPERANDS] or "",
        no_embedded_operands=patterns[_NO_EMBEDDED_OPERANDS] or "",
    )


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
