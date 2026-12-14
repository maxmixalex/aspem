import pytest
from framework.constants import CLKCTRL_BASE, LRADC_BASE, PINCTRL_BASE, PWM_BASE


@pytest.mark.asyncio
async def test_pwm_register_contract(machine):
    """PWM register contract"""
    assert await machine.readl(PWM_BASE + 0x000) == 0xFE000000, (
        "PWM CTRL reset must retain SFTRST, CLKGATE, and five present bits"
    )
    assert await machine.readl(PWM_BASE + 0x0B0) == 0x01010000, (
        "PWM VERSION must be v1.1 at the documented offset"
    )

    await machine.writel(PWM_BASE + 0x000, 0x0000003F)
    assert await machine.readl(PWM_BASE + 0x000) == 0x3E00003F, (
        "PWM CTRL must preserve present bits and only store documented writable bits"
    )
    await machine.writel(PWM_BASE + 0x008, 0x0000003F)
    assert await machine.readl(PWM_BASE + 0x000) == 0x3E000000, (
        "PWM CTRL_CLR must only clear documented channel enable bits"
    )
    await machine.writel(PWM_BASE + 0x000, 0x80000000)
    assert await machine.readl(PWM_BASE + 0x000) == 0xFE000000, (
        "PWM SFTRST must reset the block and automatically gate its clock"
    )

    for channel in range(5):
        active_offset = 0x010 + channel * 0x020
        period_offset = 0x020 + channel * 0x020
        active = (0x10203040 + channel) & 0xFFFFFFFF
        period = (0xFF234567 + channel) & 0xFFFFFFFF

        await machine.writel(PWM_BASE + active_offset, active)
        await machine.writel(PWM_BASE + period_offset, period)
        assert await machine.readl(PWM_BASE + active_offset) == active, (
            f"PWM ACTIVE{channel} must use its documented register offset"
        )
        assert await machine.readl(PWM_BASE + period_offset) == (period & 0x00FFFFFF), (
            f"PWM PERIOD{channel} must ignore reserved bits 31:24 at its documented register offset"
        )

        await machine.writel(PWM_BASE + active_offset + 0x004, 0x00000003)
        await machine.writel(PWM_BASE + active_offset + 0x008, 0x00000001)
        await machine.writel(PWM_BASE + active_offset + 0x00C, 0x00000006)
        assert await machine.readl(PWM_BASE + active_offset) == (
            ((active | 0x00000003) & ~0x00000001) ^ 0x00000006
        ), f"PWM ACTIVE{channel} SET/CLR/TOG aliases must update the documented register"

        await machine.writel(PWM_BASE + period_offset + 0x004, 0x00000003)
        await machine.writel(PWM_BASE + period_offset + 0x008, 0x00000001)
        await machine.writel(PWM_BASE + period_offset + 0x00C, 0x00000006)
        assert await machine.readl(PWM_BASE + period_offset) == (
            ((((period & 0x00FFFFFF) | 0x00000003) & ~0x00000001) ^ 0x00000006) & 0x00FFFFFF
        ), f"PWM PERIOD{channel} SET/CLR/TOG aliases must preserve reserved bits"

    assert await machine.readl(PWM_BASE + 0x100) == 0, (
        "PWM must not expose the obsolete synthetic PERIOD register map"
    )


@pytest.mark.asyncio
async def test_pwm_waveform_contract(machine):
    """PWM waveform contract"""
    pwm0_period = 0x004B0003

    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, 0x00010000)
    await machine.writel(PWM_BASE + 0x020, pwm0_period)
    await machine.writel(PWM_BASE + 0x004, 0x00000001)

    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) != 0, (
        "PWM0 active state must drive Bank 2 Pin 0 when muxed to PWM0 and enabled"
    )
    await machine.clock_step(1_400)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) == 0, (
        "PWM0 must enter its programmed inactive state after the ACTIVE.INACTIVE count"
    )

    await machine.writel(PWM_BASE + 0x010, 0x00000000)
    await machine.writel(PWM_BASE + 0x020, pwm0_period)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) == 0, (
        "PWM0 ACTIVE/PERIOD rewrite must not take effect in the middle of a period"
    )
    await machine.clock_step(700)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) == 0, (
        "PWM0 staged parameters must remain pending until the next period boundary"
    )
    await machine.clock_step(700)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) != 0, (
        "PWM0 staged ACTIVE/PERIOD parameters must commit at the next period boundary"
    )

    await machine.writel(PWM_BASE + 0x004, 0x40000000)
    await machine.clock_step(1_400)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) != 0, (
        "PWM CLKGATE must freeze the currently driven output state"
    )
    await machine.writel(PWM_BASE + 0x008, 0x40000000)
    await machine.clock_step(700)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) == 0, (
        "PWM must resume its preserved phase after CLKGATE is cleared"
    )

    await machine.writel(PWM_BASE + 0x004, 0x80000000)
    assert await machine.readl(PWM_BASE + 0x000) == 0xFE000000, (
        "PWM SFTRST must reset the block and automatically gate its clock"
    )
    assert await machine.readl(PWM_BASE + 0x010) == 0, "PWM SFTRST must clear staged ACTIVE state"


@pytest.mark.asyncio
async def test_pwm_matt_contract(machine):
    """PWM MATT contract"""
    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, 0xFFFFFFFF)
    await machine.writel(PWM_BASE + 0x020, 0x00800000)
    await machine.writel(PWM_BASE + 0x004, 0x00000001)

    initial = (await machine.readl(PINCTRL_BASE + 0x520)) & 0x1
    await machine.clock_step(22)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) != initial, (
        "PWM MATT must route the 24 MHz crystal independently of ACTIVE and PERIOD fields"
    )
    await machine.clock_step(22)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x1) == initial, (
        "PWM MATT must return to the prior state after a 24 MHz clock period"
    )


@pytest.mark.asyncio
async def test_pwm2_analog_enable_contract(machine):
    """PWM2 analog enable contract"""
    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x050, 0xFFFFFFFF)
    await machine.writel(PWM_BASE + 0x060, 0x000F0003)
    await machine.writel(PWM_BASE + 0x004, 0x00000024)

    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x4) == 0, (
        "PWM2 analog path must disable PWM2 while LRADC BL_ENABLE is clear"
    )
    await machine.writel(LRADC_BASE + 0x024, 0x00400000)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x4) != 0, (
        "PWM2 analog path must enable PWM2 when LRADC BL_ENABLE is set"
    )
    await machine.writel(LRADC_BASE + 0x028, 0x00400000)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x4) == 0, (
        "clearing LRADC BL_ENABLE must disable PWM2 through the analog path"
    )
    await machine.writel(PWM_BASE + 0x008, 0x00000020)
    assert ((await machine.readl(PINCTRL_BASE + 0x520)) & 0x4) != 0, (
        "clearing PWM2_ANA_CTRL_ENABLE must restore ordinary PWM2 behavior"
    )


async def configure_pwm0(machine, active, period):
    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, active)
    await machine.writel(PWM_BASE + 0x020, period)


async def pwm0_level(machine):
    return (await machine.readl(PINCTRL_BASE + 0x520)) & 1


@pytest.mark.asyncio
async def test_pwm_active_start_and_inactive_end(machine):
    """The two compare fields define a window, not simply a duty count."""
    await configure_pwm0(machine, (4 << 16) | 2, 0x000B0007)
    await machine.writel(PWM_BASE + 0x004, 1)
    assert await pwm0_level(machine) == 0
    await machine.clock_step(83)
    assert await pwm0_level(machine) == 0
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(124)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 0


@pytest.mark.asyncio
async def test_pwm_programming_disabled_and_write_order(machine):
    """PERIOD commits both registers; ACTIVE alone does not change output."""
    await configure_pwm0(machine, 0, 0x000A0003)
    await machine.writel(PWM_BASE + 0x010, 0x00030000)
    await machine.writel(PWM_BASE + 0x020, 0x000B0003)
    await machine.writel(PWM_BASE + 0x010, 0x00000003)
    await machine.writel(PWM_BASE + 0x004, 1)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1_000)
    assert await pwm0_level(machine) == 1


@pytest.mark.asyncio
async def test_pwm_divider_latches_at_period_boundary(machine):
    """A new divider belongs to the next period, not the current one."""
    await configure_pwm0(machine, 0x00010000, 0x000B0003)
    await machine.writel(PWM_BASE + 0x004, 1)
    await machine.clock_step(42)
    assert await pwm0_level(machine) == 1
    await machine.writel(PWM_BASE + 0x020, 0x004B0003)  # /16
    await machine.clock_step(42)
    assert await pwm0_level(machine) == 0
    await machine.clock_step(82)
    assert await pwm0_level(machine) == 0
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1_332)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 0


@pytest.mark.asyncio
async def test_pwm_full_16bit_period_latches(machine):
    await configure_pwm0(machine, 0, 0x000AFFFF)
    await machine.writel(PWM_BASE + 0x004, 1)
    await machine.writel(PWM_BASE + 0x020, 0x000F0003)
    await machine.clock_step(2_730_666)
    assert await pwm0_level(machine) == 0
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 1


@pytest.mark.asyncio
async def test_pwm_div1024_exact_xtal_ratio(machine):
    """24 MHz / 1024 is 23437.5 Hz, not 23437 Hz."""
    await configure_pwm0(machine, 0x00010000, 0x007B0003)
    await machine.writel(PWM_BASE + 0x004, 1)
    # Three divided ticks are exactly 128000 ns; four-tick waveform.
    await machine.clock_step(511_999)
    assert await pwm0_level(machine) == 0
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 1


@pytest.mark.asyncio
async def test_pwm_xtal_gate_preserves_phase(machine):
    await configure_pwm0(machine, 0x00010000, 0x004B0003)
    await machine.writel(PWM_BASE + 0x004, 1)
    await machine.clock_step(500)
    assert await pwm0_level(machine) == 1
    await machine.writel(CLKCTRL_BASE + 0x054, 1 << 29)
    await machine.clock_step(10_000)
    assert await pwm0_level(machine) == 1
    # Module gate must remain effective even after the trunk is ungated.
    await machine.writel(PWM_BASE + 0x004, 1 << 30)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.clock_step(10_000)
    assert await pwm0_level(machine) == 1
    await machine.writel(PWM_BASE + 0x008, 1 << 30)
    await machine.clock_step(833)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 0


@pytest.mark.asyncio
async def test_pwm_matt_switches_back_to_divided_clock(machine):
    await configure_pwm0(machine, 0, 0x00800000)
    await machine.writel(PWM_BASE + 0x004, 1)
    await machine.clock_step(21)
    assert await pwm0_level(machine) == 1
    await machine.writel(PWM_BASE + 0x020, 0x004B0003)
    await machine.clock_step(21)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(666)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 0


@pytest.mark.asyncio
@pytest.mark.parametrize("cdiv,divisor", enumerate((1, 2, 4, 8, 16, 64, 256, 1024)))
async def test_pwm_all_clock_dividers(machine, cdiv, divisor):
    """Observe both edges of the four-tick period on every documented divider."""
    await configure_pwm0(machine, 0x00010000, (cdiv << 20) | 0x000B0003)
    await machine.writel(PWM_BASE + 0x004, 1)
    previous = 0
    for count, level in ((2, 0), (4, 1), (6, 0), (8, 1)):
        edge = (count * divisor * 1_000_000_000 + 24_000_000 - 1) // 24_000_000
        await machine.clock_step(edge - previous - 1)
        assert await pwm0_level(machine) == 1 - level
        await machine.clock_step(1)
        assert await pwm0_level(machine) == level
        previous = edge


@pytest.mark.asyncio
async def test_pwm_requires_ungated_xtal_at_start(machine):
    assert (await machine.readl(CLKCTRL_BASE + 0x050)) & (1 << 29)
    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, 0x00010000)
    await machine.writel(PWM_BASE + 0x020, 0x004B0003)
    await machine.writel(PWM_BASE + 0x004, 1)
    await machine.clock_step(100_000)
    assert await pwm0_level(machine) == 0
    await machine.writel(CLKCTRL_BASE + 0x05C, 1 << 29)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1_333)
    assert await pwm0_level(machine) == 1
    await machine.clock_step(1)
    assert await pwm0_level(machine) == 0


@pytest.mark.asyncio
async def test_pwm_analog_enable_keeps_counter_running(machine):
    """The analog LRADC enable controls output rather than the divided clock."""
    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x050, 0x00000000)
    await machine.writel(PWM_BASE + 0x060, 0x002B0003)
    await machine.writel(PWM_BASE + 0x004, 0x24)
    await machine.clock_step(200)
    await machine.writel(LRADC_BASE + 0x024, 0x00400000)
    assert not (await machine.readl(PINCTRL_BASE + 0x520)) & 4
    await machine.clock_step(467)
    assert (await machine.readl(PINCTRL_BASE + 0x520)) & 4


@pytest.mark.asyncio
async def test_pwm_synchronized_nonoverlap(machine):
    """Two simultaneously enabled channels have distinct, nonoverlapping windows."""
    await machine.writel(PINCTRL_BASE + 0x140, 0)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, 0x00020001)
    await machine.writel(PWM_BASE + 0x020, 0x002B0007)
    await machine.writel(PWM_BASE + 0x030, 0x00050004)
    await machine.writel(PWM_BASE + 0x040, 0x002B0007)
    await machine.writel(PWM_BASE + 0x004, 3)
    previous = 0
    for tick, expected in enumerate((0, 1, 1, 0, 2, 2, 0, 0, 0, 1, 1)):
        at = (tick * 1_000_000_000 * 4 + 24_000_000 - 1) // 24_000_000
        await machine.clock_step(at - previous)
        assert (await machine.readl(PINCTRL_BASE + 0x520)) & 3 == expected
        previous = at
