import pytest
from framework.constants import (
    APBH_BASE,
    APBX_BASE,
    CLKCTRL_BASE,
    GPMI_BASE,
    ICOLL_BASE,
    SRAM_BASE,
)
from helpers.dma import (
    DMA_CHAIN,
    DMA_IRQONCMPLT,
    DMA_NANDWAIT4READY,
    DMA_ONE_PIO_WORD,
    DMA_SEMAPHORE,
    DMA_WAIT4ENDCMD,
    write_descriptor,
)

I2C_BASE = 0x80058000


@pytest.mark.asyncio
async def test_dma_ctrl1_and_devsel_contract(machine):
    """DMA CTRL1 and DEVSEL writable mask contract"""
    await machine.writel(APBH_BASE + 0x008, 0xC0000000)
    await machine.writel(APBX_BASE + 0x008, 0xC0000000)

    await machine.writel(APBH_BASE + 0x010, 0xFFFFFFFF)
    ctrl1 = await machine.readl(APBH_BASE + 0x010)
    assert ctrl1 == 0x00FFFFFF, (
        f"APBH CTRL1 must not accept writes to RSVD bits 31:24: got 0x{ctrl1:x}"
    )

    await machine.writel(APBH_BASE + 0x018, 0x00FFFFFF)
    ctrl1 = await machine.readl(APBH_BASE + 0x010)
    assert ctrl1 == 0, f"APBH CTRL1 CLR must clear all writable bits: got 0x{ctrl1:x}"

    await machine.writel(APBH_BASE + 0x014, 1 << 16)
    ctrl1 = await machine.readl(APBH_BASE + 0x010)
    assert (ctrl1 & (1 << 16)) == (1 << 16), (
        f"APBH CTRL1 SET must be able to set CH0_AHB_ERROR_IRQ: ctrl1=0x{ctrl1:x}"
    )
    await machine.writel(APBH_BASE + 0x018, 1 << 16)

    await machine.writel(APBH_BASE + 0x020, 0xFFFFFFFF)
    devsel = await machine.readl(APBH_BASE + 0x020)
    assert devsel == 0, f"APBH DEVSEL must be entirely read-only: got 0x{devsel:x}"

    await machine.writel(APBX_BASE + 0x020, 0xFFFFFFFF)
    apbx_devsel = await machine.readl(APBX_BASE + 0x020)
    assert apbx_devsel == 0xFF000F00, (
        f"APBX DEVSEL must only accept writes to CH7/CH6/CH2 fields: got 0x{apbx_devsel:x}"
    )

    await machine.writel(APBX_BASE + 0x028, 0xFFFFFFFF)
    apbx_devsel = await machine.readl(APBX_BASE + 0x020)
    assert apbx_devsel == 0, (
        f"APBX DEVSEL CLR must clear all writable fields: got 0x{apbx_devsel:x}"
    )

    await machine.writel(APBX_BASE + 0x008, 0xC0000000)
    await machine.writel(APBX_BASE + 0x000, 0x0000FF00)
    ctrl0 = await machine.readl(APBX_BASE + 0x000)
    assert (ctrl0 & 0x0000FF00) == 0, (
        f"APBX CTRL0 bits 15:8 (CLKGATE_CHANNEL) must be read-only: ctrl0=0x{ctrl0:x}"
    )

    await machine.writel(APBH_BASE + 0x008, 0xC0000000)
    await machine.writel(APBH_BASE + 0x000, 0x0000FF00)
    ctrl0 = await machine.readl(APBH_BASE + 0x000)
    assert (ctrl0 & 0x0000FF00) != 0, (
        f"APBH CTRL0 bits 15:8 (CLKGATE_CHANNEL) must be writable: ctrl0=0x{ctrl0:x}"
    )
    await machine.writel(APBH_BASE + 0x008, 0x0000FF00)


@pytest.mark.asyncio
async def test_dma_reset_freeze_clkgate_contract(machine):
    """DMA reset/freeze/clkgate contract"""
    apbh_ch0_desc = SRAM_BASE + 0x4000
    apbh_ch1_desc = SRAM_BASE + 0x4040
    apbx_desc = SRAM_BASE + 0x4100
    apbh_ch0_cur = APBH_BASE + 0x040
    apbh_ch0_nxt = APBH_BASE + 0x050
    apbh_ch0_cmd = APBH_BASE + 0x060
    apbh_ch0_sema = APBH_BASE + 0x080
    apbh_ch1_cur = APBH_BASE + 0x0B0
    apbh_ch1_nxt = APBH_BASE + 0x0C0
    apbh_ch1_sema = APBH_BASE + 0x0F0
    apbx_ch0_cur = APBX_BASE + 0x040
    apbx_ch0_nxt = APBX_BASE + 0x050
    apbx_ch0_sema = APBX_BASE + 0x080

    terminal_command = DMA_SEMAPHORE | DMA_IRQONCMPLT

    async def write_descriptor_and_kick(nxt, sema, desc):
        await write_descriptor(machine, desc, 0, terminal_command, 0)
        await machine.writel(nxt, desc)
        await machine.writel(sema, 1)

    await machine.writel(APBH_BASE + 0x008, 0xC0000000)
    await machine.writel(APBX_BASE + 0x008, 0xC0000000)

    # APBH channel 0 RESET self-clears and resets channel registers.
    await write_descriptor_and_kick(apbh_ch0_nxt, apbh_ch0_sema, apbh_ch0_desc)
    current = await machine.readl(apbh_ch0_cur)
    assert current == apbh_ch0_desc, (
        f"APBH CH0 must load and run a NO_DMA_XFER command: got 0x{current:x}"
    )
    cmd = await machine.readl(apbh_ch0_cmd)
    assert cmd == 0x48, f"APBH CH0 CMD must reflect the loaded command: got 0x{cmd:x}"
    ctrl1 = await machine.readl(APBH_BASE + 0x010)
    assert ctrl1 == 1, f"APBH CH0 must set CMDCMPLT_IRQ in CTRL1: got 0x{ctrl1:x}"

    await machine.writel(APBH_BASE + 0x004, 0x00010000)
    ctrl0 = await machine.readl(APBH_BASE + 0x000)
    assert ctrl0 == 0, f"APBH CH0 RESET bit must auto-clear: got 0x{ctrl0:x}"
    current = await machine.readl(apbh_ch0_cur)
    assert current == 0, f"APBH CH0 CURCMDAR must be cleared by RESET: got 0x{current:x}"
    cmd = await machine.readl(apbh_ch0_cmd)
    assert cmd == 0, f"APBH CH0 CMD must be cleared by RESET: got 0x{cmd:x}"
    await machine.writel(APBH_BASE + 0x018, 0x00FFFFFF)

    # APBH CH0 FREEZE prevents command launch, clearing it resumes.
    await machine.writel(APBH_BASE + 0x004, 0x00000001)
    await write_descriptor_and_kick(apbh_ch0_nxt, apbh_ch0_sema, apbh_ch0_desc)
    current = await machine.readl(apbh_ch0_cur)
    assert current == 0, f"APBH CH0 must not launch while FREEZE is set: got 0x{current:x}"
    await machine.writel(APBH_BASE + 0x008, 0x00000001)
    current = await machine.readl(apbh_ch0_cur)
    assert current == apbh_ch0_desc, (
        f"APBH CH0 must resume and load the command when FREEZE is cleared: got 0x{current:x}"
    )
    sema = await machine.readl(apbh_ch0_sema)
    assert sema == 0, f"APBH CH0 SEMA must be decremented after resumed launch: got 0x{sema:x}"
    await machine.writel(APBH_BASE + 0x018, 0x00FFFFFF)

    # APBH CH1 CLKGATE_CHANNEL prevents command launch, clearing it resumes.
    await machine.writel(APBH_BASE + 0x004, 0x00000200)
    await write_descriptor_and_kick(apbh_ch1_nxt, apbh_ch1_sema, apbh_ch1_desc)
    current = await machine.readl(apbh_ch1_cur)
    assert current == 0, f"APBH CH1 must not launch while CLKGATE_CHANNEL is set: got 0x{current:x}"
    await machine.writel(APBH_BASE + 0x008, 0x00000200)
    current = await machine.readl(apbh_ch1_cur)
    assert current == apbh_ch1_desc, (
        f"APBH CH1 must resume and load the command when CLKGATE_CHANNEL is cleared: got 0x{current:x}"
    )
    await machine.writel(APBH_BASE + 0x018, 0x00FFFFFF)

    # APBX CH0 RESET and FREEZE behave the same.
    await write_descriptor_and_kick(apbx_ch0_nxt, apbx_ch0_sema, apbx_desc)
    current = await machine.readl(apbx_ch0_cur)
    assert current == apbx_desc, (
        f"APBX CH0 must load and run a NO_DMA_XFER command: got 0x{current:x}"
    )
    await machine.writel(APBX_BASE + 0x004, 0x00010000)
    ctrl0 = await machine.readl(APBX_BASE + 0x000)
    assert ctrl0 == 0, f"APBX CH0 RESET bit must auto-clear: got 0x{ctrl0:x}"
    current = await machine.readl(apbx_ch0_cur)
    assert current == 0, f"APBX CH0 CURCMDAR must be cleared by RESET: got 0x{current:x}"
    await machine.writel(APBX_BASE + 0x018, 0x00FFFFFF)

    await machine.writel(APBX_BASE + 0x004, 0x00000001)
    await write_descriptor_and_kick(apbx_ch0_nxt, apbx_ch0_sema, apbx_desc)
    current = await machine.readl(apbx_ch0_cur)
    assert current == 0, f"APBX CH0 must not launch while FREEZE is set: got 0x{current:x}"
    await machine.writel(APBX_BASE + 0x008, 0x00000001)
    current = await machine.readl(apbx_ch0_cur)
    assert current == apbx_desc, (
        f"APBX CH0 must resume and load the command when FREEZE is cleared: got 0x{current:x}"
    )


@pytest.mark.asyncio
@pytest.mark.parametrize("base", [APBH_BASE, APBX_BASE])
async def test_dma_global_gate_and_soft_reset(machine, base):
    """The independent block gate retains queued work, while SFTRST discards it."""
    cur, nxt, sema = base + 0x040, base + 0x050, base + 0x080
    desc = SRAM_BASE + 0x4200
    await write_descriptor(machine, desc, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.writel(base + 0x008, 1 << 31)
    assert await machine.readl(base) == 1 << 30
    await machine.writel(nxt, desc)
    await machine.writel(sema, 1)
    await machine.clock_step(1000)
    assert await machine.readl(cur) == 0
    assert await machine.readl(sema) == 1 << 16
    await machine.writel(base + 0x008, 1 << 30)
    assert await machine.readl(cur) == desc
    assert await machine.readl(sema) == 0
    assert await machine.readl(base + 0x010) & 1
    await machine.writel(base + 0x004, 1 << 30)
    await machine.writel(base + 0x018, 1)
    await machine.writel(nxt, desc + 0x40)
    await write_descriptor(machine, desc + 0x40, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == desc
    assert await machine.readl(sema) == 1 << 16
    assert not (await machine.readl(base + 0x010)) & 1
    await machine.writel(base + 0x008, 1 << 30)
    assert await machine.readl(cur) == desc + 0x40
    assert await machine.readl(base + 0x010) & 1
    await machine.writel(base + 0x004, 1 << 31)
    assert await machine.readl(base) == 0xC0000000
    assert await machine.readl(base + 0x010) == 0
    assert await machine.readl(cur) == await machine.readl(nxt) == await machine.readl(sema) == 0
    await machine.writel(base + 0x008, 0xC0000000)
    assert await machine.readl(cur) == 0


@pytest.mark.asyncio
@pytest.mark.parametrize("base", [APBH_BASE, APBX_BASE])
async def test_dma_zero_phore_stops_before_next_descriptor(machine, base):
    """PHORE=0 prevents even a chained descriptor without SEMAPHORE from running."""
    cur, nxt, sema = base + 0x040, base + 0x050, base + 0x080
    first, second, third = (SRAM_BASE + offset for offset in (0x4300, 0x4340, 0x4380))
    await write_descriptor(machine, first, second, DMA_CHAIN | DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await write_descriptor(machine, second, third, DMA_CHAIN)
    await write_descriptor(machine, third, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.writel(base + 0x008, 0xC0000000)
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == first
    assert await machine.readl(nxt) == second
    assert await machine.readl(sema) == 0
    assert await machine.readl(base + 0x010) & 1
    assert await machine.readl(base + 0x090) & 0x1F == 0
    await machine.writel(base + 0x018, 1)
    await machine.clock_step(1000)
    assert await machine.readl(cur) == first
    assert not (await machine.readl(base + 0x010)) & 1
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == third
    assert await machine.readl(sema) == 0
    assert await machine.readl(base + 0x010) & 1


@pytest.mark.asyncio
@pytest.mark.parametrize("gate", [1 << 4, 1 << 12, 1 << 30])
async def test_gpmi_wait4endcmd_frozen_retirement(machine, gate):
    """END while gated is latched, then retired once without advancing at PHORE=0."""
    cur, nxt, sema = (APBH_BASE + offset for offset in (0x200, 0x210, 0x240))
    first, second = SRAM_BASE + 0x4400, SRAM_BASE + 0x4440
    await machine.writel(CLKCTRL_BASE + 0x080, 1)
    await machine.writel(GPMI_BASE, 0)
    await machine.writel(APBH_BASE + 0x008, 0xC0000000)
    for cs in range(4):
        await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", cs, 0)
    await write_descriptor(
        machine,
        first,
        second,
        DMA_CHAIN
        | DMA_ONE_PIO_WORD
        | DMA_WAIT4ENDCMD
        | DMA_NANDWAIT4READY
        | DMA_SEMAPHORE
        | DMA_IRQONCMPLT,
        0,
        (3 << 24) | (1 << 23),
    )
    await write_descriptor(machine, second, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == first
    assert await machine.readl(sema) == 1 << 16
    assert await machine.readl(APBH_BASE + 0x250) & 0x1F == 0x15
    assert not (await machine.readl(APBH_BASE + 0x010)) & (1 << 4)
    await machine.writel(APBH_BASE + 0x004, gate)
    await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", 0, 1)
    await machine.clock_step(1000)
    assert await machine.readl(cur) == first
    assert await machine.readl(sema) == 1 << 16
    assert not (await machine.readl(APBH_BASE + 0x010)) & (1 << 4)
    await machine.writel(APBH_BASE + 0x008, gate)
    assert await machine.readl(cur) == first
    assert await machine.readl(nxt) == second
    assert await machine.readl(sema) == 0
    assert await machine.readl(APBH_BASE + 0x010) & (1 << 4)
    await machine.writel(APBH_BASE + 0x018, 1 << 4)
    await machine.clock_step(1000)
    assert not (await machine.readl(APBH_BASE + 0x010)) & (1 << 4)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == second
    assert await machine.readl(sema) == 0
    assert await machine.readl(APBH_BASE + 0x010) & (1 << 4)


@pytest.mark.asyncio
async def test_gpmi_soft_reset_cancels_wait4endcmd(machine):
    """An outstanding peripheral END must not revive a reset DMA channel."""
    cur, nxt, sema = (APBH_BASE + offset for offset in (0x200, 0x210, 0x240))
    first = SRAM_BASE + 0x4500
    await machine.writel(CLKCTRL_BASE + 0x080, 1)
    await machine.writel(GPMI_BASE, 0)
    await machine.writel(APBH_BASE + 0x008, 0xC0000000)
    for cs in range(4):
        await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", cs, 0)
    await write_descriptor(
        machine,
        first,
        0,
        DMA_ONE_PIO_WORD | DMA_WAIT4ENDCMD | DMA_NANDWAIT4READY | DMA_SEMAPHORE | DMA_IRQONCMPLT,
        0,
        (3 << 24) | (1 << 23),
    )
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    assert await machine.readl(sema) == 1 << 16
    await machine.writel(APBH_BASE + 0x004, 1 << 31)
    await machine.writel(APBH_BASE + 0x008, 0xC0000000)
    await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", 0, 1)
    await machine.clock_step(1000)
    assert await machine.readl(cur) == await machine.readl(nxt) == await machine.readl(sema) == 0
    assert await machine.readl(APBH_BASE + 0x010) == 0


@pytest.mark.asyncio
async def test_apbx_wait4endcmd_global_gate(machine):
    """An I2C END can arrive while APBX is gated; only DMA retirement waits."""
    cur, nxt, sema, debug = (APBX_BASE + offset for offset in (0x190, 0x1A0, 0x1D0, 0x1E0))
    first, second, buffer = (SRAM_BASE + offset for offset in (0x4600, 0x4640, 0x4680))
    await machine.writel(APBX_BASE + 0x008, 0xC0000000)
    await machine.writel(APBX_BASE + 0x014, 1 << 11)
    await machine.writel(I2C_BASE + 0x044, 0x4000)
    await machine.writel(buffer, 0x03020156)
    await machine.writel(buffer + 4, 0x00000504)
    cmd = (
        (6 << 16)
        | DMA_ONE_PIO_WORD
        | DMA_CHAIN
        | DMA_WAIT4ENDCMD
        | DMA_SEMAPHORE
        | DMA_IRQONCMPLT
        | 2
    )
    pio = (1 << 29) | (1 << 20) | (1 << 19) | (1 << 17) | (1 << 16) | 6
    await write_descriptor(machine, first, second, cmd, buffer, pio)
    await write_descriptor(machine, second, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == first
    assert await machine.readl(sema) == 1 << 16
    assert await machine.readl(debug) & 0x1F == 0x15
    await machine.writel(APBX_BASE + 0x004, 1 << 30)
    await machine.clock_step(100_000)
    assert not (await machine.readl(I2C_BASE)) & (1 << 29)
    assert await machine.readl(sema) == 1 << 16
    assert not (await machine.readl(APBX_BASE + 0x010)) & (1 << 3)
    assert not (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 26)
    await machine.writel(APBX_BASE + 0x008, 1 << 30)
    assert await machine.readl(sema) == 0
    assert await machine.readl(cur) == first
    assert await machine.readl(nxt) == second
    assert await machine.readl(APBX_BASE + 0x010) & (1 << 3)
    assert await machine.readl(ICOLL_BASE + 0x040) & (1 << 26)
    await machine.writel(APBX_BASE + 0x018, 1 << 3)
    assert not (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 26)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == second
    assert await machine.readl(sema) == 0
    assert await machine.readl(ICOLL_BASE + 0x040) & (1 << 26)


@pytest.mark.asyncio
@pytest.mark.parametrize("contender", [5, 6, 7])
async def test_apbh_nand_lock_until_unlocked_descriptor_end(machine, contender):
    """A NAND grant survives a zero PHORE and an asynchronous final command."""

    def reg(channel, offset):
        return APBH_BASE + 0x40 + 0x70 * channel + offset

    first, last, other, non_nand = (SRAM_BASE + off for off in (0x4700, 0x4740, 0x4780, 0x47C0))
    terminal = DMA_SEMAPHORE | DMA_IRQONCMPLT
    nandlock = 1 << 4
    lock_view = 1 << 25
    await machine.writel(CLKCTRL_BASE + 0x080, 1)
    await machine.writel(GPMI_BASE, 0)
    await machine.writel(APBH_BASE + 8, 0xC0000000)
    for cs in range(4):
        await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", cs, 0)
    await write_descriptor(machine, first, last, terminal | DMA_CHAIN | nandlock)
    await write_descriptor(
        machine,
        last,
        0,
        terminal | DMA_WAIT4ENDCMD | DMA_NANDWAIT4READY | DMA_ONE_PIO_WORD,
        0,
        (3 << 24) | (1 << 23),
    )
    await write_descriptor(machine, other, 0, terminal)
    await write_descriptor(machine, non_nand, 0, terminal)
    await machine.writel(reg(4, 0x10), first)
    await machine.writel(reg(4, 0x40), 1)
    assert await machine.readl(reg(4, 0x40)) == 0
    assert await machine.readl(reg(4, 0x50)) & lock_view

    await machine.writel(reg(contender, 0x10), other)
    await machine.writel(reg(contender, 0x40), 1)
    assert await machine.readl(reg(contender, 0)) == 0
    assert await machine.readl(reg(contender, 0x40)) == 0x10000
    assert not (await machine.readl(reg(contender, 0x50))) & lock_view

    # NANDLOCK cannot block unrelated APBH channels.
    await machine.writel(reg(0, 0x10), non_nand)
    await machine.writel(reg(0, 0x40), 1)
    assert await machine.readl(reg(0, 0)) == non_nand
    assert await machine.readl(reg(0, 0x40)) == 0
    await machine.writel(APBH_BASE + 0x18, 0xFF)

    await machine.writel(reg(4, 0x40), 1)
    assert await machine.readl(reg(4, 0)) == last
    assert await machine.readl(reg(4, 0x50)) & lock_view
    assert await machine.readl(reg(contender, 0)) == 0
    await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", 0, 1)
    assert not (await machine.readl(reg(4, 0x50))) & lock_view
    assert await machine.readl(reg(4, 0x40)) == 0
    assert await machine.readl(reg(contender, 0)) == other
    assert await machine.readl(reg(contender, 0x40)) == 0
    assert (await machine.readl(APBH_BASE + 0x10)) & 0xFF == (1 << 4) | (1 << contender)


@pytest.mark.asyncio
async def test_apbh_nand_owner_reset_releases_queued_channel(machine):
    first, other = SRAM_BASE + 0x4800, SRAM_BASE + 0x4840
    terminal = DMA_SEMAPHORE | DMA_IRQONCMPLT
    await machine.writel(APBH_BASE + 8, 0xC0000000)
    # CH7 obtains the grant; CH4 waits, even though it has a lower number.
    await write_descriptor(machine, first, 0, terminal | (1 << 4))
    await write_descriptor(machine, other, 0, terminal)
    await machine.writel(APBH_BASE + 0x360, first)
    await machine.writel(APBH_BASE + 0x390, 1)
    assert await machine.readl(APBH_BASE + 0x3A0) & (1 << 25)
    await machine.writel(APBH_BASE + 0x210, other)
    await machine.writel(APBH_BASE + 0x240, 1)
    assert await machine.readl(APBH_BASE + 0x200) == 0
    await machine.writel(APBH_BASE + 4, 1 << 23)
    assert not (await machine.readl(APBH_BASE + 0x3A0)) & (1 << 25)
    assert await machine.readl(APBH_BASE + 0x200) == other
    assert await machine.readl(APBH_BASE + 0x240) == 0


@pytest.mark.asyncio
@pytest.mark.parametrize("base", [APBH_BASE, APBX_BASE])
async def test_dma_zero_descriptor_address_is_valid(machine, base):
    """Address zero is mapped SRAM; only CHAIN/validity ends a list."""
    first = SRAM_BASE + 0x4880
    terminal = DMA_SEMAPHORE | DMA_IRQONCMPLT
    await write_descriptor(machine, SRAM_BASE, 0, terminal)
    await write_descriptor(machine, first, SRAM_BASE, DMA_CHAIN | DMA_SEMAPHORE)
    await machine.writel(base + 8, 0xC0000000)
    await machine.writel(base + 0x50, first)
    await machine.writel(base + 0x80, 1)
    assert await machine.readl(base + 0x40) == first
    assert await machine.readl(base + 0x50) == 0
    assert await machine.readl(base + 0x90) & (1 << 24)
    await machine.writel(base + 0x80, 1)
    assert await machine.readl(base + 0x40) == SRAM_BASE
    assert await machine.readl(base + 0x60) == terminal
    assert await machine.readl(base + 0x80) == 0
    assert not (await machine.readl(base + 0x90)) & (1 << 24)
    assert await machine.readl(base + 0x10) & 1


@pytest.mark.asyncio
@pytest.mark.parametrize("base", [APBH_BASE, APBX_BASE])
async def test_dma_failed_descriptor_fetch_latches_error(machine, base):
    """Unmapped physical bus reads raise AHB_ERROR without fake completion."""
    await machine.writel(base + 8, 0xC0000000)
    # Above the peripheral window, outside SRAM mirrors, DRAM and OCROM.
    await machine.writel(base + 0x50, 0x90000000)
    await machine.writel(base + 0x80, 1)
    assert await machine.readl(base + 0x10) & 0x10001 == 0x10000
    assert await machine.readl(base + 0x80) == 0x10000
    assert await machine.readl(base + 0x40) == 0
    await machine.writel(base + 0x18, 1 << 16)
    assert not (await machine.readl(base + 0x10)) & (1 << 16)


@pytest.mark.asyncio
@pytest.mark.parametrize("base", [APBH_BASE, APBX_BASE])
async def test_long_dma_chain_yields_and_resumes(machine, base):
    start, count, stride = SRAM_BASE + 0x10000, 600, 16
    end = start + (count - 1) * stride
    cur, nxt, sema = base + 0x40, base + 0x50, base + 0x80
    for i in range(count):
        address = start + i * stride
        last = i == count - 1
        await write_descriptor(
            machine,
            address,
            0 if last else address + stride,
            DMA_SEMAPHORE | DMA_IRQONCMPLT if last else DMA_CHAIN,
        )
    await machine.writel(base + 8, 0xC0000000)
    await machine.writel(nxt, start)
    await machine.writel(sema, 1)
    partial = await machine.readl(cur)
    assert start < partial < end
    assert await machine.readl(sema) == 1 << 16
    assert not (await machine.readl(base + 0x10)) & 1
    await machine.writel(base + 4, 1)
    await machine.clock_step(5000)
    assert await machine.readl(cur) == partial
    await machine.writel(base + 8, 1)
    await machine.clock_step(5000)
    assert await machine.readl(cur) == end
    assert await machine.readl(sema) == 0
    assert await machine.readl(base + 0x10) & 1


@pytest.mark.asyncio
@pytest.mark.parametrize("base", [APBH_BASE, APBX_BASE])
async def test_cyclic_dma_chain_remains_schedulable(machine, base):
    first, second, other = (SRAM_BASE + offset for offset in (0x18000, 0x18010, 0x18020))
    cur, nxt, sema = base + 0x40, base + 0x50, base + 0x80
    await write_descriptor(machine, first, second, DMA_CHAIN)
    await write_descriptor(machine, second, first, DMA_CHAIN | DMA_IRQONCMPLT)
    await write_descriptor(machine, other, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.writel(base + 8, 0xC0000000)
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) in (first, second)
    assert await machine.readl(sema) == 1 << 16
    # A concurrently queued channel must not be starved by the ring.
    await machine.writel(base + 0xC0, other)
    await machine.writel(base + 0xF0, 1)
    await machine.clock_step(3000)
    assert await machine.readl(base + 0xB0) == other
    assert await machine.readl(base + 0xF0) == 0
    assert await machine.readl(base + 0x10) & 3 == 3
    assert await machine.readl(sema) == 1 << 16
    # Replacing the next descriptor with a terminal command stops the
    # running ring; then reset a new ring with a continuation pending.
    await write_descriptor(machine, first, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT)
    await machine.clock_step(3000)
    assert await machine.readl(cur) == first
    assert await machine.readl(sema) == 0
    await write_descriptor(machine, first, second, DMA_CHAIN)
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    await machine.writel(base + 4, 1 << 16)
    await machine.clock_step(5000)
    assert await machine.readl(cur) == await machine.readl(nxt) == await machine.readl(sema) == 0


@pytest.mark.asyncio
@pytest.mark.parametrize("reuse_address", [False, True])
async def test_gpmi_old_wait_does_not_block_reused_dma_channel(machine, reuse_address):
    """The old WAIT_FOR_READY's END is not a new descriptor's END."""
    cur, nxt, sema = (APBH_BASE + offset for offset in (0x200, 0x210, 0x240))
    first = SRAM_BASE + 0x6600
    new = first if reuse_address else first + 0x40
    await machine.writel(CLKCTRL_BASE + 0x80, 1)
    await machine.writel(GPMI_BASE, 0)
    await machine.writel(APBH_BASE + 8, 0xC0000000)
    await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", 0, 0)
    await write_descriptor(
        machine,
        first,
        0,
        DMA_ONE_PIO_WORD | DMA_WAIT4ENDCMD | DMA_NANDWAIT4READY | DMA_SEMAPHORE | DMA_IRQONCMPLT,
        0,
        (3 << 24) | (1 << 23),
    )
    await machine.writel(nxt, first)
    await machine.writel(sema, 1)
    assert await machine.readl(sema) == 1 << 16
    await machine.writel(APBH_BASE + 4, 1 << 20)
    assert await machine.readl(sema) == 0
    # This descriptor does not start a GPMI WAIT operation. It must not
    # attach itself to the previous command merely because CH4 matches.
    await write_descriptor(machine, new, 0, DMA_WAIT4ENDCMD | DMA_SEMAPHORE | DMA_IRQONCMPLT, 0)
    await machine.writel(nxt, new)
    await machine.writel(sema, 1)
    assert await machine.readl(cur) == new
    assert await machine.readl(sema) == 0
    assert await machine.readl(APBH_BASE + 0x10) & (1 << 4)
    await machine.writel(APBH_BASE + 0x18, 1 << 4)
    await machine.set_irq_in("/machine/soc/gpmi", "rdy-busy", 0, 1)
    await machine.clock_step(1000)
    assert await machine.readl(cur) == new
    assert await machine.readl(sema) == 0
    assert not (await machine.readl(APBH_BASE + 0x10)) & (1 << 4)
