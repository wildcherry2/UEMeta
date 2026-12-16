# This part is still an AI prototype

from functools import cache

from iced_x86 import Decoder, EncodingKind, OpCodeInfo, OpCodeTableKind


_HEX_BYTES = tuple(f"{byte:02X}" for byte in range(256))
_LEGACY_PREFIXES = frozenset((0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF0, 0xF2, 0xF3,
                              *range(0x40, 0x50)))
_OPCODE_ESCAPE_SIZES = {
    OpCodeTableKind.NORMAL: 0,
    OpCodeTableKind.T0F: 1,
    OpCodeTableKind.T0F38: 2,
    OpCodeTableKind.T0F3A: 2,
}
_VECTOR_PREFIX_SIZES = {0xC4: 3, 0xC5: 2, 0x62: 4, 0x8F: 3}
_VECTOR_ENCODINGS = frozenset((EncodingKind.VEX, EncodingKind.EVEX, EncodingKind.XOP, EncodingKind.MVEX))


def mask_code(code: bytes, rva: int) -> str | None:
    wildcards = bytearray(len(code))
    decoder = Decoder(64, code, ip=rva)
    for instruction in decoder:
        if instruction.is_invalid:
            continue
        start = decoder.position - instruction.len
        offsets = decoder.get_constant_offsets(instruction)
        for offset, size in ((offsets.displacement_offset, offsets.displacement_size),
                             (offsets.immediate_offset, offsets.immediate_size),
                             (offsets.immediate_offset2, offsets.immediate_size2)):
            wildcards[start + offset:start + offset + size] = b"\1" * size

        encoded = code[start:decoder.position]
        for offset in _addressing_wildcards(instruction.code, encoded):
            wildcards[start + offset] = 1

    if 0 not in wildcards:
        return None
    return " ".join("??" if wildcard else _HEX_BYTES[byte] for byte, wildcard in zip(code, wildcards))


@cache
def _modrm_opcode(code: int) -> tuple[int, int, bool] | None:
    opcode = OpCodeInfo(code)
    has_selector = opcode.is_group or opcode.is_rm_group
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

    # Group instructions use part of ModR/M to select the opcode.
    offsets = [] if has_selector else [modrm]
    if (encoded[modrm] & 0xC7) in (0x04, 0x44, 0x84) and modrm + 1 < len(encoded):
        offsets.append(modrm + 1)  # SIB encodes the scale, index and base.
    return tuple(offsets)
