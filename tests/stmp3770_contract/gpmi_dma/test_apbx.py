import pytest
from framework.constants import APBX_BASE, AUDIOADC_BASE, ICOLL_BASE, SPDIF_BASE
from helpers.dma import (
    DMA_CHAIN,
    DMA_CMD_DMA_READ,
    DMA_CMD_DMA_SENSE,
    DMA_CMD_DMA_WRITE,
    DMA_IRQONCMPLT,
    DMA_SEMAPHORE,
    write_descriptor,
)


@pytest.mark.asyncio
async def test_apbx_dma_64k_and_ahb_error_contract(machine):
    """Capture real timed ADC words; exercise the SPDIF bus-error route."""
    nxt, cmd_reg, bar_reg, sema = (APBX_BASE + off for off in (0x50, 0x60, 0x70, 0x80))
    await machine.writel(APBX_BASE + 8, 0xC0000000)
    await machine.writel(AUDIOADC_BASE + 8, 0xC0000000)
    await machine.writel(AUDIOADC_BASE + 0x20, 0x10180000)
    ok_descriptor, test_bar = 0x500, 0x10000
    await write_descriptor(machine, ok_descriptor, 0, DMA_SEMAPHORE | DMA_CMD_DMA_WRITE, test_bar)
    for offset in (-4, 0, 0x8000, 0xFFFC):
        await machine.writel(test_bar + offset, 0xDEADBEEF)
    await machine.writel(nxt, ok_descriptor)
    await machine.writel(sema, 1)
    assert await machine.readl(test_bar) == 0xDEADBEEF
    await machine.writel(AUDIOADC_BASE, 1)
    # 16384 words, two words per 32-us frame; batches of eight words.
    await machine.clock_step(8192 * 32000 - 1)
    assert await machine.readl(sema) == 1 << 16
    assert await machine.readl(APBX_BASE + 0xA0) == 0x00200020
    assert await machine.readl(test_bar + 0xFFFC) == 0xDEADBEEF
    await machine.clock_step(1)
    assert await machine.readl(sema) == 0
    for offset in (0, 0x8000, 0xFFFC):
        assert await machine.readl(test_bar + offset) == 0
    assert await machine.readl(test_bar - 4) == 0xDEADBEEF
    assert await machine.readl(bar_reg) == test_bar
    assert await machine.readl(cmd_reg) & 0xFFFF == 0x41

    # SPDIF is a transmitter. A memory-to-peripheral read of an invalid
    # address must still raise channel 2's actual AHB error and IRQ.
    await machine.writel(SPDIF_BASE + 8, 0xC0000000)
    await machine.writel(SPDIF_BASE, 1)
    err_descriptor = 0x510
    await write_descriptor(machine, err_descriptor, 0, DMA_SEMAPHORE | DMA_CMD_DMA_READ, 0xDEAD0000)
    await machine.writel(APBX_BASE + 0x130, err_descriptor)
    await machine.writel(APBX_BASE + 0x160, 1)
    ctrl1 = await machine.readl(APBX_BASE + 0x010)
    assert ctrl1 & (1 << 18), "APBX CH2 must report the AHB bus error"
    raw = await machine.readl(ICOLL_BASE + 0x040)
    assert raw & (1 << 9), "SPDIF_DMA ICOLL source must assert"


@pytest.mark.asyncio
async def test_apbx_dma_sense_reserved_contract(machine):
    """APBX DMA SENSE reserved contract"""
    apbx_ch0_cur = APBX_BASE + 0x040
    apbx_ch0_nxt = APBX_BASE + 0x050
    apbx_ch0_cmd = APBX_BASE + 0x060
    apbx_ch0_bar = APBX_BASE + 0x070
    apbx_ch0_sema = APBX_BASE + 0x080
    sense_descriptor = 0x00000520
    success_descriptor = 0x00000530
    error_target = 0x00000540

    await machine.writel(APBX_BASE + 0x008, 0xC0000000)
    await machine.writel(APBX_BASE + 0x018, 0x00FFFFFF)

    # APBX COMMAND=3 is reserved. It must not act like APBH DMA_SENSE
    # and instead should be treated as a NO_DMA_XFER with CHAIN/SEMAPHORE/IRQ.
    await machine.writel(error_target, 0xDEADBEEF)

    await write_descriptor(
        machine,
        sense_descriptor,
        success_descriptor,
        DMA_CMD_DMA_SENSE | DMA_CHAIN | DMA_IRQONCMPLT | DMA_SEMAPHORE,
        error_target,
    )
    await write_descriptor(machine, success_descriptor, 0, DMA_SEMAPHORE | DMA_IRQONCMPLT, 0)

    await machine.writel(apbx_ch0_nxt, sense_descriptor)
    # Both descriptors decrement PHORE, so admit both with two credits.
    await machine.writel(apbx_ch0_sema, 2)

    current = await machine.readl(apbx_ch0_cur)
    assert current == success_descriptor, (
        f"APBX COMMAND=3 reserved must chain to NXTCMDAR instead of branching to BAR: got 0x{current:x}"
    )
    cmd = await machine.readl(apbx_ch0_cmd)
    assert (cmd & 0x00000003) == 0, (
        f"APBX COMMAND=3 reserved must leave the loaded command as the next descriptor: got 0x{cmd:x}"
    )
    bar = await machine.readl(apbx_ch0_bar)
    assert bar == 0, (
        f"APBX COMMAND=3 reserved must not use the sense descriptor BAR as a transfer address: got 0x{bar:x}"
    )
    target = await machine.readl(error_target)
    assert target == 0xDEADBEEF, (
        f"APBX COMMAND=3 reserved must not write to the BAR target: got 0x{target:x}"
    )
    sema = await machine.readl(apbx_ch0_sema)
    assert sema == 0, f"APBX COMMAND=3 reserved must consume the semaphore: got 0x{sema:x}"
    ctrl1 = await machine.readl(APBX_BASE + 0x010)
    assert (ctrl1 & 1) != 0, (
        f"APBX COMMAND=3 reserved must still honor IRQONCMPLT: ctrl1=0x{ctrl1:x}"
    )
