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


@pytest.mark.asyncio
@pytest.mark.parametrize("with_ocrom", [False, True])
@pytest.mark.parametrize("retain_rtc", [False, True])
async def test_nand_poweroff_and_on_edge(tmp_path, with_ocrom, retain_rtc):
    """NAND reboot and RTC retention follow the configured crystal domain."""
    path = tmp_path / "power-cycle.bin"
    payload = struct.pack("<I", 0xEAFFFFFE)
    original = build_nand_boot_image(
        build_sb_image(payload, load_addr=0x1000, jump_addr=0x1000, jump_arg=0)
    )
    path.write_bytes(original)
    args = [
        "-M",
        "stmp3770,boot-lcd-rs=1,boot-lcd-data=0xC",
        "-drive",
        f"if=none,format=raw,file={path}",
    ]
    if with_ocrom:
        rom = tmp_path / "ocrom.bin"
        rom.write_bytes(b"\0" * 32 + struct.pack("<I", 0x12345678) + b"\0" * (65536 - 36))
        args.extend(["-ocrom", str(rom)])
    async with with_machine(args) as machine:
        await machine.clock_step(10_000_000)
        seconds = await machine.readl(0x8005C030)
        if retain_rtc:
            # PERSISTENT0.XTAL24MHZ_PWRUP: keep the selected crystal during OFF.
            await machine.writel(0x8005C064, 1 << 4)
            await machine.clock_step(375_000)
        await machine.writel(0x1000, 0)
        assert machine.lib.aspem_machine_key(machine.handle, 80, True)
        await machine.writew(0x800440E2, 0x3E77)
        await machine.writel(0x800440E0, 2)
        await machine.writel(0x800440E0, 3)
        assert machine.lib.aspem_machine_powered_off(machine.handle)
        assert machine.lib.aspem_machine_key(machine.handle, 80, True)
        assert machine.lib.aspem_machine_powered_off(machine.handle)
        await machine.clock_step(2_000_000_000)
        assert machine.lib.aspem_machine_key(machine.handle, 80, False)
        assert machine.lib.aspem_machine_key(machine.handle, 80, True)
        assert not machine.lib.aspem_machine_powered_off(machine.handle)
        assert await machine.readl(0x1000) == 0xEAFFFFFE
        await machine.clock_step(10_000_000)
        assert await machine.readl(0x8005C030) == seconds + (2 if retain_rtc else 0)
        assert machine.lib.aspem_machine_key(machine.handle, 80, False)
        if with_ocrom:
            assert await machine.readl(0xFFFF0020) == 0x12345678
        assert path.read_bytes() == original


@pytest.mark.asyncio
async def test_always_on_power_sources(tmp_path):
    """Analog alarm, automatic restart and stable VBUS boot from NAND."""
    path = tmp_path / "wake-sources.bin"
    original = build_nand_boot_image(
        build_sb_image(
            struct.pack("<I", 0xEAFFFFFE), load_addr=0x1000, jump_addr=0x1000, jump_arg=0
        )
    )
    path.write_bytes(original)
    args = [
        "-M",
        "stmp3770,boot-lcd-rs=1,boot-lcd-data=0xC",
        "-drive",
        f"if=none,format=raw,file={path}",
    ]
    async with with_machine(args) as machine:
        rtc = 0x8005C000

        async def off():
            await machine.writel(0x1000, 0)
            await machine.writew(0x800440E2, 0x3E77)
            await machine.writel(0x800440E0, 3)
            assert machine.lib.aspem_machine_powered_off(machine.handle)

        def powered_off():
            return machine.lib.aspem_machine_powered_off(machine.handle)

        await machine.clock_step(10_000_000)
        now = await machine.readl(rtc + 0x30)
        await machine.writel(rtc + 0x40, now + 2)
        # Alarm detection, wake enable, and the selected crystal retained in OFF.
        await machine.writel(rtc + 0x64, 6 | (1 << 4))
        await machine.clock_step(3_000_000)
        await off()
        await machine.clock_step(1_000_000_000)
        assert powered_off()
        await machine.clock_step(1_100_000_000)
        assert not powered_off()
        assert await machine.readl(0x1000) == 0xEAFFFFFE
        await machine.clock_step(3_000_000)
        assert (await machine.readl(rtc + 0x60)) & 0x80
        await machine.writel(rtc + 0x68, 0x86)
        await machine.writel(rtc + 0x64, 1 << 17)
        await machine.clock_step(3_000_000)
        await off()
        await machine.clock_step(170_000_000)
        assert powered_off()
        await machine.clock_step(20_000_000)
        assert not powered_off()
        assert await machine.readl(0x1000) == 0xEAFFFFFE
        await machine.clock_step(3_000_000)
        assert not ((await machine.readl(rtc + 0x60)) & 0x80)
        await machine.writel(rtc + 0x68, 1 << 17)
        await machine.clock_step(3_000_000)
        await off()
        assert machine.lib.aspem_machine_set_usb_connected(machine.handle, True)
        await machine.clock_step(90_000_000)
        assert powered_off()
        assert machine.lib.aspem_machine_set_usb_connected(machine.handle, False)
        await machine.clock_step(20_000_000)
        assert powered_off()
        assert machine.lib.aspem_machine_set_usb_connected(machine.handle, True)
        slots = machine.lib.aspem_machine_slots(machine.handle)
        assert machine.lib.aspem_machine_run(machine.handle, 6_000_000)
        assert not powered_off()
        assert machine.lib.aspem_machine_slots(machine.handle) == slots + 6_000_000
        assert await machine.readl(0x1000) == 0xEAFFFFFE
        assert machine.lib.aspem_machine_set_usb_connected(machine.handle, False)
