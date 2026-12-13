# Modified for Aspem on 2026-12-13: native test backend.
import struct

import pytest
from framework.machine import with_machine
from helpers.images import (
    build_plaintext_header_sb_image,
    build_sb_fill_image,
    build_sb_image,
    build_verified_sb_program,
    verified_call,
    verified_jump,
    verified_load,
)


@pytest.mark.asyncio
async def test_sb_image_load_and_jump(tmp_path):
    """SB image LOAD and JUMP contract"""
    sb_path = tmp_path / "test.sb"
    payload = struct.pack("<I", 0xDEADBEEF)
    image = build_sb_image(
        payload,
        load_addr=0x00001000,
        jump_addr=0x00002000,
        jump_arg=0xCAFEBABE,
    )
    sb_path.write_bytes(image)
    try:
        async with with_machine(["-M", f"stmp3770,sb-image={sb_path}"]) as machine:
            loaded = await machine.readl(0x00001000)
            assert loaded == 0xDEADBEEF, f"SB LOAD did not write payload: got 0x{loaded:x}"
            assert machine.boot_info.entry == 0x2000
            assert machine.boot_info.argument == 0xCAFEBABE
    finally:
        sb_path.unlink(missing_ok=True)


@pytest.mark.asyncio
async def test_sb_image_fill_command(tmp_path):
    """SB image FILL command contract"""
    sb_path = tmp_path / "sb_fill.sb"
    fill_addr = 0x00003000
    fill_count = 16
    fill_pattern = 0xAABBCCDD
    image = build_sb_fill_image(fill_addr, fill_count, fill_pattern)
    sb_path.write_bytes(image)
    try:
        async with with_machine(["-M", f"stmp3770,sb-image={sb_path}"]) as machine:
            for i in range(0, fill_count, 4):
                val = await machine.readl(fill_addr + i)
                assert val == fill_pattern, (
                    f"SB FILL pattern mismatch at 0x{(fill_addr + i):x}: "
                    f"got 0x{val:x}, expected 0x{fill_pattern:x}"
                )
    finally:
        sb_path.unlink(missing_ok=True)


@pytest.mark.asyncio
async def test_sb_image_plaintext_header_format(tmp_path):
    """SB image plaintext header format contract"""
    sb_path = tmp_path / "sb_plaintext_header.sb"
    payload = struct.pack("<I", 0xDEADBEEF)
    image = build_plaintext_header_sb_image(
        payload,
        load_addr=0x00001000,
        jump_addr=0x00002000,
        jump_arg=0xCAFEBABE,
    )
    sb_path.write_bytes(image)
    try:
        async with with_machine(["-M", f"stmp3770,sb-image={sb_path}"]) as machine:
            loaded = await machine.readl(0x00001000)
            assert loaded == 0xDEADBEEF, (
                f"Plaintext-header SB LOAD did not write payload: got 0x{loaded:x}"
            )
            assert machine.boot_info.entry == 0x2000
            assert machine.boot_info.argument == 0xCAFEBABE
    finally:
        sb_path.unlink(missing_ok=True)


@pytest.mark.asyncio
async def test_verified_sb_executes_real_thumb_call_and_alias_jump(tmp_path):
    """The original routine must return, and its memory writes must survive."""
    # Synthetic Thumb: MOVS r1,#7; STR r1,[r0]; BX LR.
    routine = bytes.fromhex("072101607047")
    image = build_verified_sb_program(
        verified_load(0x1000, routine)
        + verified_call(0x1001, 0x3000)
        + verified_load(0x82000, bytes.fromhex("feffffea"))
        + verified_jump(0x82000)
    )
    path = tmp_path / "verified-call.sb"
    path.write_bytes(image)
    async with with_machine(["-M", f"stmp3770,sb-image={path}"]) as machine:
        assert await machine.readl(0x3000) == 7
        assert await machine.readl(0x2000) == 0xEAFFFFFE
        assert machine.boot_info.entry == 0x82000


@pytest.mark.asyncio
@pytest.mark.parametrize("offset", [24, 96, 144, 160, -1])
async def test_verified_sb_rejects_corrupted_image(tmp_path, offset):
    image = bytearray(build_plaintext_header_sb_image(b"test", 0x1000, 0x2000))
    image[offset] ^= 1
    path = tmp_path / "corrupted.sb"
    path.write_bytes(image)
    with pytest.raises(AssertionError, match="native SB loader rejected image"):
        async with with_machine(["-M", f"stmp3770,sb-image={path}"]):
            pytest.fail("Corrupted image was accepted")
