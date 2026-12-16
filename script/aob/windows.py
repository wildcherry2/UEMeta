import logging
from collections import defaultdict
from mmap import ACCESS_READ, mmap
from pathlib import Path

from lief import PE
from purepdb import PDB

from proto.TopLevel_pb2 import FunctionLocations, MangledNames
from utility.hashable import HashableFunctionLocation, HashableId

from .masking import mask_code


def resolve_aobs(mangled_names: MangledNames, debug_symbol_path: Path, binary_path: Path) -> FunctionLocations:
    locations = FunctionLocations()
    mangle_map = _index_locations(mangled_names, locations)
    if not mangle_map:
        return locations

    pe = PE.parse(str(binary_path))
    if pe is None:
        raise ValueError(f"Could not parse {binary_path} as a Windows PE image.")

    logging.info("Reading PDB from %s", debug_symbol_path)
    with (
        binary_path.open("rb") as binary,
        mmap(binary.fileno(), 0, access=ACCESS_READ) as image,
        PDB.open(str(debug_symbol_path)) as pdb,
    ):
        _fill_locations(pdb, pe, image, mangle_map)

    return locations


def _index_locations(mangled_names: MangledNames,
                     locations: FunctionLocations) -> dict[str, set[tuple[HashableFunctionLocation, bool]]]:
    mangle_map: dict[str, set[tuple[HashableFunctionLocation, bool]]] = defaultdict(set)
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


def _fill_locations(pdb: PDB, pe: PE.Binary, image: mmap,
                    mangle_map: dict[str, set[tuple[HashableFunctionLocation, bool]]]) -> None:
    for function in pdb.functions():
        if function.source != "proc" or function.rva is None or not function.code_size:
            continue
        mask = None
        for name in function.names:
            if not (targets := mangle_map.get(name)):
                continue
            if mask is None:
                mask = _mask_range(image, pe, function.rva, function.code_size)
                if mask is None:
                    break
            for location, is_c2 in targets:
                location.add_aob(mask, is_inlined=False, is_c2=is_c2)

    for site in pdb.inline_sites():
        if not (targets := mangle_map.get(site.name)):
            continue
        for offset, size in site.ranges:
            rva = pdb.to_rva(site.segment, offset)
            if rva is None or size <= 0:
                continue
            mask = _mask_range(image, pe, rva, size)
            if mask is not None:
                for location, is_c2 in targets:
                    location.add_aob(mask, is_inlined=True, is_c2=is_c2)


def _mask_range(image: mmap, pe: PE.Binary, rva: int, size: int) -> str | None:
    start = pe.rva_to_offset(rva)
    section = pe.section_from_offset(start)
    if section is None or not section.pointerto_raw_data:
        return None

    # LIEF can return the RVA itself when it finds no mapping. Require backing bytes in both ranges.
    raw_size = section.sizeof_raw_data
    end = start + size
    if (section.virtual_address <= rva and
        rva + size <= section.virtual_address + raw_size and
        end <= min(len(image), section.pointerto_raw_data + raw_size)):
        return mask_code(image[start:end], rva)
    return None
