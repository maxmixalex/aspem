# SPDX-License-Identifier: GPL-2.0-or-later
"""External VBUS and GPIO contracts migrated from Aspex."""

import pytest
from framework.machine import QTestMachine


@pytest.mark.asyncio
async def test_external_power_and_gpio(machine: QTestMachine) -> None:
    async def check(address: int, mask: int, expected: int) -> None:
        assert (await machine.readl(address)) & mask == expected

    await machine.writel(0x80044008, 0x40000000)
    await machine.writel(0x80044014, 2)
    await machine.writel(0x80044004, 8)
    await check(0x800440B0, 0x12, 0)
    await machine.set_irq_in("/machine/soc/power", "vbus-present", 0, 1)
    await check(0x800440B0, 0x3C01F, 0x3801E)
    await check(0x80044000, 0x10, 0x10)
    await check(0x80000040, 8, 8)
    await machine.writel(0x80044008, 0x10)
    await check(0x80000040, 8, 0)
    await machine.writel(0x80044008, 0x20)
    await machine.set_irq_in("/machine/soc/power", "vbus-present", 0, 0)
    await check(0x80044000, 0x10, 0x10)
    await check(0x80000040, 8, 8)
    await machine.writel(0x80044008, 0x18)
    await check(0x80000040, 8, 0)
    await machine.writel(0x80018008, 0xC0000000)
    await machine.set_irq_in("/machine/soc/pinctrl", "pin", 60, 1)
    await check(0x80018510, 0x10000000, 0x10000000)
    await machine.writel(0x80018614, 0x10000000)
    await check(0x80018510, 0x10000000, 0)
    await machine.writel(0x80018618, 0x10000000)
    await check(0x80018510, 0x10000000, 0x10000000)
    await machine.writel(0x80018714, 0x10000000)
    await machine.writel(0x80018814, 0x10000000)
    await machine.writel(0x80018A14, 0x10000000)
    await machine.set_irq_in("/machine/soc/pinctrl", "pin", 60, 0)
    await machine.set_irq_in("/machine/soc/pinctrl", "pin", 60, 1)
    await check(0x80018B10, 0x10000000, 0x10000000)
