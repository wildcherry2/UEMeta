# This part is still an AI prototype

"""Generate array-of-bytes (AOB) patterns from 64-bit x86 instructions.

The usual byte order is prefixes, opcode, ModR/M, SIB, displacement, then
immediate operands. The opcode and addressing mode determine which fields
are present. Prefixes can change instruction properties such as operand size.

For example, ``add qword ptr [rbx + rcx*4 + 0x10], 7`` encodes as::

    48       83      44      8B   10            07
    prefix   opcode  ModR/M  SIB  displacement  immediate

The pattern is ``48 83 44 ?? ?? ??``. The ModR/M byte contains bits that
select ``add``. The SIB byte encodes ``rbx + rcx*4``, and the last two bytes
hold the memory offset and the value to add.
"""
from enum import Flag, auto
from functools import cache

from iced_x86 import Decoder, EncodingKind, OpCodeInfo, OpCodeTableKind


# Preformat all 256 byte values as two uppercase hex digits for literal AOB bytes.
_HEX_BYTES = tuple(f"{byte:02X}" for byte in range(256))

# Count past these single-byte prefixes to locate the opcode.
# Intel SDM Vol. 2A, sections 2.1.1 and 2.2.1.
_LEGACY_PREFIXES = frozenset((
    0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65,  # ES, CS, SS, DS, FS, and GS segment overrides
    0x66, 0x67,  # Operand-size and address-size overrides
    0xF0, 0xF2, 0xF3,  # LOCK, REPNE, and REP/REPE
    *range(0x40, 0x50),  # REX prefixes (0x40 through 0x4F) in 64-bit mode
))

# Legacy instructions can start their opcode with escape bytes such as 0F 38.
# These bytes select a table that gives meaning to the opcode that follows.
# iced-x86 reports the table separately, so count its escape bytes when
# locating ModR/M after the opcode. Intel SDM Vol. 2A, section 2.1.2.
_OPCODE_ESCAPE_SIZES = {
    OpCodeTableKind.NORMAL: 0,  # Primary opcode map
    OpCodeTableKind.T0F: 1,  # 0F
    OpCodeTableKind.T0F38: 2,  # 0F 38
    OpCodeTableKind.T0F3A: 2,  # 0F 3A
}

# In VEX, EVEX, XOP, and MVEX encodings, the prefix contains the table selection.
# After iced-x86 identifies the encoding, use the lead byte to count the entire
# prefix before the opcode. The length includes the lead byte.
_VECTOR_PREFIX_SIZES = {
    0xC4: 3,  # VEX, Intel SDM Vol. 2A, section 2.3.5
    0xC5: 2,  # VEX, Intel SDM Vol. 2A, section 2.3.5
    0x62: 4,  # EVEX (Intel SDM Vol. 2A, section 2.7.1) and MVEX (Knights Corner, section 3.3)
    0x8F: 3,  # XOP, AMD64 Architecture Programmer's Manual Vol. 4, section 1.2
}
_VECTOR_ENCODINGS = frozenset((EncodingKind.VEX, EncodingKind.EVEX, EncodingKind.XOP, EncodingKind.MVEX))


class MaskType(Flag):
    NONE = 0
    NO_IMM = auto()
    NO_MEM_DSP = auto()  # Displacement bytes in memory operands.
    NO_ENCODED_OPERAND = auto()  # SIB and ModR/M bytes that carry operands only.


def generate_pattern(code: bytes, ip: int, mask_type: MaskType) -> str | None:
    return generate_patterns(code, ip, {mask_type})[mask_type]


def generate_patterns(code: bytes, ip: int, mask_types: set[MaskType]) -> dict[MaskType, str | None]:
    requested = MaskType.NONE
    for mask_type in mask_types:
        requested |= mask_type

    flags_by_byte = _classify_bytes(code, ip, requested.value)
    patterns: dict[MaskType, str | None] = {}
    for mask_type in mask_types:
        flags = mask_type.value
        patterns[mask_type] = (
            " ".join("??" if byte_flags & flags else _HEX_BYTES[byte]
                     for byte, byte_flags in zip(code, flags_by_byte))
            if any(not (byte_flags & flags) for byte_flags in flags_by_byte) else None
        )
    return patterns


def _classify_bytes(code: bytes, ip: int, requested: int) -> bytearray:
    # Record each byte's mask category once, then use it for every requested pattern.
    flags_by_byte = bytearray(len(code))
    if not requested:
        return flags_by_byte

    immediate = MaskType.NO_IMM.value
    displacement = MaskType.NO_MEM_DSP.value
    addressing = MaskType.NO_ENCODED_OPERAND.value
    mask_constants = requested & (immediate | displacement)
    mask_addressing = requested & addressing
    decoder = Decoder(64, code, ip=ip)
    for instruction in decoder:
        if instruction.is_invalid:
            continue
        start = decoder.position - instruction.len
        # iced-x86 gives the offset from the instruction start and the byte count
        # for each constant field. Displacements are offsets in memory operands,
        # including RIP-relative offsets. Immediates include literal operands
        # such as the 7 above. ENTER has two immediate fields.
        if mask_constants:
            offsets = decoder.get_constant_offsets(instruction)
            for offset, size, flag in (
                (offsets.immediate_offset, offsets.immediate_size, immediate),
                (offsets.immediate_offset2, offsets.immediate_size2, immediate),
                (offsets.displacement_offset, offsets.displacement_size, displacement),
            ):
                if size and requested & flag:
                    field_start = start + offset
                    flags_by_byte[field_start:field_start + size] = bytes((flag,)) * size

        if mask_addressing:
            for offset in _addressing_wildcards(instruction.code, code[start:decoder.position]):
                flags_by_byte[start + offset] |= addressing

    return flags_by_byte


@cache
def _modrm_opcode(code: int) -> tuple[int, int, bool] | None:
    opcode = OpCodeInfo(code)
    has_selector = opcode.is_group or opcode.is_rm_group
    # iced-x86 marks ordinary ModR/M operands with /r in the opcode description.
    # For grouped opcodes it records that one of the fields selects the operation.
    if not has_selector and "/r" not in opcode.op_code_string.split():
        return None

    if opcode.encoding == EncodingKind.LEGACY:
        escape_size = _OPCODE_ESCAPE_SIZES.get(opcode.table)
        if escape_size is not None:
            return opcode.encoding, escape_size + opcode.op_code_len, has_selector
    elif opcode.encoding in _VECTOR_ENCODINGS:
        return opcode.encoding, opcode.op_code_len, has_selector
    return None


def _addressing_wildcards(code: int, encoded: bytes) -> tuple[int, ...]:
    layout = _modrm_opcode(code)
    if layout is None:
        return ()

    encoding, opcode_size, has_selector = layout
    prefix_end = next((i for i, byte in enumerate(encoded) if byte not in _LEGACY_PREFIXES), len(encoded))
    if prefix_end == len(encoded):
        return ()

    if encoding in _VECTOR_ENCODINGS:
        vector_size = _VECTOR_PREFIX_SIZES.get(encoded[prefix_end])
        if vector_size is None:
            return ()
        prefix_end += vector_size

    modrm = prefix_end + opcode_size
    if modrm >= len(encoded):
        return ()

    # ModR/M packs three fields into one byte. mod distinguishes register and
    # memory forms, reg usually names a register, and r/m selects a register
    # or memory addressing form. In grouped opcodes a field selects the
    # operation, so keep the whole byte in a byte-level pattern.
    offsets = [] if has_selector else [modrm]
    # A SIB (scale, index, base) byte follows when r/m is 0b100 and mod selects
    # a memory form (0b00, 0b01, or 0b10). 0xC7 keeps those two fields and
    # clears the middle reg bits, leaving 0x04, 0x44, or 0x84 to match.
    # Intel SDM Vol. 2A, Fig. 2-6.
    if (encoded[modrm] & 0xC7) in (0x04, 0x44, 0x84) and modrm + 1 < len(encoded):
        offsets.append(modrm + 1)  # SIB encodes the scale, index and base.
    return tuple(offsets)
