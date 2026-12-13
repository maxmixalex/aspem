/*
 * STMP3770 Timers and Rotary Decoder (TIMROT)
 *
 * Based on STMP3770 Reference Manual Chapter 18
 *
 * Features:
 * - Four 16-bit down-counters with reload/oneshot modes
 * - Programmable clock source and prescaler
 * - Interrupt generation on count-to-zero
 * - Rotary decoder registers (minimal stub)
 * - SET/CLR/TOG register variants
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/timer/stmp3770_timer.h"
#include "migration/vmstate.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/stmp3770_profile.h"

/* Register offsets */
#define REG_ROTCTRL         0x000
#define REG_ROTCOUNT        0x010
#define REG_TIMCTRL(n)      (0x020 + ((n) * 0x20))
#define REG_TIMCOUNT(n)     (0x030 + ((n) * 0x20))
#define REG_VERSION         0x0A0

/* SET/CLR/TOG sub-offsets */
#define SCT_SET             0x4
#define SCT_CLR             0x8
#define SCT_TOG             0xC

/* ROTCTRL bits */
#define ROTCTRL_SFTRST              (1U << 31)
#define ROTCTRL_CLKGATE             (1U << 30)
#define ROTCTRL_ROTARY_PRESENT      (1U << 29)
#define ROTCTRL_TIM3_PRESENT        (1U << 28)
#define ROTCTRL_TIM2_PRESENT        (1U << 27)
#define ROTCTRL_TIM1_PRESENT        (1U << 26)
#define ROTCTRL_TIM0_PRESENT        (1U << 25)
#define ROTCTRL_PRESENT_MASK        (0x1FU << 25)
#define ROTCTRL_STATE_SHIFT         22
#define ROTCTRL_STATE_MASK          0x7
#define ROTCTRL_RELATIVE            (1U << 12)
#define ROTCTRL_OVERSAMPLE_SHIFT    10
#define ROTCTRL_OVERSAMPLE_MASK     0x3
#define ROTCTRL_POLARITY_B          (1U << 9)
#define ROTCTRL_POLARITY_A          (1U << 8)
#define ROTCTRL_DIVIDER_SHIFT       16
#define ROTCTRL_DIVIDER_MASK        0x3F
#define ROTCTRL_SELECT_B_SHIFT      4
#define ROTCTRL_SELECT_B_MASK       0x7
#define ROTCTRL_SELECT_A_SHIFT      0
#define ROTCTRL_SELECT_A_MASK       0x7
#define ROTCTRL_WRITABLE_MASK       (ROTCTRL_SFTRST | ROTCTRL_CLKGATE | \
                                     ROTCTRL_RELATIVE | \
                                     (ROTCTRL_OVERSAMPLE_MASK << ROTCTRL_OVERSAMPLE_SHIFT) | \
                                     ROTCTRL_POLARITY_B | ROTCTRL_POLARITY_A | \
                                     (ROTCTRL_DIVIDER_MASK << ROTCTRL_DIVIDER_SHIFT) | \
                                     (ROTCTRL_SELECT_B_MASK << ROTCTRL_SELECT_B_SHIFT) | \
                                     (ROTCTRL_SELECT_A_MASK << ROTCTRL_SELECT_A_SHIFT))

/* TIMCTRL bits */
#define TIMCTRL_IRQ             (1U << 15)
#define TIMCTRL_IRQ_EN          (1U << 14)
#define TIMCTRL_POLARITY        (1U << 8)
#define TIMCTRL_UPDATE          (1U << 7)
#define TIMCTRL_RELOAD          (1U << 6)
#define TIMCTRL_PRESCALE_SHIFT  4
#define TIMCTRL_PRESCALE_MASK   0x3
#define TIMCTRL_SELECT_SHIFT    0
#define TIMCTRL_SELECT_MASK     0xF

/* Timer3 extra bits */
#define TIMCTRL3_TEST_SIGNAL_SHIFT  16
#define TIMCTRL3_TEST_SIGNAL_MASK   0xF
#define TIMCTRL3_DUTY_VALID         (1U << 10)
#define TIMCTRL3_DUTY_CYCLE         (1U << 9)

/* Clock sources */
#define TIMCLK_NEVER        0
#define TIMCLK_PWM0         1
#define TIMCLK_PWM1         2
#define TIMCLK_PWM2         3
#define TIMCLK_PWM3         4
#define TIMCLK_PWM4         5
#define TIMCLK_ROTARYA      6
#define TIMCLK_ROTARYB      7
#define TIMCLK_32KHZ        8
#define TIMCLK_8KHZ         9
#define TIMCLK_4KHZ         10
#define TIMCLK_1KHZ         11
#define TIMCLK_TICK_ALWAYS  12

/* APBX clock frequency used for TICK_ALWAYS / PWM sources */
#define STMP3770_TIMROT_APB_FREQ    24000000
#define STMP3770_TIMROT_ROTARY_FREQ 32768

static void stmp3770_timer_reset(DeviceState *dev);
static int stmp3770_timer_post_load(void *opaque, int version_id);
static void stmp3770_timer_rearm_rotary(STMP3770TimerState *s,
                                        bool reset_sampling);
static void stmp3770_timer_external_edge(STMP3770TimerState *s,
                                         unsigned int select,
                                         bool old_level, bool new_level);

static bool stmp3770_timer_is_duty_cycle(const STMP3770TimerChannel *t,
                                         int idx)
{
    return idx == 3 && (t->timctrl & TIMCTRL3_DUTY_CYCLE);
}

static void stmp3770_timer_reset_duty_cycle(STMP3770TimerState *s)
{
    s->timer[3].timctrl &= ~TIMCTRL3_DUTY_VALID;
    s->duty_running_count = 0;
    s->duty_low_count = 0;
    s->duty_high_count = 0;
    s->duty_have_high = false;
    s->test_signal_seen = false;
}

static bool stmp3770_timer_rotary_input(const STMP3770TimerState *s,
                                        unsigned int select, bool polarity)
{
    bool level = false;

    if (select >= TIMCLK_PWM0 && select <= TIMCLK_PWM4) {
        level = s->pwm_input[select - TIMCLK_PWM0];
    }
    return level ^ polarity;
}

static unsigned int stmp3770_timer_rotary_samples_required(
    const STMP3770TimerState *s)
{
    unsigned int oversample = (s->rotctrl >> ROTCTRL_OVERSAMPLE_SHIFT) &
                              ROTCTRL_OVERSAMPLE_MASK;

    return 1U << (3 - oversample);
}

static bool stmp3770_timer_rotary_uses_pwm(const STMP3770TimerState *s)
{
    unsigned int select_a = (s->rotctrl >> ROTCTRL_SELECT_A_SHIFT) &
                            ROTCTRL_SELECT_A_MASK;
    unsigned int select_b = (s->rotctrl >> ROTCTRL_SELECT_B_SHIFT) &
                            ROTCTRL_SELECT_B_MASK;

    return (select_a >= TIMCLK_PWM0 && select_a <= TIMCLK_PWM4) ||
           (select_b >= TIMCLK_PWM0 && select_b <= TIMCLK_PWM4);
}

static bool stmp3770_timer_rotary_debounce(bool input, uint8_t *stable,
                                           uint8_t *candidate,
                                           uint8_t *samples,
                                           unsigned int required)
{
    if (input == *stable) {
        *candidate = input;
        *samples = 0;
        return false;
    }
    if (input != *candidate) {
        *candidate = input;
        *samples = 1;
    } else {
        (*samples)++;
    }
    if (*samples < required) {
        return false;
    }

    *stable = input;
    *samples = 0;
    return true;
}

static void stmp3770_timer_rotary_transition(STMP3770TimerState *s,
                                             uint8_t input)
{
    uint8_t state = s->rotary_state;

    if (input == state) {
        return;
    }
    if (s->rotary_error) {
        if (input == 0) {
            s->rotary_error = false;
        }
        s->rotary_state = input;
        return;
    }
    if ((state ^ input) != 1 && (state ^ input) != 2) {
        s->rotary_state = input;
        s->rotary_error = true;
        return;
    }

    s->rotary_state = input;
    if (input != 0) {
        return;
    }
    if (state == 1) {
        s->rotcount = (s->rotcount - 1) & 0xFFFF;
    } else if (state == 2) {
        s->rotcount = (s->rotcount + 1) & 0xFFFF;
    }
}

static void stmp3770_timer_rotary_tick(void *opaque)
{
    STMP3770TimerState *s = opaque;
    unsigned int select_a = (s->rotctrl >> ROTCTRL_SELECT_A_SHIFT) &
                            ROTCTRL_SELECT_A_MASK;
    unsigned int select_b = (s->rotctrl >> ROTCTRL_SELECT_B_SHIFT) &
                            ROTCTRL_SELECT_B_MASK;
    unsigned int required = stmp3770_timer_rotary_samples_required(s);
    bool input_a;
    bool input_b;
    bool old_a;
    bool old_b;
    int64_t t0 = EMU_PROF_TIME_START();

    if (s->rotctrl & (ROTCTRL_SFTRST | ROTCTRL_CLKGATE)) {
        goto out;
    }

    input_a = stmp3770_timer_rotary_input(
        s, select_a, s->rotctrl & ROTCTRL_POLARITY_A);
    input_b = stmp3770_timer_rotary_input(
        s, select_b, s->rotctrl & ROTCTRL_POLARITY_B);

    if (!s->rotary_initialized) {
        s->rotary_stable_a = input_a;
        s->rotary_stable_b = input_b;
        s->rotary_candidate_a = input_a;
        s->rotary_candidate_b = input_b;
        s->rotary_state = (input_b << 1) | input_a;
        s->rotary_initialized = true;
        goto out;
    }

    old_a = s->rotary_stable_a;
    old_b = s->rotary_stable_b;
    bool changed_a = stmp3770_timer_rotary_debounce(
        input_a, &s->rotary_stable_a, &s->rotary_candidate_a,
        &s->rotary_samples_a, required);
    bool changed_b = stmp3770_timer_rotary_debounce(
        input_b, &s->rotary_stable_b, &s->rotary_candidate_b,
        &s->rotary_samples_b, required);

    if (changed_a) {
        stmp3770_timer_external_edge(s, TIMCLK_ROTARYA,
                                     old_a, s->rotary_stable_a);
    }
    if (changed_b) {
        stmp3770_timer_external_edge(s, TIMCLK_ROTARYB,
                                     old_b, s->rotary_stable_b);
    }
    if (changed_a || changed_b) {
        stmp3770_timer_rotary_transition(s,
                                         (s->rotary_stable_b << 1) |
                                         s->rotary_stable_a);
    }

out:
    EMU_PROF_INC(EMU_PROF_TIMROT_ROTARY);
    EMU_PROF_TIME_END(EMU_PROF_TIMROT_ROTARY, t0);
}

static void stmp3770_timer_rearm_rotary(STMP3770TimerState *s,
                                        bool reset_sampling)
{
    ptimer_transaction_begin(s->rotary_tick);
    ptimer_stop(s->rotary_tick);
    if ((s->rotctrl & (ROTCTRL_SFTRST | ROTCTRL_CLKGATE)) ||
        !stmp3770_timer_rotary_uses_pwm(s)) {
        ptimer_transaction_commit(s->rotary_tick);
        return;
    }
    if (reset_sampling) {
        s->rotary_initialized = false;
        s->rotary_error = false;
        s->rotary_samples_a = 0;
        s->rotary_samples_b = 0;
    }
    ptimer_set_freq(s->rotary_tick, STMP3770_TIMROT_ROTARY_FREQ);
    ptimer_set_limit(s->rotary_tick, 1, 1);
    ptimer_run(s->rotary_tick, 0);
    ptimer_transaction_commit(s->rotary_tick);
}

static inline int timctrl_idx_from_base(hwaddr base)
{
    int idx;

    for (idx = 0; idx < STMP3770_NUM_TIMERS; idx++) {
        if (base == REG_TIMCTRL(idx)) {
            return idx;
        }
    }
    return -1;
}

static inline int timcount_idx_from_base(hwaddr base)
{
    int idx;

    for (idx = 0; idx < STMP3770_NUM_TIMERS; idx++) {
        if (base == REG_TIMCOUNT(idx)) {
            return idx;
        }
    }
    return -1;
}

static bool stmp3770_timer_external_source(const STMP3770TimerChannel *t)
{
    unsigned int select = (t->timctrl >> TIMCTRL_SELECT_SHIFT) &
                          TIMCTRL_SELECT_MASK;

    return select >= TIMCLK_PWM0 && select <= TIMCLK_ROTARYB;
}

static uint32_t stmp3770_timer_get_freq(STMP3770TimerState *s, int idx)
{
    STMP3770TimerChannel *t = &s->timer[idx];
    int select;
    int prescale;
    uint32_t f;

    if (s->rotctrl & (ROTCTRL_SFTRST | ROTCTRL_CLKGATE)) {
        return 0;
    }

    select = (t->timctrl >> TIMCTRL_SELECT_SHIFT) & TIMCTRL_SELECT_MASK;
    prescale = 1 << ((t->timctrl >> TIMCTRL_PRESCALE_SHIFT) & TIMCTRL_PRESCALE_MASK);

    switch (select) {
    case TIMCLK_NEVER:
        return 0;
    case TIMCLK_PWM0:
    case TIMCLK_PWM1:
    case TIMCLK_PWM2:
    case TIMCLK_PWM3:
    case TIMCLK_PWM4:
    case TIMCLK_ROTARYA:
    case TIMCLK_ROTARYB:
        /* External inputs advance the counter from their edge detectors. */
        return 0;
    case TIMCLK_32KHZ:
        f = 32768;
        break;
    case TIMCLK_8KHZ:
        f = 8192;
        break;
    case TIMCLK_4KHZ:
        f = 4096;
        break;
    case TIMCLK_1KHZ:
        f = 1024;
        break;
    case TIMCLK_TICK_ALWAYS:
        f = STMP3770_TIMROT_APB_FREQ;
        break;
    default:
        /* Undefined SELECT encodings have the same always-tick behavior. */
        f = STMP3770_TIMROT_APB_FREQ;
        break;
    }

    return f / prescale;
}

static void stmp3770_timer_update_irq(STMP3770TimerState *s, int idx)
{
    STMP3770TimerChannel *t = &s->timer[idx];
    int level = (t->timctrl & (TIMCTRL_IRQ | TIMCTRL_IRQ_EN)) ==
                (TIMCTRL_IRQ | TIMCTRL_IRQ_EN);
    qemu_set_irq(s->irq[idx], level);
}

static void stmp3770_timer_decrement_external(STMP3770TimerState *s, int idx)
{
    STMP3770TimerChannel *t = &s->timer[idx];
    uint32_t count;

    if (!t->running || stmp3770_timer_is_duty_cycle(t, idx)) {
        return;
    }

    ptimer_transaction_begin(t->ptimer);
    count = ptimer_get_count(t->ptimer);
    if (count == 0) {
        ptimer_transaction_commit(t->ptimer);
        return;
    }

    count--;
    ptimer_set_count(t->ptimer, count);
    if (count == 0) {
        t->timctrl |= TIMCTRL_IRQ;
        if (t->timctrl & TIMCTRL_RELOAD) {
            ptimer_set_count(t->ptimer, t->fixed_count);
        } else {
            t->running = false;
        }
    }
    ptimer_transaction_commit(t->ptimer);
    stmp3770_timer_update_irq(s, idx);
}

static void stmp3770_timer_external_edge(STMP3770TimerState *s,
                                         unsigned int select,
                                         bool old_level, bool new_level)
{
    int idx;

    if (old_level == new_level ||
        s->rotctrl & (ROTCTRL_SFTRST | ROTCTRL_CLKGATE)) {
        return;
    }

    for (idx = 0; idx < STMP3770_NUM_TIMERS; idx++) {
        STMP3770TimerChannel *t = &s->timer[idx];
        unsigned int timer_select =
            (t->timctrl >> TIMCTRL_SELECT_SHIFT) & TIMCTRL_SELECT_MASK;
        bool falling = old_level && !new_level;
        bool polarity = (t->timctrl & TIMCTRL_POLARITY) != 0;

        if (timer_select == select && falling == polarity) {
            stmp3770_timer_decrement_external(s, idx);
        }
    }
}

static void stmp3770_timer_configure(STMP3770TimerState *s, int idx,
                                     bool reload_count)
{
    STMP3770TimerChannel *t = &s->timer[idx];
    uint32_t freq = stmp3770_timer_get_freq(s, idx);
    uint32_t limit = t->fixed_count;
    bool periodic = (t->timctrl & TIMCTRL_RELOAD) != 0;
    bool external = stmp3770_timer_external_source(t);

    ptimer_transaction_begin(t->ptimer);

    if (!freq && !external) {
        ptimer_stop(t->ptimer);
        t->running = false;
        ptimer_transaction_commit(t->ptimer);
        stmp3770_timer_update_irq(s, idx);
        return;
    }

    if (stmp3770_timer_is_duty_cycle(t, idx)) {
        unsigned int test_signal =
            (t->timctrl >> TIMCTRL3_TEST_SIGNAL_SHIFT) &
            TIMCTRL3_TEST_SIGNAL_MASK;

        if (test_signal >= TIMCLK_PWM0 && test_signal <= TIMCLK_PWM4) {
            s->test_signal_level =
                s->pwm_input[test_signal - TIMCLK_PWM0];
            s->test_signal_seen = true;
        }
        ptimer_set_freq(t->ptimer, freq);
        ptimer_set_limit(t->ptimer, 1, 1);
        ptimer_run(t->ptimer, 0);
        t->running = true;
        ptimer_transaction_commit(t->ptimer);
        return;
    }

    /* ptimer_set_freq samples the old running count. Do it before an
     * UPDATE reload, otherwise it silently overwrites the new count. */
    uint64_t current_count = ptimer_get_count(t->ptimer);
    if (!external) {
        ptimer_set_freq(t->ptimer, freq);
    }

    if (reload_count || !t->running) {
        /* Load the running counter from the fixed count */
        ptimer_set_limit(t->ptimer, limit, 1);
    } else {
        /* Preserve the current count while changing limit or frequency */
        ptimer_set_limit(t->ptimer, limit, 0);
        ptimer_set_count(t->ptimer, current_count);
    }

    if (external) {
        ptimer_stop(t->ptimer);
        t->running = limit != 0;
        ptimer_transaction_commit(t->ptimer);
        stmp3770_timer_update_irq(s, idx);
        return;
    }

    /*
     * Do not start the timer if limit is zero - hardware would have
     * nothing to count down from. Wait for software to write a non-zero
     * fixed count value before starting.
     */
    if (limit == 0) {
        ptimer_stop(t->ptimer);
        t->running = false;
    } else if (periodic) {
        ptimer_run(t->ptimer, 0);  /* periodic mode */
        t->running = true;
    } else {
        ptimer_run(t->ptimer, 1);  /* oneshot mode */
        t->running = true;
    }

    ptimer_transaction_commit(t->ptimer);
    stmp3770_timer_update_irq(s, idx);
}

static void stmp3770_timer_tick(void *opaque)
{
    STMP3770TimerCBInfo *info = opaque;
    STMP3770TimerState *s = info->s;
    int idx = info->idx;
    STMP3770TimerChannel *t = &s->timer[idx];
    int64_t t0 = EMU_PROF_TIME_START();

    if (stmp3770_timer_is_duty_cycle(t, idx)) {
        s->duty_running_count++;
        goto out;
    }

    t->timctrl |= TIMCTRL_IRQ;
    /* For oneshot mode the ptimer stops automatically */
    t->running = (t->timctrl & TIMCTRL_RELOAD) != 0;
    stmp3770_timer_update_irq(s, idx);

out:
    EMU_PROF_INC(EMU_PROF_TIMROT_TICK);
    EMU_PROF_TIME_END(EMU_PROF_TIMROT_TICK, t0);
}

static void stmp3770_timer_apply_write(uint32_t *reg, uint32_t mask,
                                       uint32_t value, int sct)
{
    switch (sct) {
    case SCT_SET:
        *reg |= (value & mask);
        break;
    case SCT_CLR:
        *reg &= ~(value & mask);
        break;
    case SCT_TOG:
        *reg ^= (value & mask);
        break;
    default:
        *reg = (value & mask) | (*reg & ~mask);
        break;
    }
}

static uint64_t stmp3770_timer_read(void *opaque, hwaddr offset, unsigned size)
{
    STMP3770TimerState *s = STMP3770_TIMER(opaque);
    hwaddr base = offset & ~0xF;
    int idx;

    idx = timcount_idx_from_base(base);
    if (size != 4 && !((size == 1 || size == 2) && !(offset & 0xC) &&
                      idx >= 0 && idx < STMP3770_NUM_TIMERS)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-timer: unsupported read size %u at "
                      HWADDR_FMT_plx "\n", size, offset);
        return 0;
    }

    switch (base) {
    case REG_ROTCTRL:
        return (s->rotctrl & ~(ROTCTRL_STATE_MASK << ROTCTRL_STATE_SHIFT)) |
               ROTCTRL_PRESENT_MASK |
               ((uint32_t)s->rotary_state << ROTCTRL_STATE_SHIFT);

    case REG_ROTCOUNT:
        {
            uint32_t count = s->rotcount & 0xFFFF;

            if (s->rotctrl & ROTCTRL_RELATIVE) {
                s->rotcount = 0;
            }
            return count;
        }

    case REG_VERSION:
        return s->version;

    default:
        break;
    }

    /* Check TIMCOUNT first (0x030, 0x050, ...) before TIMCTRL to avoid overlap */
    idx = timcount_idx_from_base(base);
    if (idx >= 0 && idx < STMP3770_NUM_TIMERS) {
        STMP3770TimerChannel *t = &s->timer[idx];
        uint32_t value;
        uint32_t mask = size == 4 ? UINT32_MAX : (1U << (size * 8)) - 1;

        if (stmp3770_timer_is_duty_cycle(t, idx)) {
            value = ((uint32_t)s->duty_low_count << 16) |
                    s->duty_high_count;
        } else {
            uint32_t running;

            ptimer_transaction_begin(t->ptimer);
            running = (uint32_t)ptimer_get_count(t->ptimer);
            ptimer_transaction_commit(t->ptimer);
            value = ((running & 0xFFFF) << 16) | (t->fixed_count & 0xFFFF);
        }

        return (value >> ((offset & 3) * 8)) & mask;
    }

    idx = timctrl_idx_from_base(base);
    if (idx >= 0 && idx < STMP3770_NUM_TIMERS) {
        return s->timer[idx].timctrl;
    }

    qemu_log_mask(LOG_GUEST_ERROR,
                  "stmp3770-timer: read from unimplemented offset "
                  HWADDR_FMT_plx "\n", offset);
    return 0;
}

static void stmp3770_timer_write_rotctrl(STMP3770TimerState *s,
                                         int sct, uint32_t value)
{
    uint32_t old = s->rotctrl;

    stmp3770_timer_apply_write(
        &s->rotctrl, ROTCTRL_WRITABLE_MASK, value, sct);

    /*
     * STMP3770 SFTRST protocol: when software writes SFTRST=1, hardware
     * resets the module and automatically sets CLKGATE=1. Software polls
     * CLKGATE until it reads 1, then clears both SFTRST and CLKGATE.
     *
     * Emulation: trigger reset when SFTRST transitions 0->1, then force
     * CLKGATE=1 so firmware sees the expected state.
     */
    if (!(old & ROTCTRL_SFTRST) && (s->rotctrl & ROTCTRL_SFTRST)) {
        stmp3770_timer_reset(DEVICE(s));
        /* After reset, ROTCTRL = SFTRST|CLKGATE|PRESENT. Preserve the
         * SFTRST bit that firmware just wrote, so next read sees both set. */
        s->rotctrl |= ROTCTRL_SFTRST;
    }

    if ((old ^ s->rotctrl) & ROTCTRL_CLKGATE) {
        int i;
        for (i = 0; i < STMP3770_NUM_TIMERS; i++) {
            stmp3770_timer_configure(s, i, false);
        }
    }
    if ((old ^ s->rotctrl) & (ROTCTRL_CLKGATE | ROTCTRL_SELECT_A_MASK |
                               (ROTCTRL_SELECT_B_MASK <<
                                ROTCTRL_SELECT_B_SHIFT) |
                               ROTCTRL_POLARITY_A | ROTCTRL_POLARITY_B |
                               (ROTCTRL_OVERSAMPLE_MASK <<
                                ROTCTRL_OVERSAMPLE_SHIFT) |
                               (ROTCTRL_DIVIDER_MASK <<
                                ROTCTRL_DIVIDER_SHIFT))) {
        stmp3770_timer_rearm_rotary(s, true);
    }
}

static void stmp3770_timer_write_timctrl(STMP3770TimerState *s, int idx,
                                         int sct, uint32_t value)
{
    STMP3770TimerChannel *t = &s->timer[idx];
    uint32_t writable_mask;
    uint32_t old = t->timctrl;

    if (idx == 3) {
        writable_mask = TIMCTRL_IRQ | TIMCTRL_IRQ_EN |
                        TIMCTRL_POLARITY | TIMCTRL_UPDATE | TIMCTRL_RELOAD |
                        (TIMCTRL_PRESCALE_MASK << TIMCTRL_PRESCALE_SHIFT) |
                        (TIMCTRL_SELECT_MASK << TIMCTRL_SELECT_SHIFT) |
                        TIMCTRL3_DUTY_CYCLE |
                        (TIMCTRL3_TEST_SIGNAL_MASK << TIMCTRL3_TEST_SIGNAL_SHIFT);
    } else {
        writable_mask = TIMCTRL_IRQ | TIMCTRL_IRQ_EN |
                        TIMCTRL_POLARITY | TIMCTRL_UPDATE | TIMCTRL_RELOAD |
                        (TIMCTRL_PRESCALE_MASK << TIMCTRL_PRESCALE_SHIFT) |
                        (TIMCTRL_SELECT_MASK << TIMCTRL_SELECT_SHIFT);
    }

    stmp3770_timer_apply_write(&t->timctrl, writable_mask, value, sct);

    if ((old ^ t->timctrl) & (TIMCTRL_SELECT_MASK |
                               (TIMCTRL_PRESCALE_MASK << TIMCTRL_PRESCALE_SHIFT) |
                               TIMCTRL_RELOAD | TIMCTRL_IRQ_EN |
                               TIMCTRL3_DUTY_CYCLE |
                               (TIMCTRL3_TEST_SIGNAL_MASK <<
                                TIMCTRL3_TEST_SIGNAL_SHIFT))) {
        if (idx == 3) {
            stmp3770_timer_reset_duty_cycle(s);
        }
        stmp3770_timer_configure(s, idx,
                                 stmp3770_timer_is_duty_cycle(t, idx));
    } else if (idx == 3) {
        t->timctrl &= ~TIMCTRL3_DUTY_VALID;
        s->duty_have_high = false;
    }

    stmp3770_timer_update_irq(s, idx);
}

static void stmp3770_timer_write_timcount(STMP3770TimerState *s, int idx,
                                          uint32_t value)
{
    STMP3770TimerChannel *t = &s->timer[idx];

    /* Only the lower 16 bits (FIXED_COUNT) are writable */
    t->fixed_count = value & 0xFFFF;

    if (t->timctrl & TIMCTRL_UPDATE) {
        stmp3770_timer_configure(s, idx, true);
    } else if (t->timctrl & TIMCTRL_RELOAD) {
        stmp3770_timer_configure(s, idx, false);
    }
}

static void stmp3770_timer_write(void *opaque, hwaddr offset,
                                 uint64_t value, unsigned size)
{
    STMP3770TimerState *s = STMP3770_TIMER(opaque);
    hwaddr base = offset & ~0xF;
    int sct = offset & 0xF;
    int idx;

    idx = timcount_idx_from_base(base);
    if ((size == 1 || size == 2) && !(offset & 0xC) &&
        idx >= 0 && idx < STMP3770_NUM_TIMERS) {
        STMP3770TimerChannel *t = &s->timer[idx];
        unsigned shift = (offset & 3) * 8;
        uint32_t mask = (((1U << (size * 8)) - 1) << shift) & 0xFFFF;

        /* FIXED_COUNT is the low halfword. RUNNING_COUNT is read-only;
         * stores wholly in its lanes must not reload a running timer. */
        if (mask) {
            uint32_t next = (t->fixed_count & ~mask) |
                            (((uint32_t)value << shift) & mask);
            stmp3770_timer_write_timcount(s, idx, next);
        }
        return;
    }

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-timer: unsupported write size %u at "
                      HWADDR_FMT_plx "\n", size, offset);
        return;
    }

    if (base == REG_ROTCTRL) {
        stmp3770_timer_write_rotctrl(s, sct, (uint32_t)value);
        return;
    }

    if (base == REG_ROTCOUNT) {
        /* ROTCOUNT is read-only */
        return;
    }

    /* Check TIMCOUNT first (0x030, 0x050, ...) before TIMCTRL to avoid overlap */
    idx = timcount_idx_from_base(base);
    if (idx >= 0 && idx < STMP3770_NUM_TIMERS) {
        stmp3770_timer_write_timcount(s, idx, (uint32_t)value);
        return;
    }

    idx = timctrl_idx_from_base(base);
    if (idx >= 0 && idx < STMP3770_NUM_TIMERS) {
        stmp3770_timer_write_timctrl(s, idx, sct, (uint32_t)value);
        return;
    }

    if (base == REG_VERSION) {
        /* Version register is read-only */
        return;
    }

    qemu_log_mask(LOG_GUEST_ERROR,
                  "stmp3770-timer: write to unimplemented offset "
                  HWADDR_FMT_plx "\n", offset);
}

static const MemoryRegionOps stmp3770_timer_ops = {
    .read = stmp3770_timer_read,
    .write = stmp3770_timer_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void stmp3770_timer_reset(DeviceState *dev)
{
    STMP3770TimerState *s = STMP3770_TIMER(dev);
    int i;

    s->rotctrl = ROTCTRL_SFTRST | ROTCTRL_CLKGATE | ROTCTRL_PRESENT_MASK;
    s->rotcount = 0;
    s->rotary_state = 0;
    s->rotary_stable_a = 0;
    s->rotary_stable_b = 0;
    s->rotary_candidate_a = 0;
    s->rotary_candidate_b = 0;
    s->rotary_samples_a = 0;
    s->rotary_samples_b = 0;
    s->rotary_initialized = false;
    s->rotary_error = false;
    ptimer_transaction_begin(s->rotary_tick);
    ptimer_stop(s->rotary_tick);
    ptimer_set_limit(s->rotary_tick, 1, 1);
    ptimer_transaction_commit(s->rotary_tick);

    for (i = 0; i < STMP3770_NUM_TIMERS; i++) {
        STMP3770TimerChannel *t = &s->timer[i];

        ptimer_transaction_begin(t->ptimer);
        ptimer_stop(t->ptimer);
        ptimer_set_limit(t->ptimer, 0, 1);
        ptimer_transaction_commit(t->ptimer);

        t->timctrl = 0;
        t->fixed_count = 0;
        t->running = false;
        stmp3770_timer_update_irq(s, i);
    }
    memset(s->pwm_input, 0, sizeof(s->pwm_input));
    s->duty_running_count = 0;
    s->duty_low_count = 0;
    s->duty_high_count = 0;
    s->duty_have_high = false;
    s->test_signal_level = false;
    s->test_signal_seen = false;
}

static void stmp3770_timer_init(Object *obj)
{
    STMP3770TimerState *s = STMP3770_TIMER(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    int i;

    memory_region_init_io(
        &s->iomem, obj, &stmp3770_timer_ops, s,
        TYPE_STMP3770_TIMER, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    s->rotary_tick = ptimer_init(stmp3770_timer_rotary_tick, s,
                                 PTIMER_POLICY_NO_COUNTER_ROUND_DOWN |
                                 PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT);

    for (i = 0; i < STMP3770_NUM_TIMERS; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
        s->cb_info[i].s = s;
        s->cb_info[i].idx = i;
        /* Use policy matching STMP3770 hardware:
         * - Counter represents actual value (not value-1)
         * - Trigger only when decrementing to 0
         * - Wrap after one period at 0 in periodic mode
         */
        s->timer[i].ptimer = ptimer_init(stmp3770_timer_tick,
                                         &s->cb_info[i],
                                         PTIMER_POLICY_NO_COUNTER_ROUND_DOWN |
                                         PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT |
                                         PTIMER_POLICY_WRAP_AFTER_ONE_PERIOD);
    }

    s->version = 0x01010000; /* TIMROT Block v1.1 */
}

static const VMStateDescription vmstate_stmp3770_timer_channel = {
    .name = "stmp3770-timer-channel",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(timctrl, STMP3770TimerChannel),
        VMSTATE_UINT32(fixed_count, STMP3770TimerChannel),
        VMSTATE_PTIMER(ptimer, STMP3770TimerChannel),
        VMSTATE_BOOL(running, STMP3770TimerChannel),
        VMSTATE_END_OF_LIST()
    }
};

static bool stmp3770_timer_rotary_needed(void *opaque)
{
    return true;
}

static const VMStateDescription vmstate_stmp3770_timer_rotary = {
    .name = "stmp3770-timer/rotary",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = stmp3770_timer_rotary_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_PTIMER(rotary_tick, STMP3770TimerState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_stmp3770_timer = {
    .name = TYPE_STMP3770_TIMER,
    .version_id = 3,
    .minimum_version_id = 1,
    .post_load = stmp3770_timer_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(rotctrl, STMP3770TimerState),
        VMSTATE_UINT32(rotcount, STMP3770TimerState),
        VMSTATE_UINT8_ARRAY_V(pwm_input, STMP3770TimerState,
                              STMP3770_TIMER_NUM_PWM_INPUTS, 2),
        VMSTATE_UINT16_V(duty_running_count, STMP3770TimerState, 2),
        VMSTATE_UINT16_V(duty_low_count, STMP3770TimerState, 2),
        VMSTATE_UINT16_V(duty_high_count, STMP3770TimerState, 2),
        VMSTATE_BOOL_V(duty_have_high, STMP3770TimerState, 2),
        VMSTATE_BOOL_V(test_signal_level, STMP3770TimerState, 2),
        VMSTATE_BOOL_V(test_signal_seen, STMP3770TimerState, 2),
        VMSTATE_UINT8_V(rotary_state, STMP3770TimerState, 3),
        VMSTATE_UINT8_V(rotary_stable_a, STMP3770TimerState, 3),
        VMSTATE_UINT8_V(rotary_stable_b, STMP3770TimerState, 3),
        VMSTATE_UINT8_V(rotary_candidate_a, STMP3770TimerState, 3),
        VMSTATE_UINT8_V(rotary_candidate_b, STMP3770TimerState, 3),
        VMSTATE_UINT8_V(rotary_samples_a, STMP3770TimerState, 3),
        VMSTATE_UINT8_V(rotary_samples_b, STMP3770TimerState, 3),
        VMSTATE_BOOL_V(rotary_initialized, STMP3770TimerState, 3),
        VMSTATE_BOOL_V(rotary_error, STMP3770TimerState, 3),
        VMSTATE_UINT32(version, STMP3770TimerState),
        VMSTATE_STRUCT_ARRAY(timer, STMP3770TimerState, STMP3770_NUM_TIMERS,
                             0, vmstate_stmp3770_timer_channel,
                             STMP3770TimerChannel),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_stmp3770_timer_rotary,
        NULL
    }
};

static int stmp3770_timer_post_load(void *opaque, int version_id)
{
    STMP3770TimerState *s = STMP3770_TIMER(opaque);

    if (version_id < 2) {
        memset(s->pwm_input, 0, sizeof(s->pwm_input));
        s->duty_running_count = 0;
        s->duty_low_count = 0;
        s->duty_high_count = 0;
        s->duty_have_high = false;
        s->test_signal_level = false;
        s->test_signal_seen = false;
    }
    if (version_id < 3) {
        s->rotary_state = 0;
        s->rotary_stable_a = 0;
        s->rotary_stable_b = 0;
        s->rotary_candidate_a = 0;
        s->rotary_candidate_b = 0;
        s->rotary_samples_a = 0;
        s->rotary_samples_b = 0;
        s->rotary_initialized = false;
        s->rotary_error = false;
        stmp3770_timer_rearm_rotary(s, true);
    }
    return 0;
}

void stmp3770_timer_set_pwm_input(STMP3770TimerState *s,
                                  unsigned int channel, bool level)
{
    STMP3770TimerChannel *t = &s->timer[3];
    unsigned int test_signal;
    uint16_t count;
    bool old_level;

    if (channel >= STMP3770_TIMER_NUM_PWM_INPUTS) {
        return;
    }

    old_level = s->pwm_input[channel];
    s->pwm_input[channel] = level;
    stmp3770_timer_external_edge(s, TIMCLK_PWM0 + channel,
                                 old_level, level);

    if (s->rotctrl & (ROTCTRL_SFTRST | ROTCTRL_CLKGATE) ||
        !stmp3770_timer_is_duty_cycle(t, 3)) {
        return;
    }

    test_signal = (t->timctrl >> TIMCTRL3_TEST_SIGNAL_SHIFT) &
                  TIMCTRL3_TEST_SIGNAL_MASK;
    if (test_signal != TIMCLK_PWM0 + channel) {
        return;
    }

    if (!s->test_signal_seen) {
        s->test_signal_level = level;
        s->test_signal_seen = true;
        return;
    }
    if (s->test_signal_level == level) {
        return;
    }

    s->test_signal_level = level;
    count = s->duty_running_count;
    s->duty_running_count = 0;
    if (level) {
        s->duty_low_count = count;
        if (s->duty_have_high) {
            t->timctrl |= TIMCTRL3_DUTY_VALID;
        }
    } else {
        s->duty_high_count = count;
        s->duty_have_high = true;
    }
}

static void stmp3770_timer_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, stmp3770_timer_reset);
    dc->vmsd = &vmstate_stmp3770_timer;
}

static const TypeInfo stmp3770_timer_type_info = {
    .name          = TYPE_STMP3770_TIMER,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(STMP3770TimerState),
    .instance_init = stmp3770_timer_init,
    .class_init    = stmp3770_timer_class_init,
};

static void stmp3770_timer_register_types(void)
{
    type_register_static(&stmp3770_timer_type_info);
}

type_init(stmp3770_timer_register_types)
