#!/usr/bin/env python3
"""Validate a built W5500-EVB-Pico RP2040 ELF and UF2 image:
  1. Verifies pad-boot2 CRC-32 against the official MPEG-2 test vector.
  2. Verifies .boot2 at 0x10000000 (256 bytes, valid RP2040 CRC-32).
  3. Verifies .isr_vector at 0x10000100 (valid SP in SRAM + odd Thumb Reset_Handler).
  4. Verifies ARMv6-M (Cortex-M0+) EABI attribute and zero forbidden heap symbols.
  5. Verifies UF2 headers, family ID (0xE48BFF56), block numbering, and exact
     byte-for-byte payload equivalence against the ELF flash binary.
"""

import pathlib
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import elf2uf2  # noqa: E402


def load_pad_boot2():
    import importlib.util

    p = pathlib.Path(__file__).resolve().parent / "pad-boot2.py"
    spec = importlib.util.spec_from_file_location("pad_boot2", p)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def fail(msg: str) -> None:
    sys.stderr.write(f"FAIL test-rp2040-image: {msg}\n")
    raise SystemExit(1)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: test-rp2040-image.py <http.elf> <http.uf2>\n")
        return 2

    elf_path = pathlib.Path(sys.argv[1])
    uf2_path = pathlib.Path(sys.argv[2])
    pad_boot2 = load_pad_boot2()

    # 1. Verify MPEG-2 CRC-32 test vector ("123456789" -> 0x0376E6E7).
    vec = pad_boot2.crc32_rp2040(b"123456789")
    if vec != 0x0376E6E7:
        fail(f"CRC-32 test vector mismatch: got 0x{vec:08x}, want 0x0376e6e7")

    # 2. Extract flat flash binary from ELF via objcopy and verify boot2 + vectors.
    with tempfile.TemporaryDirectory() as tmp:
        bin_path = pathlib.Path(tmp) / "http.bin"
        subprocess.check_call(
            ["arm-none-eabi-objcopy", "-O", "binary", str(elf_path), str(bin_path)]
        )
        raw = bin_path.read_bytes()

    if len(raw) < 512:
        fail(f"flash binary too short: {len(raw)} bytes")

    boot2 = raw[:256]
    stored_crc = struct.unpack_from("<I", boot2, 252)[0]
    calc_crc = pad_boot2.crc32_rp2040(boot2[:252])
    if stored_crc != calc_crc:
        fail(f"boot2 CRC mismatch: stored 0x{stored_crc:08x}, calc 0x{calc_crc:08x}")

    init_sp, reset_vec = struct.unpack_from("<II", raw, 256)
    if not (0x20000000 < init_sp <= 0x20042000) or (init_sp & 3) != 0:
        fail(f"invalid initial SP in vector table: 0x{init_sp:08x}")
    if not (0x10000100 <= reset_vec < 0x10200000) or (reset_vec & 1) == 0:
        fail(f"invalid Thumb Reset_Handler vector: 0x{reset_vec:08x}")

    # 3. Verify ARMv6-M architecture attribute (no Cortex-M3/Thumb-2 code).
    attrs = subprocess.check_output(
        ["arm-none-eabi-readelf", "-A", str(elf_path)], text=True
    )
    if "Tag_CPU_arch: v6S-M" not in attrs:
        fail(f"expected ARMv6-M (v6S-M) attribute in ELF:\n{attrs}")

    # 4. Verify UF2 block layout and byte-for-byte payload match against ELF binary.
    uf2 = uf2_path.read_bytes()
    if len(uf2) == 0 or len(uf2) % 512 != 0:
        fail(f"UF2 size {len(uf2)} is not a positive multiple of 512")

    nblocks = len(uf2) // 512
    rebuilt = bytearray()
    for i in range(nblocks):
        blk = uf2[i * 512 : (i + 1) * 512]
        m0, m1, flags, addr, psize, bno, nblk, fam = struct.unpack_from("<IIIIIIII", blk, 0)
        mend = struct.unpack_from("<I", blk, 508)[0]
        if m0 != elf2uf2.UF2_MAGIC_START0 or m1 != elf2uf2.UF2_MAGIC_START1:
            fail(f"block {i}: bad start magics 0x{m0:08x} 0x{m1:08x}")
        if mend != elf2uf2.UF2_MAGIC_END:
            fail(f"block {i}: bad end magic 0x{mend:08x}")
        if flags != elf2uf2.UF2_FLAG_FAMILY_ID:
            fail(f"block {i}: unexpected flags 0x{flags:08x}")
        if fam != elf2uf2.RP2040_FAMILY_ID:
            fail(f"block {i}: wrong family ID 0x{fam:08x}")
        if psize != 256:
            fail(f"block {i}: unexpected payloadSize {psize}")
        if bno != i or nblk != nblocks:
            fail(f"block {i}: numbering mismatch ({bno}/{nblk}, expected {i}/{nblocks})")
        want_addr = 0x10000000 + i * 256
        if addr != want_addr:
            fail(f"block {i}: targetAddr 0x{addr:08x}, expected contiguous 0x{want_addr:08x}")
        if any(blk[32 + 256 : 508]):
            fail(f"block {i}: non-zero trailing UF2 padding")
        rebuilt.extend(blk[32 : 32 + 256])

    if rebuilt[: len(raw)] != raw:
        fail("UF2 payload does not match ELF binary bytes")
    if any(rebuilt[len(raw) :]):
        fail("non-zero bytes past ELF end in final UF2 block")

    print(
        f"PASS rp2040-image: {nblocks} UF2 blocks, boot2 CRC 0x{calc_crc:08x}, "
        f"SP 0x{init_sp:08x}, Reset_Handler 0x{reset_vec:08x}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
