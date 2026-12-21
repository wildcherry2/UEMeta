from pathlib import Path

from proto.TopLevel_pb2 import FunctionLocations

from .masking import MaskType, generate_patterns, generate_pattern
from .common import parse_mangled_targets, write_resolved_targets

__all__ = ["resolve_aobs", "MaskType", "generate_pattern", "generate_patterns"]

def resolve_aobs(*, mangled_targets_path: Path, debug_sym_path: Path | None = None, binary_path: Path,
                 resolved_targets_path: Path | None = None) -> FunctionLocations:
    """Resolve signatures from PE/PDB or from ELF with embedded or separate DWARF."""
    if not mangled_targets_path.is_file():
        raise FileNotFoundError(f"Mangled targets file does not exist at {mangled_targets_path}")
    if not binary_path.is_file():
        raise FileNotFoundError(f"Binary file does not exist at {binary_path}")
    if debug_sym_path is not None and not debug_sym_path.is_file():
        raise FileNotFoundError(f"Debug symbols file does not exist at {debug_sym_path}")

    if resolved_targets_path is None:
        resolved_targets_path = mangled_targets_path.with_name(f"aob.targets.{mangled_targets_path.name}")
    if resolved_targets_path.suffix.casefold() != mangled_targets_path.suffix.casefold():
        raise ValueError("The mangled and resolved targets must use the same file format.")
    if resolved_targets_path.resolve() in {
        path.resolve() for path in (mangled_targets_path, debug_sym_path, binary_path) if path is not None
    }:
        raise ValueError("The resolved targets path must refer to a separate file.")

    with binary_path.open("rb") as binary:
        magic = binary.read(4)
    targets = parse_mangled_targets(mangled_targets_path)
    if magic == b"\x7fELF":
        from . import linux

        resolved = linux.resolve_aobs(targets, debug_sym_path, binary_path)
    elif magic.startswith(b"MZ"):
        from . import windows

        if debug_sym_path is None:
            raise ValueError("A PDB path is required for Win64 AOB generation.")
        resolved = windows.resolve_aobs(targets, debug_sym_path, binary_path)
    else:
        raise ValueError(f"Expected a PE or ELF image at {binary_path}.")

    write_resolved_targets(resolved_targets_path, resolved)
    return resolved
