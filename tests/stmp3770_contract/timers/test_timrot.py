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
    await machine.writel(TIMROT_BASE + 0x020, 0x88)  # 32 kHz, UPDATE, one-shot
    await machine.writel(TIMROT_BASE + 0x030, 4)
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 4
    for step in range(1, 13):
        await machine.clock_step(10_000)
        assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 4 - (
            step * 10_000 * 32_000 // 1_000_000_000
        )
        assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(4_999)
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
    await machine.clock_step(64_999)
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
    await machine.clock_step(74_999)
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
        (8, 0, 32_000, 1024),
        (9, 1, 4_000, 512),
        (10, 2, 1_000, 128),
        (11, 3, 125, 16),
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


@pytest.mark.asyncio
@pytest.mark.parametrize(("select", "rate"), [(8, 32_000), (9, 8_000), (10, 4_000), (11, 1_000)])
async def test_timrot_xtal_source_gate(machine, select, rate):
    """CLKCTRL.TIMROT_CLK32K_GATE pauses derived low-speed sources only."""
    ctrl = TIMROT_BASE + 0x020
    count = TIMROT_BASE + 0x030
    gate = 1 << 26
    await machine.writel(CLKCTRL_BASE + 0x054, gate)
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(ctrl, 0x4080 | select)
    await machine.writel(count, 4)
    await machine.clock_step(8_000_000)
    assert (await machine.readl(count)) >> 16 == 4
    assert not (await machine.readl(ctrl)) & 0x8000
    await machine.writel(CLKCTRL_BASE + 0x058, gate)
    period = 1_000_000_000 // rate
    await machine.clock_step(period + period // 2)
    assert (await machine.readl(count)) >> 16 == 3
    await machine.writel(CLKCTRL_BASE + 0x05C, gate)
    await machine.writel(TIMROT_BASE + 0x004, 1 << 30)
    await machine.clock_step(1_000_000)
    await machine.writel(CLKCTRL_BASE + 0x05C, gate)
    await machine.clock_step(1_000_000)
    assert (await machine.readl(count)) >> 16 == 3
    await machine.writel(TIMROT_BASE + 0x008, 1 << 30)
    await machine.clock_step(3 * period - period // 2 - 1)
    assert not (await machine.readl(ctrl)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(ctrl)) & 0x8000
    assert (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 28)
    # Gating does not acknowledge a pending interrupt or restart an expired one-shot.
    await machine.writel(CLKCTRL_BASE + 0x054, gate)
    assert (await machine.readl(ICOLL_BASE + 0x040)) & (1 << 28)
    await machine.writel(ctrl + 8, 0x8000)
    await machine.writel(CLKCTRL_BASE + 0x058, gate)
    await machine.clock_step(4 * period)
    assert not (await machine.readl(ctrl)) & 0x8000


@pytest.mark.asyncio
async def test_timrot_xtal_gate_leaves_other_sources_running(machine):
    await machine.writel(CLKCTRL_BASE + 0x054, 1 << 26)
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x020, 0x88)
    await machine.writel(TIMROT_BASE + 0x030, 4)
    await machine.writel(TIMROT_BASE + 0x040, 0x8C)
    await machine.writel(TIMROT_BASE + 0x050, 24)
    await machine.clock_step(1_000)
    assert (await machine.readl(TIMROT_BASE + 0x040)) & 0x8000
    await machine.clock_step(500_000)
    assert (await machine.readl(TIMROT_BASE + 0x030)) >> 16 == 4
    # PWM input edges are independent of the TIMROT 32-kHz clock.
    await machine.writel(TIMROT_BASE + 0x060, 0x81)
    await machine.writel(TIMROT_BASE + 0x070, 1)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, 0x00010000)
    await machine.writel(PWM_BASE + 0x020, 0x004B0003)
    await machine.writel(PWM_BASE + 0x004, 1)
    assert (await machine.readl(TIMROT_BASE + 0x060)) & 0x8000


@pytest.mark.asyncio
async def test_timrot_rotary_divider_and_gate_phase(machine):
    """A four-tick rotary sample interval retains its phase through nested gates."""
    await machine.writel(TIMROT_BASE + 0x000, (3 << 16) | (3 << 10) | 1)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 29)
    await machine.writel(PWM_BASE + 0x008, 0xC0000000)
    await machine.writel(PWM_BASE + 0x010, 0x00030000)
    await machine.writel(PWM_BASE + 0x020, 0x004B0003)
    await machine.clock_step(125_000)  # First sample: input low.
    await machine.clock_step(50_000)
    await machine.writel(CLKCTRL_BASE + 0x054, 1 << 26)
    await machine.writel(PWM_BASE + 0x004, 1)  # Drive input high while sampler is stopped.
    await machine.clock_step(500_000)
    assert ((await machine.readl(TIMROT_BASE)) >> 22) & 7 == 0
    await machine.writel(TIMROT_BASE + 0x004, 1 << 30)
    await machine.writel(CLKCTRL_BASE + 0x058, 1 << 26)
    await machine.clock_step(500_000)
    assert ((await machine.readl(TIMROT_BASE)) >> 22) & 7 == 0
    await machine.writel(TIMROT_BASE + 0x008, 1 << 30)
    await machine.clock_step(74_999)
    assert ((await machine.readl(TIMROT_BASE)) >> 22) & 7 == 0
    await machine.clock_step(1)
    assert ((await machine.readl(TIMROT_BASE)) >> 22) & 7 == 1


@pytest.mark.asyncio
@pytest.mark.parametrize(
    ("select", "prescale", "divisor", "ticks"),
    [
        (12, 0, 4, 60),
        (13, 1, 3, 17),
        (14, 2, 7, 39),
        (15, 3, 1023, 2),
    ],
)
async def test_timrot_apbx_divider(machine, select, prescale, divisor, ticks):
    """Always-tick sources follow XBUS, including reserved select encodings."""
    ctrl = TIMROT_BASE + 0x020
    await machine.writel(CLKCTRL_BASE + 0x040, divisor)
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(ctrl, 0x80 | (prescale << 4) | select)
    await machine.writel(TIMROT_BASE + 0x030, ticks)
    delay = (ticks * divisor * (1 << prescale) * 1_000_000_000 + 23_999_999) // 24_000_000
    await machine.clock_step(delay - 1)
    assert not (await machine.readl(ctrl)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(ctrl)) & 0x8000


@pytest.mark.asyncio
async def test_timrot_apbx_nonintegral_rate(machine):
    """24 MHz / 7 must not become a rounded integer-Hz timer rate."""
    ctrl = TIMROT_BASE + 0x020
    await machine.writel(CLKCTRL_BASE + 0x040, 7)
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(ctrl, 0xCC)
    await machine.writel(TIMROT_BASE + 0x030, 1)
    await machine.clock_step(6_999_999)
    await machine.writel(ctrl + 8, 0x8000)
    assert not (await machine.readl(ctrl)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(ctrl)) & 0x8000


@pytest.mark.asyncio
@pytest.mark.parametrize("gated", [False, True])
async def test_timrot_apbx_retune_preserves_phase(machine, gated):
    """Live or gated XBUS changes preserve counter phase, not elapsed wall time."""
    ctrl = TIMROT_BASE + 0x020
    count = TIMROT_BASE + 0x030
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(ctrl, 0x8C)
    await machine.writel(count, 4)
    await machine.clock_step(50)
    assert (await machine.readl(count)) >> 16 == 3
    if gated:
        await machine.writel(TIMROT_BASE + 0x004, 0x40000000)
    # SET changes the reset divisor 1 to 5, then TOG changes 5 to 4.
    await machine.writel(CLKCTRL_BASE + 0x044, 4)
    await machine.writel(CLKCTRL_BASE + 0x04C, 1)
    if gated:
        await machine.clock_step(1_000_000)
        assert (await machine.readl(count)) >> 16 == 3
        await machine.writel(TIMROT_BASE + 0x008, 0x40000000)
    await machine.clock_step(466)
    assert not (await machine.readl(ctrl)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(ctrl)) & 0x8000
    await machine.writel(ctrl + 8, 0x8000)
    await machine.writel(CLKCTRL_BASE + 0x040, 1)
    await machine.clock_step(10_000)
    assert not (await machine.readl(ctrl)) & 0x8000


@pytest.mark.asyncio
async def test_timrot_apbx_divider_leaves_32k_source_running(machine):
    await machine.writel(TIMROT_BASE + 0x008, 0xC0000000)
    await machine.writel(TIMROT_BASE + 0x020, 0x88)
    await machine.writel(TIMROT_BASE + 0x030, 4)
    await machine.clock_step(50_000)
    await machine.writel(CLKCTRL_BASE + 0x040, 1023)
    await machine.clock_step(74_999)
    assert not (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
    await machine.clock_step(1)
    assert (await machine.readl(TIMROT_BASE + 0x020)) & 0x8000
