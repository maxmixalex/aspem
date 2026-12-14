# Modified for Aspem on 2026-12-13: native test backend.
# SPDX-License-Identifier: GPL-2.0-or-later
"""Synthetic chip identity and NAND programming regressions from Aspex."""

from pathlib import Path

import pytest
from framework.machine import QTestMachine, with_machine

GPMI = 0x8000C000
RUN = 1 << 29
BYTE = 1 << 23
PAGE_BYTES = 2112
BLOCK_PAGES = 64
PAGES = 65536


async def send(machine: QTestMachine, data: bytes, address: int, cs: int = 0) -> None:
    for value in data:
        await machine.writeb(GPMI + 0xA0, value)
    await machine.writel(GPMI, RUN | BYTE | (cs << 20) | (address << 17) | (1 << 16) | len(data))


async def receive(machine: QTestMachine, count: int, cs: int = 0) -> bytes:
    await machine.writel(GPMI, RUN | BYTE | (1 << 24) | (cs << 20) | count)
    result = bytearray()
    for _ in range(count):
        result.append(await machine.readb(GPMI + 0xA0))
    return bytes(result)


async def identify(machine: QTestMachine, cs: int = 0) -> bytes:
    await send(machine, b"\x90\0", 1, cs)
    return await receive(machine, 10, cs)


async def status(machine: QTestMachine, cs: int = 0) -> bytes:
    await send(machine, b"\x70", 1, cs)
    return await receive(machine, 1, cs)


async def program(machine: QTestMachine, row: int, data: bytes, cs: int = 0) -> None:
    await send(machine, b"\x80\0\0" + row.to_bytes(2, "little"), 1, cs)
    for start in range(0, len(data), 64):
        await send(machine, data[start : start + 64], 0, cs)
    await send(machine, b"\x10", 1, cs)
    # The guest can poll status or WAIT_FOR_READY; bound the test using
    # the largest nominal program interval of the supported profiles.
    await machine.clock_step(250_000)


async def page_byte(machine: QTestMachine, row: int) -> bytes:
    await send(machine, b"\0\0\0" + row.to_bytes(2, "little"), 1)
    await send(machine, b"\x30", 1)
    await machine.clock_step(40_000)
    return await receive(machine, 1)


def backing(path: Path, row: int, pages: int = 1) -> bytes:
    with path.open("rb") as stream:
        stream.seek(row * PAGE_BYTES)
        return stream.read(pages * PAGE_BYTES)


@pytest.mark.asyncio
@pytest.mark.parametrize(
    ("profile", "expected", "single"),
    [
        ("legacy", "ecdc109554ffffffffff", False),
        ("k9f1g08u0d-cs0", "ecf1009540ffffffffff", True),
        ("h27u1g8f2b-cs0", "adf1001dadf1001dffff", True),
    ],
)
async def test_chip_profiles(profile: str, expected: str, single: bool) -> None:
    async with with_machine(
        [
            "-global",
            "stmp3770-gpmi.nand-profile=" + profile,
            "-global",
            "stmp3770-digctl.chip-id=0x37b00002",
        ]
    ) as machine:
        assert await machine.readl(0x8001C310) == 0x37B00002
        await machine.writel(0x8001C310, 0xFFFFFFFF)
        assert await machine.readl(0x8001C310) == 0x37B00002
        await machine.writel(0x800400F0, 2)
        await machine.clock_step(1_000_000)
        assert await machine.readl(0x8001C310) == 0x37B00002
        await machine.writel(GPMI, BYTE)
        chip_id = bytes.fromhex(expected)
        assert await identify(machine) == chip_id
        assert await status(machine) == (b"\xc0" if profile == "k9f1g08u0d-cs0" else b"\xe0")
        for cs in range(1, 4):
            assert await identify(machine, cs) == (b"\xff" * 10 if single else chip_id)
            assert await status(machine, cs) == (b"\xff" if single else b"\xe0")
        if single:
            for row, value in ((0, 0x11), (63, 0x22), (64, 0x33), (65535, 0x44)):
                await program(machine, row, bytes([value]))
                assert await status(machine) == (
                    b"\xc0" if profile == "k9f1g08u0d-cs0" else b"\xe0"
                )
                assert await page_byte(machine, row) == bytes([value])
            await program(machine, 64, b"\x66", cs=1)
            assert await page_byte(machine, 64) == b"\x33"
            await send(machine, b"\x60\x3f\0", 1)
            await send(machine, b"\xd0", 1)
            await machine.clock_step(2_000_000)
            assert await status(machine) == (b"\xc0" if profile == "k9f1g08u0d-cs0" else b"\xe0")
            assert await page_byte(machine, 0) == b"\xff"
            assert await page_byte(machine, 63) == b"\xff"
            assert await page_byte(machine, 64) == b"\x33"
            assert await page_byte(machine, 65535) == b"\x44"


@pytest.mark.asyncio
async def test_nand_requires_erase_and_persists_data_and_oob(tmp_path: Path) -> None:
    """Real NAND can clear bits during programming, not set them back to one."""
    nand = tmp_path / "synthetic-nand.bin"
    erased = b"\xff" * PAGE_BYTES
    with nand.open("wb") as stream:
        stream.truncate(PAGES * PAGE_BYTES)
        stream.write(erased * (2 * BLOCK_PAGES))
    first = bytes((i * 37 + 0xA5) & 255 for i in range(PAGE_BYTES))
    mask = bytes((i * 13 + 0x3C) & 255 for i in range(PAGE_BYTES))
    neighbor = bytes((i * 11 + 0x5A) & 255 for i in range(PAGE_BYTES))
    fresh = bytes((i * 7 + 0xC3) & 255 for i in range(PAGE_BYTES))
    combined = bytes(a & b for a, b in zip(first, mask, strict=True))
    args = [
        "-global",
        "stmp3770-gpmi.nand-profile=h27u1g8f2b-cs0",
        "-global",
        "stmp3770-digctl.chip-id=0x37b00002",
        "-drive",
        f"if=none,format=raw,file={nand}",
    ]
    async with with_machine(args) as machine:
        await machine.writel(GPMI, BYTE)
        assert await identify(machine) == bytes.fromhex("adf1001dadf1001dffff")
        await program(machine, 0, first)
        assert await status(machine) == b"\xe0"
        assert machine.nand_read((0) * PAGE_BYTES, PAGE_BYTES) == first
        await program(machine, BLOCK_PAGES, neighbor)
        assert await status(machine) == b"\xe0"
        await program(machine, 0, erased)
        assert await status(machine) == b"\xe0"
        assert await page_byte(machine, 0) == first[:1]
        assert machine.nand_read((0) * PAGE_BYTES, PAGE_BYTES) == first
        await program(machine, 0, mask)
        assert await status(machine) == b"\xe0"
        assert machine.nand_read((0) * PAGE_BYTES, PAGE_BYTES) == combined
    async with with_machine(args) as machine:
        await machine.writel(GPMI, BYTE)
        assert await page_byte(machine, 0) == combined[:1]
        await program(machine, 0, erased)
        assert machine.nand_read((0) * PAGE_BYTES, PAGE_BYTES) == combined
        await send(machine, b"\x60\0\0", 1)
        await send(machine, b"\xd0", 1)
        await machine.clock_step(2_000_000)
        assert await status(machine) == b"\xe0"
        assert (
            machine.nand_read((0) * PAGE_BYTES, (BLOCK_PAGES) * PAGE_BYTES) == erased * BLOCK_PAGES
        )
        assert machine.nand_read((BLOCK_PAGES) * PAGE_BYTES, PAGE_BYTES) == neighbor
        await program(machine, 0, fresh)
        assert await status(machine) == b"\xe0"
        assert machine.nand_read((0) * PAGE_BYTES, PAGE_BYTES) == fresh
    async with with_machine(args) as machine:
        await machine.writel(GPMI, BYTE)
        assert await page_byte(machine, 0) == fresh[:1]
        await program(machine, 0, erased)
        assert await status(machine) == b"\xe0"
        assert machine.nand_read((0) * PAGE_BYTES, PAGE_BYTES) == fresh
        assert machine.nand_read((BLOCK_PAGES) * PAGE_BYTES, PAGE_BYTES) == neighbor


@pytest.mark.asyncio
async def test_nand_controller_wait_and_reset_are_distinct():
    async with with_machine(["-global", "stmp3770-gpmi.nand-profile=h27u1g8f2b-cs0"]) as machine:
        await machine.writel(0x80040080, 1)
        await machine.writel(GPMI, BYTE)
        # Waiting for the already-ready pin is a controller operation.
        # It cannot discard the external NAND program command.
        await send(machine, b"\x80\x00\x00\x01\x00", 1)
        await send(machine, b"\x25", 0)
        await machine.writel(GPMI, RUN | BYTE | (3 << 24))
        await send(machine, b"\x10", 1)
        await machine.clock_step(200_000)
        assert await page_byte(machine, 1) == b"\x25"
        # An explicit NAND RESET must cancel a prepared program rather
        # than being swallowed by the "awaiting confirm" state.
        await send(machine, b"\x80\x00\x00\x02\x00", 1)
        await send(machine, b"\x12", 0)
        await send(machine, b"\xff", 1)
        await machine.clock_step(5_000)
        await send(machine, b"\x10", 1)
        await machine.clock_step(200_000)
        assert await page_byte(machine, 2) == b"\xff"
        # GPMI local reset must not itself erase or reset the external chip.
        await send(machine, b"\x80\x00\x00\x03\x00", 1)
        await send(machine, b"\x39", 0)
        await machine.writel(GPMI + 4, 1 << 31)
        await machine.writel(GPMI, BYTE)
        await send(machine, b"\x10", 1)
        await machine.clock_step(200_000)
        assert await page_byte(machine, 3) == b"\x39"


@pytest.mark.asyncio
@pytest.mark.parametrize(
    ("profile", "read_ns", "program_ns", "ready"),
    [("h27u1g8f2b-cs0", 25_000, 200_000, 0xE0), ("k9f1g08u0d-cs0", 40_000, 250_000, 0xC0)],
)
async def test_nand_array_busy_and_status_at_exact_boundaries(profile, read_ns, program_ns, ready):
    async with with_machine(["-global", "stmp3770-gpmi.nand-profile=" + profile]) as m:
        await m.writel(0x80040080, 1)
        await m.writel(GPMI, BYTE)
        await send(m, b"\x80\0\0\0\0", 1)
        await send(m, b"\x35\x79", 0)
        await send(m, b"\x10", 1)
        assert not (await m.readl(GPMI + 0xC0)) & (1 << 28)
        assert await status(m) == b"\x80"
        assert m.nand_read(0, 2) == b"\xff\xff"
        # A normal command and data cycles during Busy cannot change
        # the latched row or program register.
        await send(m, b"\x80\0\0\x01\0", 1)
        await send(m, b"\x00", 0)
        await m.clock_step(program_ns - 1)
        assert await status(m) == b"\x80"
        assert m.nand_read(0, 2) == b"\xff\xff"
        await m.clock_step(1)
        assert await receive(m, 1) == bytes([ready])
        assert await m.readl(GPMI + 0xC0) & (1 << 28)
        assert m.nand_read(0, 2) == b"\x35\x79"

        await send(m, b"\0\0\0\0\0", 1)
        await send(m, b"\x30", 1)
        assert await receive(m, 2) == b"\xff\xff"
        await m.clock_step(read_ns - 1)
        assert await status(m) == b"\x80"
        await m.clock_step(1)
        assert await receive(m, 1) == bytes([ready])
        # 00h without an address restores the completed page-register
        # data output after a status poll.
        await send(m, b"\0", 1)
        assert await receive(m, 1) == b"\x35"
        assert await receive(m, 1) == b"\x79"

        await send(m, b"\x60\0\0", 1)
        await send(m, b"\xd0", 1)
        await m.clock_step(1_999_999)
        assert await status(m) == b"\x80"
        assert m.nand_read(0, 2) == b"\x35\x79"
        await m.clock_step(1)
        assert await receive(m, 1) == bytes([ready])
        assert m.nand_read(0, 2) == b"\xff\xff"


@pytest.mark.asyncio
async def test_nand_chip_clock_independent_and_wait_dma(machine):
    """Chip program commits with GPMI locally gated; DMA END waits for Ready."""
    apbh = 0x80004000
    await machine.writel(0x80040080, 1)
    await machine.writel(GPMI, BYTE)
    await machine.writel(apbh + 8, 0xC0000000)
    await send(machine, b"\x80\0\0\0\0", 1)
    await send(machine, b"\x37", 0)
    await send(machine, b"\x10", 1)
    # A NANDWAIT4READY + WAIT4ENDCMD descriptor.
    desc = 0x4800
    await machine.writel(desc, 0)
    await machine.writel(desc + 4, 0x10E8)
    await machine.writel(desc + 8, 0)
    await machine.writel(desc + 12, BYTE | (3 << 24))
    await machine.writel(apbh + 0x210, desc)
    await machine.writel(apbh + 0x240, 1)
    assert await machine.readl(apbh + 0x240) == 1 << 16
    await machine.clock_step(100_000)
    await machine.writel(GPMI + 4, 1 << 30)
    await machine.writel(0x80040080, 0x80000001)
    await machine.clock_step(99_999)
    assert machine.nand_read(0, 1) == b"\xff"
    assert await machine.readl(apbh + 0x240) == 1 << 16
    await machine.clock_step(1)
    assert machine.nand_read(0, 1) == b"\x37"
    assert await machine.readl(GPMI + 0xC0) & (1 << 28)
    assert await machine.readl(apbh + 0x240) == 1 << 16
    assert not (await machine.readl(apbh + 0x10)) & (1 << 4)
    await machine.writel(0x80040080, 1)
    await machine.writel(GPMI + 8, 1 << 30)
    assert await machine.readl(apbh + 0x240) == 0
    assert await machine.readl(apbh + 0x10) & (1 << 4)


@pytest.mark.asyncio
async def test_nand_reset_and_power_loss_abort_atomic_model(machine):
    await machine.writel(0x80040080, 1)
    await machine.writel(GPMI, BYTE)
    # Cancel an internal program after it has started.
    await send(machine, b"\x80\0\0\0\0", 1)
    await send(machine, b"\x32", 0)
    await send(machine, b"\x10", 1)
    await machine.clock_step(100_000)
    await send(machine, b"\xff", 1)
    assert await status(machine) == b"\x80"
    await machine.clock_step(9_999)
    assert await receive(machine, 1) == b"\x80"
    await machine.clock_step(1)
    assert await receive(machine, 1) == b"\xe0"
    await machine.clock_step(200_000)
    assert machine.nand_read(0, 1) == b"\xff"

    # A local controller reset does not stop a chip operation.
    await send(machine, b"\x80\0\0\0\0", 1)
    await send(machine, b"\x47", 0)
    await send(machine, b"\x10", 1)
    await machine.clock_step(50_000)
    await machine.writel(GPMI + 4, 1 << 31)
    await machine.clock_step(149_999)
    assert machine.nand_read(0, 1) == b"\xff"
    await machine.clock_step(1)
    assert machine.nand_read(0, 1) == b"\x47"
    await machine.writel(GPMI, BYTE)

    # Cancel an erase through the PMU shutdown path. The chosen atomic
    # model retains previous media, not a physical partial-erase result.
    await send(machine, b"\x60\0\0\0", 1)
    await send(machine, b"\xd0", 1)
    await machine.clock_step(100_000)
    await machine.writel(0x800440E0, 0x3E770003)
    await machine.clock_step(3_000_000)
    assert machine.nand_read(0, 1) == b"\x47"


@pytest.mark.asyncio
async def test_nand_ecc_cannot_bypass_array_busy(machine):
    await machine.writel(GPMI, BYTE)
    await machine.writel(0x80008000, 0)
    await send(machine, b"\0\0\0\0\0", 1)
    await send(machine, b"\x30", 1)
    await machine.writel(0x1000, 0xAABBCCDD)
    await machine.writel(GPMI + 0x40, 0x1000)
    await machine.writel(GPMI + 0x20, 0x1001)
    await machine.writel(GPMI, RUN | BYTE | (1 << 24) | 512)
    assert await machine.readl(0x1000) == 0xAABBCCDD
    assert not (await machine.readl(0x80008000)) & 1
    await machine.clock_step(25_000)
    await machine.writel(GPMI, RUN | BYTE | (1 << 24) | 512)
    assert await machine.readl(0x1000) == 0xFFFFFFFF
    assert await machine.readl(0x80008000) & 1
