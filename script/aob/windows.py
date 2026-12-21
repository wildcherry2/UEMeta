import logging
from mmap import ACCESS_READ, mmap
from pathlib import Path

from lief import PE
from purepdb import PDB

from proto.TopLevel_pb2 import FunctionLocations, MangledNames

from .common import LocationTargets, index_locations, make_aob


def resolve_aobs(mangled_names: MangledNames, debug_symbol_path: Path, binary_path: Path) -> FunctionLocations:
    locations = FunctionLocations()
    mangle_map = index_locations(mangled_names, locations)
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


def _fill_locations(pdb: PDB, pe: PE.Binary, image: mmap,
                    mangle_map: dict[str, LocationTargets]) -> None:
    for function in pdb.functions():
        if function.source != "proc" or function.rva is None or not function.code_size:
            continue
        aob = None
        for name in function.names:
            if not (targets := mangle_map.get(name)):
                continue
            if aob is None:
                aob = _range_aob(image, pe, function.rva, function.code_size)
                if aob is None:
                    break
            for location, is_c2 in targets:
                location.add_aob(aob, is_inlined=False, is_c2=is_c2)

    for site in pdb.inline_sites():
        if not (targets := mangle_map.get(site.name)):
            continue
        for offset, size in site.ranges:
            rva = pdb.to_rva(site.segment, offset)
            if rva is None or size <= 0:
                continue
            aob = _range_aob(image, pe, rva, size)
            if aob is not None:
                for location, is_c2 in targets:
                    location.add_aob(aob, is_inlined=True, is_c2=is_c2)


def _range_aob(image: mmap, pe: PE.Binary, rva: int, size: int) -> FunctionLocations.FunctionLocation.AOB | None:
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
        return make_aob(image[start:end], rva)
    return None
