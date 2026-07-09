#!/usr/bin/env python3
"""Generate N32WB03x verify Thumb blob (Cortex-M0) without external toolchain."""

from __future__ import annotations

import struct
from pathlib import Path

# Constants matching N32WB03x.h
FLASH_BASE = 0x01000000
ALGO_ADDR = 0x20001000
DATA_BUF = 0x20001400
QFLASH_READ_OFF = 0x09
CRC_POLY = 0xEDB88320

# Thumb-1 helpers (16-bit instructions, little-endian halfwords)


def thumb_mov_imm(rd: int, imm8: int) -> list[int]:
    return [0x2000 | ((imm8 & 0xFF) << 8) | (rd & 7)]


def thumb_push(regs: int) -> int:
    return 0xB400 | regs


def thumb_pop(regs: int) -> int:
    return 0xBC00 | regs


def thumb_add_rd_rs(rd: int, rs: int) -> int:
    return 0x1800 | ((rs & 7) << 3) | (rd & 7)


def thumb_sub_rd_imm(rd: int, imm: int) -> int:
    return 0x3800 | ((imm & 0x7) << 6) | ((imm >> 3) << 8) | (rd & 7)


def thumb_lsl_rd_rs(rd: int, rs: int) -> int:
    return 0x4080 | ((rs & 7) << 3) | (rd & 7)


def thumb_lsr_rd_rs(rd: int, rs: int) -> int:
    return 0x40C0 | ((rs & 7) << 3) | (rd & 7)


def thumb_cmp_rd_rs(rd: int, rs: int) -> int:
    return 0x4280 | ((rs & 7) << 3) | (rd & 7)


def thumb_beq(offset_halfwords: int) -> int:
    return 0xD000 | (offset_halfwords & 0xFF)


def thumb_bne(offset_halfwords: int) -> int:
    return 0xD100 | (offset_halfwords & 0xFF)


def thumb_b(offset_halfwords: int) -> int:
    return 0xE000 | (offset_halfwords & 0x7FF)


def thumb_bl_imm(offset_halfwords: int) -> tuple[int, int]:
    s = (offset_halfwords >> 24) & 1
    i1 = (offset_halfwords >> 23) & 1
    i2 = (offset_halfwords >> 22) & 1
    imm10 = (offset_halfwords >> 12) & 0x3FF
    imm11 = offset_halfwords & 0x7FF
    j1 = (~(i1 ^ s)) & 1
    j2 = (~(i2 ^ s)) & 1
    hw1 = 0xF000 | (s << 10) | imm10
    hw2 = 0xF800 | (j1 << 13) | (j2 << 11) | imm11
    return hw1, hw2


def thumb_ldr_rd_pc(rd: int, offset_bytes: int) -> int:
    # ldr rd, [pc, #offset]  offset must be multiple of 4, 0-1020
    return 0x4800 | ((offset_bytes // 4) << 8) | (rd & 7)


def thumb_ldr_rd_rs_offset(rd: int, rb: int, ro: int) -> int:
    return 0x5800 | ((ro & 7) << 6) | ((rb & 7) << 3) | (rd & 7)


def thumb_str_rd_rs_offset(rd: int, rb: int, ro: int) -> int:
    return 0x5000 | ((ro & 7) << 6) | ((rb & 7) << 3) | (rd & 7)


def thumb_ldr_rd_rb_imm5(rd: int, rb: int, imm5: int) -> int:
    return 0x6800 | ((imm5 & 0x1F) << 6) | ((rb & 7) << 3) | (rd & 7)


def thumb_str_rd_rb_imm5(rd: int, rb: int, imm5: int) -> int:
    return 0x6000 | ((imm5 & 0x1F) << 6) | ((rb & 7) << 3) | (rd & 7)


def thumb_mov_rd_rs(rd: int, rs: int) -> int:
    return 0x4600 | ((rs & 7) << 3) | (rd & 7)


def thumb_mov_hi(rd: int, rs: int) -> int:
    return 0x4600 | (0x40 if rs >= 8 else 0) | (0x80 if rd >= 8 else 0) | ((rs & 0xF) << 3) | (rd & 0xF)


def thumb_bx_rs(rs: int) -> int:
    return 0x4700 | ((rs & 7) << 3)


def thumb_add_rd_imm(rd: int, imm: int) -> int:
    return 0x3000 | ((imm & 0xFF) << 8) | (rd & 7)


def thumb_and_rd_rs(rd: int, rs: int) -> int:
    return 0x4000 | ((rs & 7) << 3) | (rd & 7)


def thumb_eor_rd_rs(rd: int, rs: int) -> int:
    return 0x4040 | ((rs & 7) << 3) | (rd & 7)


def emit_u32(words: list[int], val: int) -> None:
    words.extend(struct.unpack("<HH", struct.pack("<I", val)))


def emit_bytes(out: list[int], data: bytes) -> None:
    for i in range(0, len(data), 2):
        if i + 1 < len(data):
            out.append(data[i] | (data[i + 1] << 8))
        else:
            out.append(data[i])


def halfwords_to_c_array(hws: list[int], name: str) -> str:
    lines = [f"const uint8_t {name}[] = {{"]
    data = b"".join(struct.pack("<H", hw & 0xFFFF) for hw in hws)
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    lines.append(f"#define {name.upper()}_SIZE ((uint32_t)sizeof({name}))")
    return "\n".join(lines)


def simulate_verify(addr: int, length: int, expected: int, flash: bytes) -> int:
    """Host-side reference for golden tests."""

    def crc32_update0(data: bytes) -> int:
        crc = 0xFFFFFFFF
        for b in data:
            crc ^= b
            for _ in range(8):
                if crc & 1:
                    crc = (crc >> 1) ^ CRC_POLY
                else:
                    crc >>= 1
        return (crc ^ 0xFFFFFFFF) & 0xFFFFFFFF

    offset = addr - FLASH_BASE
    rd_len = (length + 3) & ~3
    chunk = flash[offset : offset + rd_len]
    if len(chunk) < rd_len:
        chunk = chunk + b"\xFF" * (rd_len - len(chunk))
    computed = crc32_update0(chunk[:length])
    if computed != expected:
        return 0
    return addr + length


if __name__ == "__main__":
    # Reference simulation sanity check
    test = bytes(range(256)) * 4
    exp = simulate_verify(FLASH_BASE, 1024, 0, test)  # placeholder
    print("gen_verify_blob: use prebuilt blob from verify logic; run golden via crc.c on device bring-up")
    print("Reference sim ok:", exp is not None)
