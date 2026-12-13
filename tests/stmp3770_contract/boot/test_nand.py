# Modified for Aspem on 2026-12-13: native test backend.
import struct

import pytest
from framework.machine import with_machine
from helpers.images import build_nand_boot_image, build_plaintext_header_sb_image, build_sb_image


@pytest.mark.asyncio
async def test_nand_boot_contract(tmp_path):
    """NAND boot NCB/LDLB contract"""
    nand_path = tmp_path / "nand.bin"
    payload = struct.pack("<I", 0xDEADBEEF)
    sb_image = build_sb_image(
        payload,
        load_addr=0x00001000,
        jump_addr=0x00002000,
        jump_arg=0xCAFEBABE,
    )
    nand_image = build_nand_boot_image(sb_image)
    nand_path.write_bytes(nand_image)
    try:
        async with with_machine(
            [
                "-M",
                "stmp3770,boot-lcd-rs=1,boot-lcd-data=0xC",
                "-drive",
                f"if=none,format=raw,file={nand_path}",
            ]
        ) as machine:
            loaded = await machine.readl(0x00001000)
            assert loaded == 0xDEADBEEF, f"NAND boot did not load SB payload: got 0x{loaded:x}"
            assert machine.boot_info.ncb_block == 0
            assert machine.boot_info.ldlb_block == 1
            assert machine.boot_info.entry == 0x2000
    finally:
        nand_path.unlink(missing_ok=True)


@pytest.mark.asyncio
async def test_nand_spaced_metadata_and_verified_fallback(tmp_path):
    """A damaged first SB is rejected before loading the intact second copy."""
    page = 2048
    block = page * 64
    payload = struct.pack("<I", 0xE1A00000)
    sb = build_plaintext_header_sb_image(payload, 0x1000, 0x1000)
    damaged = bytearray(sb)
    damaged[-32] ^= 1
    seed = build_nand_boot_image(sb)
    image = bytearray(b"\xff" * (18 * block))
    image[:page] = seed[:page]
    layout = bytearray(seed[block : block + page])
    struct.pack_into("<II", layout, 52, 16 * 64, 0)
    struct.pack_into("<I", layout, 60, 64)
    struct.pack_into("<I", layout, 68, 17 * 64)
    struct.pack_into("<I", layout, 76, 64)
    image[8 * block : 8 * block + page] = layout
    image[16 * block : 16 * block + len(damaged)] = damaged
    image[17 * block : 17 * block + len(sb)] = sb
    path = tmp_path / "spaced.bin"
    path.write_bytes(image)
    async with with_machine(
        [
            "-M",
            "stmp3770,boot-lcd-rs=1,boot-lcd-data=0xC",
            "-drive",
            f"if=none,format=raw,file={path}",
        ]
    ) as machine:
        assert machine.boot_info.ncb_block == 0
        assert machine.boot_info.ldlb_block == 8
        assert machine.boot_info.entry == 0x1000
        assert await machine.readl(0x1000) == 0xE1A00000
