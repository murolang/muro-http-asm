#!/usr/bin/env python3
"""Convert an RP2040 ARM ELF32 firmware image into a drag-and-drop UF2 file.

Reads PT_LOAD program headers using their physical load address (p_paddr),
validates that every loaded byte falls inside RP2040 XIP flash
[0x10000000, 0x10200000), and emits 512-byte UF2 blocks (256-byte flash
page payload, RP2040 family ID 0xE48BFF56).

Usage:
  python3 scripts/elf2uf2.py <input.elf> <output.uf2>
"""

import pathlib
import struct
import sys

UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END = 0x0AB16F30
UF2_FLAG_FAMILY_ID = 0x00002000
RP2040_FAMILY_ID = 0xE48BFF56

FLASH_START = 0x10000000
FLASH_END = 0x10200000
PAGE_SIZE = 256

PT_LOAD = 1
EM_ARM = 40


def load_elf_pages(elf: bytes) -> dict[int, bytearray]:
    if len(elf) < 52 or elf[:4] != b"\x7fELF":
        raise ValueError("not an ELF file")
    if elf[4] != 1 or elf[5] != 1:
        raise ValueError("expected 32-bit little-endian ELF")
    e_machine = struct.unpack_from("<H", elf, 18)[0]
    if e_machine != EM_ARM:
        raise ValueError(f"expected ARM ELF (EM_ARM=40), got {e_machine}")
    e_phoff = struct.unpack_from("<I", elf, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", elf, 42)

    pages: dict[int, bytearray] = {}
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, _p_vaddr, p_paddr, p_filesz, _p_memsz = struct.unpack_from(
            "<IIIIII", elf, off
        )
        if p_type != PT_LOAD or p_filesz == 0:
            continue
        if p_paddr < FLASH_START or p_paddr + p_filesz > FLASH_END:
            raise ValueError(
                f"PT_LOAD segment [0x{p_paddr:08x}, 0x{p_paddr + p_filesz:08x}) "
                f"outside RP2040 flash [0x{FLASH_START:08x}, 0x{FLASH_END:08x})"
            )
        seg = elf[p_offset : p_offset + p_filesz]
        if len(seg) != p_filesz:
            raise ValueError("truncated ELF segment")
        pos = 0
        while pos < p_filesz:
            addr = p_paddr + pos
            page_addr = addr & ~(PAGE_SIZE - 1)
            page_off = addr - page_addr
            take = min(PAGE_SIZE - page_off, p_filesz - pos)
            page = pages.setdefault(page_addr, bytearray(PAGE_SIZE))
            page[page_off : page_off + take] = seg[pos : pos + take]
            pos += take

    if not pages:
        raise ValueError("ELF contains no loadable flash segments")
    if FLASH_START not in pages:
        raise ValueError("ELF is missing boot2 page at 0x10000000")
    return pages


def build_uf2(pages: dict[int, bytearray]) -> bytes:
    addrs = sorted(pages)
    num_blocks = len(addrs)
    out = bytearray(num_blocks * 512)
    for idx, addr in enumerate(addrs):
        header = struct.pack(
            "<IIIIIIII",
            UF2_MAGIC_START0,
            UF2_MAGIC_START1,
            UF2_FLAG_FAMILY_ID,
            addr,
            PAGE_SIZE,
            idx,
            num_blocks,
            RP2040_FAMILY_ID,
        )
        base = idx * 512
        out[base : base + 32] = header
        out[base + 32 : base + 32 + PAGE_SIZE] = pages[addr]
        struct.pack_into("<I", out, base + 508, UF2_MAGIC_END)
    return bytes(out)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: elf2uf2.py <input.elf> <output.uf2>\n")
        return 2
    elf = pathlib.Path(sys.argv[1]).read_bytes()
    pages = load_elf_pages(elf)
    uf2 = build_uf2(pages)
    pathlib.Path(sys.argv[2]).write_bytes(uf2)
    print(f"uf2: {len(pages)} blocks ({len(pages) * PAGE_SIZE} flash bytes) -> {sys.argv[2]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
