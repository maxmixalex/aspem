import pytest
from framework.constants import APBX_BASE, APPUART_BASE, DBGUART_BASE, ICOLL_BASE
from helpers.dma import write_descriptor


@pytest.mark.asyncio
async def test_app_uart_register_contract(machine):
    """Application UART register contract"""
    assert (await machine.readl(APPUART_BASE + 0x000)) == 0xC0030000, (
        "UARTAPP CTRL0 must reset with SFTRST, CLKGATE, and RXTIMEOUT=3"
    )
    assert (await machine.readl(APPUART_BASE + 0x010)) == 0, (
        "UARTAPP CTRL1 must reset with no TX DMA command pending"
    )
    assert (await machine.readl(APPUART_BASE + 0x020)) == 0x00220300, (
        "UARTAPP CTRL2 must reset with both FIFOs half-level and RX/TX enabled"
    )
    assert (await machine.readl(APPUART_BASE + 0x070)) == 0xC9F00000, (
        "UARTAPP STAT must reset with present/high-speed, empty FIFOs, and four invalid RX bytes"
    )
    assert (await machine.readl(APPUART_BASE + 0x080)) == 0, (
        "UARTAPP DEBUG must reset with all DMA signal state low"
    )
    assert (await machine.readl(APPUART_BASE + 0x090)) == 0x02000000, (
        "UARTAPP VERSION must report block v2.0"
    )

    await machine.writel(APPUART_BASE + 0x010, 0xFFFFFFFF)
    assert (await machine.readl(APPUART_BASE + 0x010)) == 0x1000FFFF, (
        "UARTAPP CTRL1 must retain only RUN and XFER_COUNT"
    )
    await machine.writel(APPUART_BASE + 0x020, 0xFFFFFFFF)
    assert (await machine.readl(APPUART_BASE + 0x020)) == 0xFF77FFC7, (
        "UARTAPP CTRL2 must ignore its documented reserved fields"
    )
    await machine.writel(APPUART_BASE + 0x030, 0xFFFFFFFF)
    assert (await machine.readl(APPUART_BASE + 0x030)) == 0xFFFF3FFF, (
        "UARTAPP LINECTRL must retain only its documented baud and framing fields"
    )
    await machine.writel(APPUART_BASE + 0x040, 0xFFFFFFFF)
    assert (await machine.readl(APPUART_BASE + 0x040)) == 0xFFFF3FFE, (
        "UARTAPP LINECTRL2 must retain its documented fields and reject BRK"
    )
    await machine.writel(APPUART_BASE + 0x050, 0xFFFFFFFF)
    assert (await machine.readl(APPUART_BASE + 0x050)) == 0x07FF07FF, (
        "UARTAPP INTR must retain only documented enable and status bits"
    )
    raw0 = await machine.readl(ICOLL_BASE + 0x040)
    assert (raw0 & (1 << 24)) != 0, "enabled UARTAPP interrupt status must assert ICOLL source 24"
    assert (raw0 & ((1 << 23) | (1 << 25))) == 0, (
        "UARTAPP device status must not assert APBX-owned TX/RX DMA sources"
    )

    await machine.writel(APPUART_BASE + 0x004, 0x80000000)
    assert (await machine.readl(APPUART_BASE + 0x000)) == 0xC0030000, (
        "UARTAPP SFTRST must restore the block reset state and gate clocks"
    )


@pytest.mark.asyncio
async def test_app_uart_fifo_ifls_contract(machine):
    """Application UART FIFO IFLS threshold contract"""
    await machine.writel(APPUART_BASE + 8, 0xC0000000)
    await machine.writel(APPUART_BASE + 0x030, 0x10)
    await machine.writel(APPUART_BASE + 0x020, 0x00220381)
    await machine.writel(APPUART_BASE + 0x050, 0x00200020)

    assert (await machine.readl(APPUART_BASE + 0x050)) == 0x00200020, (
        "UARTAPP TXIS must be set when TX FIFO is empty below the default threshold"
    )

    await machine.writel(APPUART_BASE + 0x060, 0x5A)
    assert (await machine.readl(APPUART_BASE + 0x050)) == 0x00200020, (
        "UARTAPP TXIS must remain the only active status after the first four bytes"
    )

    await machine.writel(APPUART_BASE + 0x060, 0x5A)
    assert (await machine.readl(APPUART_BASE + 0x050)) == 0x00200030, (
        "UARTAPP RXIS must be set when RX FIFO reaches the half-level threshold"
    )

    assert (await machine.readl(APPUART_BASE + 0x060)) == 0x0000005A, (
        "UARTAPP LBE must return the looped-back TX data on DATA read"
    )
    assert (await machine.readl(APPUART_BASE + 0x050)) == 0x00200020, (
        "UARTAPP RXIS must clear after RX FIFO drops below the half-level threshold"
    )

    await machine.writel(APPUART_BASE + 0x020, 0x00000381)
    assert (await machine.readl(APPUART_BASE + 0x050)) == 0x00200030, (
        "UARTAPP RXIS and TXIS must both be set at the one-eighth threshold"
    )


@pytest.mark.asyncio
async def test_app_uart_dma_fifo_contract(machine):
    """Application UART DMA FIFO data contract"""
    tx_descriptor = 0x00000600
    rx_descriptor = 0x00000620
    tx_buffer = 0x00001000
    rx_buffer = 0x00001010
    ch7_nxtcmdar = APBX_BASE + 0x360
    ch7_sema = APBX_BASE + 0x390
    ch6_nxtcmdar = APBX_BASE + 0x2F0
    ch6_sema = APBX_BASE + 0x320

    tx_cmd = (
        (4 << 16)  # XFER_COUNT
        | (1 << 12)  # CMDWORDS
        | (1 << 7)  # WAIT4ENDCMD
        | (1 << 6)  # SEMAPHORE
        | (1 << 3)  # IRQONCMPLT
        | 2  # DMA_READ
    )
    tx_pio = (1 << 28) | 4  # RUN + XFER_COUNT

    rx_cmd = (
        (4 << 16)  # XFER_COUNT
        | (1 << 12)  # CMDWORDS
        | (1 << 7)  # WAIT4ENDCMD
        | (1 << 6)  # SEMAPHORE
        | (1 << 3)  # IRQONCMPLT
        | 1  # DMA_WRITE
    )
    rx_pio = (1 << 29) | 4  # RUN + XFER_COUNT

    await machine.writel(APBX_BASE + 0x008, 0xC0000000)
    await machine.writel(APBX_BASE + 0x014, 0x0000C000)

    await machine.writel(APPUART_BASE + 0x030, 0x10)
    await machine.writel(APPUART_BASE + 8, 0xC0000000)
    await machine.writel(APPUART_BASE + 0x020, 0x03220381)

    await machine.writel(tx_buffer, 0x05040302)
    await write_descriptor(machine, tx_descriptor, 0, tx_cmd, tx_buffer, tx_pio)

    await write_descriptor(machine, rx_descriptor, 0, rx_cmd, rx_buffer, rx_pio)

    await machine.writel(ch7_nxtcmdar, tx_descriptor)
    await machine.writel(ch7_sema, 1)

    assert (await machine.readl(ch7_sema)) == 0, (
        "APBX UART TX channel semaphore must be decremented on completion"
    )
    assert ((await machine.readl(APBX_BASE + 0x010)) & (1 << 7)) == (1 << 7), (
        "APBX UART TX channel CMDCMPLT status must be set"
    )

    await machine.writel(ch6_nxtcmdar, rx_descriptor)
    await machine.writel(ch6_sema, 1)

    assert (await machine.readl(ch6_sema)) == 0, (
        "APBX UART RX channel semaphore must be decremented on completion"
    )
    assert ((await machine.readl(APBX_BASE + 0x010)) & (1 << 6)) == (1 << 6), (
        "APBX UART RX channel CMDCMPLT status must be set"
    )

    assert (await machine.readl(rx_buffer)) == 0x05040302, (
        "APBX UART RX DMA must read back the looped-back TX bytes"
    )
    assert ((await machine.readl(ICOLL_BASE + 0x040)) & (1 << 23)) != 0, (
        "APBX UART TX DMA completion must assert ICOLL source 23"
    )
    assert ((await machine.readl(ICOLL_BASE + 0x040)) & (1 << 25)) != 0, (
        "APBX UART RX DMA completion must assert ICOLL source 25"
    )


@pytest.mark.asyncio
async def test_app_uart_serial_timing_contract(machine):
    """Application UART serial timing contract"""
    await machine.writel(APPUART_BASE + 8, 0xC0000000)
    # LINECTRL: FEN=1, WLEN=3 (8 bits), BAUD_DIVINT=3, BAUD_DIVFRAC=44
    # divisor = 3*64 + 44 = 0xEC (3.25 Mbit/s from 24 MHz UARTCLK)
    await machine.writel(APPUART_BASE + 0x030, 0x00032C70)
    await machine.writel(APPUART_BASE + 0x020, 0x00000381)
    await machine.writel(APPUART_BASE + 0x050, 0x00300000)

    assert ((await machine.readl(APPUART_BASE + 0x070)) & (1 << 29)) == 0, (
        "UARTAPP STAT.BUSY must be low when idle"
    )

    await machine.writel(APPUART_BASE + 0x060, 0x0000005A)
    assert ((await machine.readl(APPUART_BASE + 0x070)) & (1 << 29)) != 0, (
        "UARTAPP STAT.BUSY must be high after a DATA write"
    )
    assert (await machine.readl(APPUART_BASE + 0x060)) == 0, (
        "UARTAPP DATA must be empty before the first byte-time"
    )

    await machine.clock_step(5000)
    assert (await machine.readl(APPUART_BASE + 0x060)) == 0x0000005A, (
        "UARTAPP LBE data must be received after one byte-time"
    )
    assert ((await machine.readl(APPUART_BASE + 0x070)) & (1 << 29)) != 0, (
        "UARTAPP STAT.BUSY must remain high while TX FIFO is not empty"
    )

    await machine.clock_step(15000)
    assert ((await machine.readl(APPUART_BASE + 0x070)) & (1 << 29)) == 0, (
        "UARTAPP STAT.BUSY must be low after TX FIFO is empty"
    )
    assert ((await machine.readl(APPUART_BASE + 0x050)) & 0x30) == 0x30, (
        "UARTAPP TXIS and RXIS must be set once transmission completes"
    )


@pytest.mark.asyncio
async def test_debug_uart_register_contract(machine):
    """Debug UART register contract"""
    # After ROM boot init, CR is 0x301 (UARTEN|TXE|RXE) and IBRD/FBRD/LCR_H
    # are configured for 115200 baud.  The RW mask test below still works
    # because writing 0xffffffff masks to the writable bits.
    assert (await machine.readl(DBGUART_BASE + 0x030)) == 0x00000301, (
        "UARTDBG CR must reflect ROM boot init (UARTEN|TXE|RXE)"
    )
    assert (await machine.readl(DBGUART_BASE + 0x034)) == 0x00000012, (
        "UARTDBG IFLS must reset both FIFO levels to half"
    )

    await machine.writel(DBGUART_BASE + 0x030, 0xFFFFFFFF)
    assert (await machine.readl(DBGUART_BASE + 0x030)) == 0x0000FFC7, (
        "UARTDBG CR must reject unavailable and reserved bits"
    )
    await machine.writel(DBGUART_BASE + 0x034, 0xFFFFFFFF)
    assert (await machine.readl(DBGUART_BASE + 0x034)) == 0x0000003F, (
        "UARTDBG IFLS must expose only RX/TX FIFO level fields"
    )
    await machine.writel(DBGUART_BASE + 0x038, 0xFFFFFFFF)
    assert (await machine.readl(DBGUART_BASE + 0x038)) == 0x000007FF, (
        "UARTDBG IMSC must expose only documented interrupt masks"
    )
    await machine.writel(DBGUART_BASE + 0x048, 0xFFFFFFFF)
    assert (await machine.readl(DBGUART_BASE + 0x048)) == 0x00000007, (
        "UARTDBG DMACR must expose only RXDMAE, TXDMAE, and DMAONERR"
    )

    await machine.writel(DBGUART_BASE + 0x030, 0x00000381)
    # Clear IBRD/FBRD so byte_time=0 and LBE loopback is synchronous
    await machine.writel(DBGUART_BASE + 0x024, 0x00000000)
    await machine.writel(DBGUART_BASE + 0x028, 0x00000000)
    await machine.writel(DBGUART_BASE + 0x000, 0x0000005A)
    assert (await machine.readl(DBGUART_BASE + 0x000)) == 0x0000005A, (
        "UARTDBG LBE must feed normal-mode transmitted data back to the receive FIFO"
    )


@pytest.mark.asyncio
async def test_debug_uart_fifo_ifls_contract(machine):
    """Debug UART FIFO interrupts latch on threshold crossings, not static levels."""
    await machine.writel(DBGUART_BASE + 0x030, 0x00000381)
    await machine.writel(DBGUART_BASE + 0x024, 0)
    await machine.writel(DBGUART_BASE + 0x028, 0)
    await machine.writel(DBGUART_BASE + 0x02C, 0x10)
    # RX threshold one-quarter, TX threshold empty (one-byte crossing).
    await machine.writel(DBGUART_BASE + 0x034, 0x08)
    await machine.writel(DBGUART_BASE + 0x038, 0x30)
    assert await machine.readl(DBGUART_BASE + 0x040) == 0, (
        "Enabling an already empty transmitter must not manufacture a TX interrupt"
    )

    for byte in b"ABC":
        await machine.writel(DBGUART_BASE, byte)
    assert await machine.readl(DBGUART_BASE + 0x040) == 0x20, (
        "TX crosses the empty threshold; three RX entries remain below one-quarter"
    )
    await machine.writel(DBGUART_BASE, 0x44)
    assert await machine.readl(DBGUART_BASE + 0x040) == 0x30
    await machine.writel(DBGUART_BASE + 0x044, 0x30)
    assert await machine.readl(DBGUART_BASE + 0x03C) & 0x30 == 0, (
        "ICR must not immediately relatch an unchanged FIFO level"
    )
    assert await machine.readl(DBGUART_BASE) & 0xFF == 0x41
    assert await machine.readl(DBGUART_BASE + 0x040) == 0
    await machine.writel(DBGUART_BASE, 0x45)
    assert await machine.readl(DBGUART_BASE + 0x040) == 0x30, (
        "A fresh TX empty and RX upward threshold crossing must latch again"
    )
    for byte in b"BCDE":
        assert await machine.readl(DBGUART_BASE) & 0xFF == byte
    await machine.writel(DBGUART_BASE + 0x034, 0)
    await machine.writel(DBGUART_BASE + 0x044, 0x30)
    await machine.writel(DBGUART_BASE, 0x55)
    assert await machine.readl(DBGUART_BASE + 0x040) == 0x30
    assert await machine.readl(DBGUART_BASE) & 0xFF == 0x55


@pytest.mark.asyncio
async def test_debug_uart_serial_timing_contract(machine):
    """Debug UART serial timing contract"""
    # CR: UARTEN, TXE, RXE, LBE; LCR_H: FEN, WLEN=3 (8 bits)
    # IBRD=1, FBRD=0 => 24 MHz / (16 * 1) = 1.5 Mbit/s, byte ~6.7 us
    await machine.writel(DBGUART_BASE + 0x030, 0x00000381)
    await machine.writel(DBGUART_BASE + 0x02C, 0x00000070)
    await machine.writel(DBGUART_BASE + 0x024, 0x00000001)
    await machine.writel(DBGUART_BASE + 0x028, 0x00000000)
    await machine.writel(DBGUART_BASE + 0x034, 0x00000000)
    await machine.writel(DBGUART_BASE + 0x038, 0x00000030)

    assert ((await machine.readl(DBGUART_BASE + 0x018)) & (1 << 3)) == 0, (
        "UARTDBG FR.BUSY must be low when idle"
    )

    await machine.writel(DBGUART_BASE + 0x000, 0x00000055)
    assert ((await machine.readl(DBGUART_BASE + 0x018)) & (1 << 3)) != 0, (
        "UARTDBG FR.BUSY must be high after a DR write"
    )
    assert (await machine.readl(DBGUART_BASE + 0x000)) == 0, (
        "UARTDBG DR must be empty before the first byte-time"
    )

    await machine.clock_step(10000)
    assert ((await machine.readl(DBGUART_BASE + 0x040)) & 0x30) == 0x30, (
        "UARTDBG MIS must reflect TXRIS and RXRIS once transmission completes"
    )
    assert (await machine.readl(DBGUART_BASE + 0x000)) == 0x00000055, (
        "UARTDBG LBE data must be received after one byte-time"
    )
    assert ((await machine.readl(DBGUART_BASE + 0x018)) & (1 << 3)) == 0, (
        "UARTDBG FR.BUSY must be low after TX completes"
    )


@pytest.mark.asyncio
async def test_app_uart_dma_multififo_timed_loopback(machine):
    tx_desc, rx_desc, tx_buf, rx_buf = 0x2800, 0x2840, 0x2900, 0x2A00
    tx_next, tx_sema, tx_residue = APBX_BASE + 0x360, APBX_BASE + 0x390, APBX_BASE + 0x3B0
    rx_next, rx_sema, rx_residue = APBX_BASE + 0x2F0, APBX_BASE + 0x320, APBX_BASE + 0x340
    payload = bytes((0x31 + i * 5) & 255 for i in range(39))
    n = len(payload)
    common = (n << 16) | (1 << 12) | (1 << 7) | (1 << 6) | (1 << 3)
    await machine.writel(APBX_BASE + 8, 0xC0000000)
    await machine.writel(APPUART_BASE + 8, 0xC0000000)
    await machine.writel(APPUART_BASE + 0x30, 0x00032C70)
    await machine.writel(APPUART_BASE + 0x20, 0x03220381)
    for i, byte in enumerate(payload):
        await machine.writeb(tx_buf + i, byte)
    for i in range(n + 1):
        await machine.writeb(rx_buf + i, 0xCC)
    await write_descriptor(machine, rx_desc, 0, common | 1, rx_buf, (1 << 29) | n)
    await write_descriptor(machine, tx_desc, 0, common | 2, tx_buf, (1 << 28) | n)
    await machine.writel(rx_next, rx_desc)
    await machine.writel(rx_sema, 1)
    await machine.clock_step(100_000)
    assert await machine.readl(rx_sema) == 1 << 16
    assert await machine.readl(rx_residue) == (n << 16) | n
    assert await machine.readl(rx_buf) == 0xCCCCCCCC
    await machine.writel(tx_next, tx_desc)
    await machine.writel(tx_sema, 1)
    assert await machine.readl(tx_sema) == 1 << 16
    assert 0 < (await machine.readl(tx_residue)) & 0xFFFF < n
    await machine.clock_step(30_000)
    assert await machine.readl(rx_sema) == 1 << 16
    assert (await machine.readl(rx_residue)) & 0xFFFF < n
    await machine.clock_step(500_000)
    assert await machine.readl(tx_sema) == await machine.readl(rx_sema) == 0
    assert await machine.readl(tx_residue) == await machine.readl(rx_residue) == 0
    assert await machine.readl(APBX_BASE + 0x10) & 0xC0 == 0xC0
    actual = bytes([await machine.readb(rx_buf + i) for i in range(n)])
    assert actual == payload
    assert await machine.readb(rx_buf + n) == 0xCC


@pytest.mark.asyncio
@pytest.mark.parametrize("control", ["gate", "disable"])
async def test_app_uart_partial_character_pause_and_resume(machine, control):
    await machine.writel(APPUART_BASE + 8, 0xC0000000)
    await machine.writel(APPUART_BASE + 0x30, 0x00032C70)
    await machine.writel(APPUART_BASE + 0x20, 0x00000381)
    await machine.writeb(APPUART_BASE + 0x60, 0xA5)
    await machine.clock_step(1000)
    # The nominal character duration is floor(236e9 / 768e6) * 10 ns.
    if control == "gate":
        await machine.writel(APPUART_BASE + 4, 1 << 30)
    else:
        await machine.writel(APPUART_BASE + 0x28, 1 << 8)
    await machine.clock_step(100_000)
    assert await machine.readl(APPUART_BASE + 0x70) & (1 << 29)
    assert await machine.readl(APPUART_BASE + 0x70) & (1 << 24)
    if control == "gate":
        await machine.writel(APPUART_BASE + 8, 1 << 30)
    else:
        await machine.writel(APPUART_BASE + 0x24, 1 << 8)
    await machine.clock_step(2069)
    assert await machine.readl(APPUART_BASE + 0x70) & (1 << 24)
    await machine.clock_step(1)
    assert not (await machine.readl(APPUART_BASE + 0x70)) & (1 << 24)
    assert await machine.readb(APPUART_BASE + 0x60) == 0xA5
    assert not (await machine.readl(APPUART_BASE + 0x70)) & (1 << 29)
