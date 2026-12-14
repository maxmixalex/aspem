# SPDX-License-Identifier: GPL-2.0-or-later
"""USB controller SETUP/stall contracts migrated from Aspex."""

import pytest
from framework.constants import DIGCTL_BASE, USB_BASE
from framework.machine import QTestMachine


@pytest.mark.asyncio
async def test_setup_clears_only_control_endpoint_stalls(machine: QTestMachine) -> None:
    stall = 0x00010001

    async def write(offset: int, value: int) -> None:
        await machine.writel(USB_BASE + offset, value)

    async def check(offset: int, mask: int, expected: int) -> None:
        assert (await machine.readl(USB_BASE + offset)) & mask == expected

    async def setup(endpoint: int) -> None:
        await write(0x804, 0x01000680)
        await write(0x808, 0x00120000)
        await write(0x800, 0x80000000 | endpoint)

    await machine.writel(0x80040004, 0x50000)
    await machine.writel(0x8007C038, 0xC0000000)
    await machine.writel(0x8007C000, 0)
    await machine.clock_step(10000)
    await machine.writel(DIGCTL_BASE + 8, 4)
    await write(0x1A8, 2)
    await write(0x158, 0x10000)
    await write(0x1C0, stall)
    await check(0x1C0, stall, stall)
    await setup(0)
    await check(0x1C0, stall, 0)
    await check(0x1AC, 1, 1)
    await write(0x1C0, stall)
    await check(0x1C0, stall, 0)
    await write(0x1AC, 1)
    await write(0x1C0, stall)
    await check(0x1C0, stall, stall)
    await write(0x1C4, 0x00880088 | stall)
    await setup(1)
    await check(0x1C4, stall, stall)
    await write(0x1C4, 0x00880088 | stall)
    await check(0x1C4, stall, stall)
    await write(0x1AC, 2)
    await write(0x1C4, 0x00880080 | stall)
    await setup(1)
    await check(0x1C4, stall, 0x10000)
    await write(0x1C4, 0x00880080 | stall)
    await check(0x1C4, stall, 0x10000)
    await write(0x1AC, 2)
    await write(0x1C4, 0x00800088 | stall)
    await setup(1)
    await check(0x1C4, stall, 1)
