import pytest
from framework.constants import CLKCTRL_BASE, ICOLL_BASE, PWM_BASE, TIMROT_BASE


@pytest.mark.asyncio
async def test_timrot_tick_and_update_contract(machine):
    """TIMROT tick and update contract"""
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)

    await machine.writel(TIMROT_BASE + 0x020, 0x000000CF)
    await machine.writel(TIMROT_BASE + 0x030, 10)
    await machine.clock_step(1_000)
    assert ((await machine.readl(TIMROT_BASE + 0x020)) & 0x8000) != 0, (
        "TIMROT SELECT=0xF must use undefined-select always-tick behavior"
    )

    await machine.writel(TIMROT_BASE + 0x028, 0x00008000)
    await machine.writel(TIMROT_BASE + 0x020, 0x0000004C)
    await machine.writel(TIMROT_BASE + 0x030, 1_000)
    await machine.clock_step(10_000)
    running_before_update = (await machine.readl(TIMROT_BASE + 0x030)) >> 16

    await machine.writel(TIMROT_BASE + 0x024, 0x00000080)
    await machine.clock_step(1_000)
    running_after_update = (await machine.readl(TIMROT_BASE + 0x030)) >> 16

    assert running_after_update < running_before_update, (
        f"TIMROT UPDATE alone must not reload running count: before={running_before_update}, after={running_after_update}"
    )


@pytest.mark.asyncio
async def test_timrot_external_edge_contract(machine):
    """TIMROT external edge contract"""
    pwm0_active = 0x00010000
    pwm0_period = 0x004B0003

    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)

    await machine.writel(TIMROT_BASE + 0x020, 0x00000081)
    await machine.writel(TIMROT_BASE + 0x030, 1)
    await machine.writel(TIMROT_BASE + 0x040, 0x00000181)
    await machine.writel(TIMROT_BASE + 0x050, 1)

    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, pwm0_active)
    await machine.writel(PWM_BASE + 0x020, pwm0_period)
    await machine.writel(PWM_BASE + 0x004, 0x00000001)

    assert ((await machine.readl(TIMROT_BASE + 0x020)) & 0x8000) != 0, (
        "TIMROT POLARITY=0 must decrement a PWM-selected timer on PWM rising edges"
    )
    assert ((await machine.readl(TIMROT_BASE + 0x040)) & 0x8000) == 0, (
        "TIMROT POLARITY=1 must not decrement a PWM-selected timer on PWM rising edges"
    )

    await machine.clock_step(1_400)
    assert ((await machine.readl(TIMROT_BASE + 0x040)) & 0x8000) != 0, (
        "TIMROT POLARITY=1 must decrement a PWM-selected timer on PWM falling edges"
    )


@pytest.mark.asyncio
async def test_timrot_duty_cycle_contract(machine):
    """TIMROT duty-cycle contract"""
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x080, 0x0002020C)
    assert await machine.readl(TIMROT_BASE + 0x080) == 0x0002020C, (
        "TIMROT Timer3 control must decode at its documented 0x80 offset"
    )

    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x030, 0x00010000)
    await machine.writel(PWM_BASE + 0x040, 0x000B0003)
    await machine.writel(PWM_BASE + 0x004, 0x00000002)

    await machine.clock_step(1_000)

    duty_ctrl = await machine.readl(TIMROT_BASE + 0x080)
    duty_count = await machine.readl(TIMROT_BASE + 0x090)

    assert (duty_ctrl & 0x00000400) != 0, (
        f"TIMROT Timer3 must set DUTY_VALID after sampling PWM1 high and low intervals: ctrl=0x{duty_ctrl:x}, count=0x{duty_count:x}"
    )
    assert (duty_count >> 16) != 0, (
        "TIMROT Timer3 duty mode must latch a nonzero low interval on PWM1 rising edge"
    )
    assert (duty_count & 0xFFFF) != 0, (
        "TIMROT Timer3 duty mode must latch a nonzero high interval on PWM1 falling edge"
    )

    await machine.writel(TIMROT_BASE + 0x080, 0x0002020C)
    assert ((await machine.readl(TIMROT_BASE + 0x080)) & 0x00000400) == 0, (
        "TIMROT Timer3 control writes must clear DUTY_VALID while duty mode remains enabled"
    )

    await machine.writel(TIMROT_BASE + 0x088, 0x00000200)
    assert ((await machine.readl(TIMROT_BASE + 0x080)) & 0x00000400) == 0, (
        "TIMROT Timer3 must clear DUTY_VALID when duty-cycle mode is disabled"
    )


@pytest.mark.asyncio
async def test_timrot_rotary_contract(machine):
    """TIMROT rotary contract"""
    pwm_active = 0x27100000
    pwm_period = 0x000B4E20

    await machine.writel(TIMROT_BASE + 0x000, 0x00000C32)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x030, pwm_active)
    await machine.writel(PWM_BASE + 0x040, pwm_period)
    await machine.writel(PWM_BASE + 0x050, pwm_active)
    await machine.writel(PWM_BASE + 0x060, pwm_period)

    await machine.writel(PWM_BASE + 0x004, 0x00000002)
    await machine.clock_step(208_000)
    await machine.writel(PWM_BASE + 0x004, 0x00000004)
    await machine.clock_step(5_000_000)

    absolute_count = await machine.readl(TIMROT_BASE + 0x010)
    assert (absolute_count >> 16) == 0, "TIMROT ROTCOUNT must keep its reserved upper half clear"
    assert (absolute_count & 0xFFFF) != 0, (
        "TIMROT rotary decoder must count legal PWM1/PWM2 quadrature transitions"
    )

    await machine.writel(TIMROT_BASE + 0x004, 0x00001000)
    relative_count = await machine.readl(TIMROT_BASE + 0x010)
    assert (relative_count & 0xFFFF) != 0, (
        "TIMROT relative ROTCOUNT read must report the accumulated signed count"
    )
    assert await machine.readl(TIMROT_BASE + 0x010) == 0, (
        "TIMROT relative ROTCOUNT read must clear the counter as a side effect"
    )


@pytest.mark.asyncio
async def test_timrot_rotary_invalid_transition_contract(machine):
    """TIMROT rotary invalid transition contract"""
    pwm_active = 0x27100000
    pwm_period = 0x000B4E20

    await machine.writel(TIMROT_BASE + 0x000, 0x00000C32)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x030, pwm_active)
    await machine.writel(PWM_BASE + 0x040, pwm_period)
    await machine.writel(PWM_BASE + 0x050, pwm_active)
    await machine.writel(PWM_BASE + 0x060, pwm_period)

    await machine.writel(PWM_BASE + 0x004, 0x00000006)
    await machine.clock_step(2_000_000)

    assert await machine.readl(TIMROT_BASE + 0x010) == 0, (
        "TIMROT rotary decoder must ignore invalid direct BA=00 to BA=11 transitions"
    )


@pytest.mark.asyncio
async def test_timrot_observation_does_not_restart_counter(machine):
    """TIMROT reads do not introduce a new clock phase or extend a deadline."""
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x020, 0x88)  # 32.768 kHz, UPDATE, one-shot
    await machine.writel(TIMROT_BASE + 0x030, 4)
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 4
    for step in range(1, 13):
        await machine.clock_step(10_000)
        assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 4 - (
            step * 10_000 * 32_768 // 1_000_000_000
        )
        assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(2070)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 0


@pytest.mark.asyncio
async def test_timrot_irq_mask_does_not_change_countdown(machine):
    """IRQ_EN controls delivery, not the countdown or the latched IRQ flag."""
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x020, 0x88)
    await machine.writel(TIMROT_BASE + 0x030, 4)
    await machine.clock_step(50_000)
    await machine.writel(TIMROT_BASE + 0x024, 0x4000)
    await machine.clock_step(10_000)
    await machine.writel(TIMROT_BASE + 0x028, 0x4000)
    await machine.clock_step(62_070)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    assert not (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 28)
    await machine.writel(TIMROT_BASE + 0x024, 0x4000)
    assert (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 28)
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 0
    await machine.writel(TIMROT_BASE + 0x028, 0x8000)
    assert not (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 28)
    await machine.clock_step(1_000_000)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000


@pytest.mark.asyncio
async def test_timrot_gate_pauses_count_and_phase(machine):
    """Clock gate freezes a countdown; ungating does not reload FIXED_COUNT."""
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x020, 0x88)
    await machine.writel(TIMROT_BASE + 0x030, 4)
    await machine.clock_step(50_000)
    await machine.writel(TIMROT_BASE + 0x004, 0x40000000)
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 3
    await machine.clock_step(500_000)
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 3
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.writel(TIMROT_BASE + 0x008, 0x40000000)
    await machine.clock_step(72_070)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.writel(TIMROT_BASE + 0x028, 0x8000)
    await machine.writel(TIMROT_BASE + 0x004, 0x40000000)
    await machine.writel(TIMROT_BASE + 0x008, 0x40000000)
    await machine.clock_step(1_000_000)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000


@pytest.mark.asyncio
@pytest.mark.parametrize(
    ("select", "prescale", "rate", "periods"),
    [
        (8, 0, 32768, 1024),
        (9, 1, 4096, 512),
        (10, 2, 1024, 128),
        (11, 3, 128, 16),
        (12, 0, 24_000_000, 2400),
        (12, 2, 6_000_000, 600),
    ],
)
async def test_timrot_fractional_periods_do_not_accumulate_rounding(
    machine, select, prescale, rate, periods
):
    """Repeated periods retain the exact nominal clock phase, not rounded intervals."""
    total = periods * 1_000_000_000 // rate
    assert total * rate == periods * 1_000_000_000
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x020, 0xC0 | (prescale << 4) | select)
    await machine.writel(TIMROT_BASE + 0x030, 1)
    await machine.clock_step(total - 1)
    await machine.writel(TIMROT_BASE + 0x028, 0x8000)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
