# Still an AI prototype

import logging
from collections import defaultdict
from collections.abc import Iterator
from contextlib import ExitStack
from itertools import chain
from pathlib import Path
from typing import BinaryIO

from elftools.dwarf.die import DIE
from elftools.dwarf.dwarfinfo import DWARFInfo
from elftools.dwarf.ranges import BaseAddressEntry, RangeLists, RangeListsPair
from elftools.elf.constants import P_FLAGS
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection
from elftools.elf.segments import Segment

from proto.TopLevel_pb2 import FunctionLocations, MangledNames

from .common import LocationTargets, index_locations, make_aob


def resolve_aobs(mangled_names: MangledNames, debug_symbol_path: Path | None, binary_path: Path) -> FunctionLocations:
    locations = FunctionLocations()
    mangle_map = index_locations(mangled_names, locations)
    if not mangle_map:
        return locations

    with ExitStack() as stack:
        binary = ELFFile(stack.enter_context(binary_path.open("rb")))
        if binary.elfclass != 64 or binary["e_machine"] != "EM_X86_64" or binary["e_type"] not in ("ET_EXEC", "ET_DYN"):
            raise ValueError(f"Expected a linked x86-64 ELF image at {binary_path}.")

        debug_path = debug_symbol_path if debug_symbol_path is not None else binary_path
        debug = binary
        if debug_path.resolve() != binary_path.resolve():
            debug = ELFFile(stack.enter_context(debug_path.open("rb")))
        if not debug.has_dwarf_info(strict=True):
            raise ValueError(f"No DWARF debug info in {debug_path}.")

        logging.info("Reading DWARF from %s", debug_path)
        dwarf = debug.get_dwarf_info(follow_links=False)
        images = (binary,) if debug is binary else (debug, binary)
        alias_targets = _symbol_targets(images, mangle_map)
        _fill_locations(binary, dwarf, mangle_map, alias_targets)
    return locations


def _symbol_targets(images: tuple[ELFFile, ...], mangle_map: dict[str, LocationTargets]) -> dict[int, LocationTargets]:
    # Match ELF symbols separately by address for out-of-line functions.
    # For example, C1 and C2 can share an address and have one DWARF entry.
    by_address: dict[int, LocationTargets] = defaultdict(set)
    for elf in images:
        for section in elf.iter_sections():
            if not isinstance(section, SymbolTableSection):
                continue
            for symbol in section.iter_symbols():
                targets = mangle_map.get(symbol.name)
                if targets and symbol["st_info"]["type"] == "STT_FUNC" and symbol["st_shndx"] != "SHN_UNDEF":
                    by_address[symbol["st_value"]].update(targets)
    return by_address


def _fill_locations(binary: ELFFile, dwarf: DWARFInfo, mangle_map: dict[str, LocationTargets],
                    alias_targets: dict[int, LocationTargets]) -> None:
    load_segments = tuple(binary.iter_segments("PT_LOAD"))
    executable = tuple(segment for segment in load_segments if segment["p_flags"] & P_FLAGS.PF_X)
    if not executable:
        raise ValueError("ELF image has no executable load segment.")
    image_base = min(segment["p_vaddr"] for segment in load_segments)
    range_lists = dwarf.range_lists()

    for cu in dwarf.iter_CUs():
        for die in cu.iter_DIEs():
            if die.tag not in ("DW_TAG_subprogram", "DW_TAG_inlined_subroutine"):
                continue
            if "DW_AT_ranges" not in die.attributes and "DW_AT_high_pc" not in die.attributes:
                continue

            is_inlined = die.tag == "DW_TAG_inlined_subroutine"
            targets = mangle_map.get(_function_name(die))
            if not targets and (is_inlined or not alias_targets):
                continue

            ranges = _code_ranges(die, range_lists)
            if not is_inlined:
                main = _main_range(die, ranges)
                if main is None:
                    continue
                if aliases := alias_targets.get(main[0]):
                    targets = targets | aliases if targets else aliases
                ranges = iter((main,))

            if targets:
                for start, end in ranges:
                    raw = _read_executable_range(binary.stream, executable, start, end)
                    if raw is None:
                        continue
                    aob = make_aob(raw, start - image_base)
                    for location, is_c2 in targets:
                        location.add_aob(aob, is_inlined=is_inlined, is_c2=is_c2)


def _function_name(die: DIE) -> str:
    """Find the recorded name to use for exact target lookup.

    A concrete debug information entry (DIE) describes the code range.
    DW_AT_abstract_origin can point from an inline site to the original
    function's abstract DIE. DW_AT_specification points to a declaration.
    By following these references, we can recover the original linkage name
    even when the compiler emits only inline code and there is no ELF symbol.

    DW_AT_linkage_name gives the object-file name, usually mangled for C++.
    DW_AT_name gives the source name, which overloads can share. Save the
    first source name while looking for a linkage name in the referenced
    entries. If none supplies one, the source name can still match a target
    whose source and linkage names coincide, such as an extern "C" function.
    An inline range with no recorded name matching the target is skipped.
    """
    pending = [die]
    seen: set[DIE] = set()
    name = None
    while pending:
        current = pending.pop()
        if current in seen:
            continue
        seen.add(current)
        attributes = current.attributes
        # DWARF 4 standardized linkage names. GCC uses the MIPS extension in older DWARF.
        linkage = attributes.get("DW_AT_linkage_name") or attributes.get("DW_AT_MIPS_linkage_name")
        if linkage is not None:
            return linkage.value.decode("utf-8", errors="surrogateescape")
        if name is None:
            name = attributes.get("DW_AT_name")
        for reference in ("DW_AT_specification", "DW_AT_abstract_origin"):
            if reference in attributes:
                pending.append(current.get_DIE_from_attribute(reference))
    return name.value.decode("utf-8", errors="surrogateescape") if name is not None else ""


def _code_ranges(die: DIE, range_lists: RangeLists | RangeListsPair | None) -> Iterator[tuple[int, int]]:
    attributes = die.attributes
    ranges = attributes.get("DW_AT_ranges")
    if ranges is not None and range_lists is not None:
        cu_low_pc = die.cu.get_top_DIE().attributes.get("DW_AT_low_pc")
        base = cu_low_pc.value if cu_low_pc is not None else 0
        for entry in range_lists.get_range_list_at_offset(ranges.value, die.cu):
            if isinstance(entry, BaseAddressEntry):
                base = entry.base_address
            elif entry.begin_offset < entry.end_offset:
                offset = 0 if entry.is_absolute else base
                yield offset + entry.begin_offset, offset + entry.end_offset
        return

    low_pc = attributes.get("DW_AT_low_pc")
    high_pc = attributes.get("DW_AT_high_pc")
    if low_pc is not None and high_pc is not None:
        # Address forms include DW_FORM_addrx variants, already resolved by pyelftools.
        end = high_pc.value if high_pc.form.startswith("DW_FORM_addr") else low_pc.value + high_pc.value
        if low_pc.value < end:
            yield low_pc.value, end


def _main_range(die: DIE, ranges: Iterator[tuple[int, int]]) -> tuple[int, int] | None:
    first = next(ranges, None)
    if first is None:
        return None

    entry = first[0]
    entry_pc = die.attributes.get("DW_AT_entry_pc")
    if entry_pc is not None:
        entry = entry_pc.value if entry_pc.form.startswith("DW_FORM_addr") else entry + entry_pc.value

    # A compiler can describe adjacent blocks as separate ranges. Follow the
    # contiguous run from the entry address and stop at the first gap.
    end = entry
    for start, stop in sorted(chain((first,), ranges)):
        if start > end:
            break
        end = max(end, stop)
    return (entry, end) if end > entry else first


def _read_executable_range(image: BinaryIO, segments: tuple[Segment, ...], start: int, end: int) -> bytes | None:
    size = end - start
    for segment in segments:
        address = segment["p_vaddr"]
        if address <= start and end <= address + segment["p_filesz"]:
            image.seek(segment["p_offset"] + start - address)
            raw = image.read(size)
            if len(raw) == size:
                return raw
    return None
