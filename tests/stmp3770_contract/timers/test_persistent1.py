# SPDX-License-Identifier: GPL-2.0-or-later
"""PERSISTENT1 device contracts using the pinned EmuGII qtest framework.

These tests run peripheral models only. They execute no ARM firmware and make
no claim about application persistence or physical hardware acceptance.
"""

from collections.abc import AsyncIterator
from typing import Protocol

import pytest
import pytest_asyncio
from framework.constants import CLKCTRL_BASE, RTC_BASE
from framework.machine import with_machine


class RegisterModel(Protocol):
    async def readl(self, address: int) -> int: ...
    async def writel(self, address: int, value: int) -> None: ...
    async def clock_step(self, nanoseconds: int) -> None: ...


@pytest_asyncio.fixture
async def machine() -> AsyncIterator[RegisterModel]:
    async with with_machine() as model:
        yield model


@pytest.mark.asyncio
async def test_persistent1_initial_state_remains_zero(machine: RegisterModel) -> None:
    """The correction does not manufacture a clean-media flag at reset."""
    assert await machine.readl(RTC_BASE + 0x070) == 0
    await machine.clock_step(3_000_000)
    assert await machine.readl(RTC_BASE + 0x070) == 0


@pytest.mark.asyncio
async def test_persistent1_all_general_bits_are_writable(machine: RegisterModel) -> None:
    """STMP3770 Table 850 defines all 32 GENERAL bits as RW."""
    await machine.clock_step(3_000_000)
    for value in (0xFFFFFFFF, 0x80010000, 0xDEADBEEF, 0):
        await machine.writel(RTC_BASE + 0x070, value)
        assert await machine.readl(RTC_BASE + 0x070) == value
        await machine.clock_step(3_000_000)


@pytest.mark.asyncio
async def test_persistent1_general_set_clear_toggle(machine: RegisterModel) -> None:
    """High software bits use the existing SET/CLR/TOG register aliases."""
    await machine.clock_step(3_000_000)
    await machine.writel(RTC_BASE + 0x070, 0x0020000A)
    await machine.clock_step(3_000_000)

    await machine.writel(RTC_BASE + 0x074, 0x80010000)
    assert await machine.readl(RTC_BASE + 0x070) == 0x8021000A
    await machine.clock_step(3_000_000)
    await machine.writel(RTC_BASE + 0x078, 0x80000002)
    assert await machine.readl(RTC_BASE + 0x070) == 0x00210008
    await machine.clock_step(3_000_000)
    await machine.writel(RTC_BASE + 0x07C, 0x00010008)
    assert await machine.readl(RTC_BASE + 0x070) == 0x00200000
    await machine.clock_step(3_000_000)


@pytest.mark.asyncio
async def test_persistent1_copy_and_chip_reset_preserve_high_bits(machine: RegisterModel) -> None:
    """A completed analog copy survives ordinary CLKCTRL RESET.CHIP."""
    value = 0xA5A1000F
    await machine.clock_step(3_000_000)
    await machine.writel(RTC_BASE + 0x070, value)
    assert (await machine.readl(RTC_BASE + 0x010)) & 0x00000200
    await machine.clock_step(3_000_000)
    assert not (await machine.readl(RTC_BASE + 0x010)) & 0x00000200

    # Refresh the shadow from the analog copy before requesting chip reset.
    await machine.writel(RTC_BASE + 0x004, 0x20)
    assert not (await machine.readl(RTC_BASE + 0x000)) & 0x20
    assert (await machine.readl(RTC_BASE + 0x010)) & 0x00020000
    await machine.clock_step(3_000_000)
    assert await machine.readl(RTC_BASE + 0x070) == value

    await machine.writel(CLKCTRL_BASE + 0x0F0, 0x2)
    assert await machine.readl(RTC_BASE + 0x070) == 0
    await machine.clock_step(3_000_000)
    assert await machine.readl(RTC_BASE + 0x070) == value
