/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "aspem_platform.h"
/*
 * STMP3770 Real-Time Clock (RTC)
 *
 * Based on STMP3770 Reference Manual Chapter 19
 *
 * Features:
 * - 32-bit seconds and milliseconds counters
 * - Alarm match interrupt
 * - 1 ms periodic interrupt
 * - Watchdog timer (guest reset when it expires)
 * - Persistent registers
 * - SET/CLR/TOG register variants
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "hw/rtc/stmp3770_rtc.h"

/* Register offsets */
#define REG_CTRL 0x000
#define REG_STAT 0x010
#define REG_MILLISECONDS 0x020
#define REG_SECONDS 0x030
#define REG_ALARM 0x040
#define REG_WATCHDOG 0x050
#define REG_PERSISTENT0 0x060
#define REG_PERSISTENT1 0x070
#define REG_PERSISTENT2 0x080
#define REG_PERSISTENT3 0x090
#define REG_PERSISTENT4 0x0A0
#define REG_PERSISTENT5 0x0B0
#define REG_DEBUG 0x0C0
#define REG_VERSION 0x0D0

/* SET/CLR/TOG sub-offsets */
#define SCT_SET 0x4
#define SCT_CLR 0x8
#define SCT_TOG 0xC

/* CTRL bits */
#define CTRL_SFTRST (1U << 31)
#define CTRL_CLKGATE (1U << 30)
#define CTRL_SUPPRESS_COPY2ANALOG (1U << 6)
#define CTRL_FORCE_UPDATE (1U << 5)
#define CTRL_WATCHDOGEN (1U << 4)
#define CTRL_ONEMSEC_IRQ (1U << 3)
#define CTRL_ALARM_IRQ (1U << 2)
#define CTRL_ONEMSEC_IRQ_EN (1U << 1)
#define CTRL_ALARM_IRQ_EN (1U << 0)
#define CTRL_WRITABLE_MASK                                                                         \
    (CTRL_SFTRST | CTRL_CLKGATE | CTRL_SUPPRESS_COPY2ANALOG | CTRL_FORCE_UPDATE |                  \
     CTRL_WATCHDOGEN | CTRL_ONEMSEC_IRQ | CTRL_ALARM_IRQ | CTRL_ONEMSEC_IRQ_EN |                   \
     CTRL_ALARM_IRQ_EN)

#define DEBUG_WATCHDOG_RESET (1U << 0)
#define DEBUG_WATCHDOG_RESET_MASK (1U << 1)

/* STAT bits */
#define STAT_RTC_PRESENT (1U << 31)
#define STAT_ALARM_PRESENT (1U << 30)
#define STAT_WATCHDOG_PRESENT (1U << 29)
#define STAT_STALE_REGS_SHIFT 16
#define STAT_STALE_REGS_MASK 0xFF
#define STAT_NEW_REGS_SHIFT 8
#define STAT_NEW_REGS_MASK 0xFF

#define RTC_COPY_REG_COUNT 8
#define RTC_COPY_INTERVAL_NS 375000

/* PERSISTENT0 bits */
#define PERSISTENT0_AUTO_RESTART (1U << 17)
#define PERSISTENT0_ALARM_WAKE (1U << 7)
#define PERSISTENT0_XTAL32_FREQ (1U << 6)
#define PERSISTENT0_XTAL32KHZ_PWRUP (1U << 5)
#define PERSISTENT0_XTAL24MHZ_PWRUP (1U << 4)
#define PERSISTENT0_LCK_SECS (1U << 3)
#define PERSISTENT0_ALARM_EN (1U << 2)
#define PERSISTENT0_ALARM_WAKE_EN (1U << 1)
#define PERSISTENT0_CLOCKSOURCE (1U << 0)
#define PERSISTENT0_WRITABLE_MASK 0xFFFFFFFFU
/* STMP3770 v1.04, section 19.8.8, Table 850: GENERAL is 32-bit RW. */
#define PERSISTENT1_WRITABLE_MASK 0xFFFFFFFFU
#define PERSISTENT0_MSEC_RES_SHIFT 8
#define PERSISTENT0_MSEC_RES_MASK 0x1F

static uint8_t stmp3770_rtc_msec_resolution(const STMP3770RTCState* s) {
    uint32_t resolution =
        (s->persistent[0] >> PERSISTENT0_MSEC_RES_SHIFT) & PERSISTENT0_MSEC_RES_MASK;

    switch (resolution) {
    case 1:
    case 2:
    case 4:
    case 8:
    case 16:
        return resolution;
    default:
        return 1;
    }
}

static inline bool stmp3770_rtc_enabled(STMP3770RTCState* s) {
    return (s->ctrl & (CTRL_SFTRST | CTRL_CLKGATE)) == 0;
}

static uint32_t* stmp3770_rtc_shadow_reg(STMP3770RTCState* s, unsigned reg) {
    if (reg < STMP3770_RTC_NUM_PERSISTENT) {
        return &s->persistent[reg];
    }
    if (reg == 6) {
        return &s->alarm;
    }

    g_assert(reg == 7);
    return &s->seconds;
}

static uint32_t* stmp3770_rtc_analog_reg(STMP3770RTCState* s, unsigned reg) {
    if (reg < STMP3770_RTC_NUM_PERSISTENT) {
        return &s->analog_persistent[reg];
    }
    if (reg == 6) {
        return &s->analog_alarm;
    }

    g_assert(reg == 7);
    return &s->analog_seconds;
}

static void stmp3770_rtc_check_alarm(STMP3770RTCState* s);

/* RM 19.2 / Fig. 92: the seconds divider uses the selected analog
 * oscillator, whereas the digital millisecond pulse uses XTAL24 / 24000.
 * Each correctly selected nominal seconds source divides to 1 Hz.
 * Model oscillator enable, not unmeasured crystal startup/board fuses. */
static void stmp3770_rtc_update_seconds_clock(STMP3770RTCState* s) {
    uint32_t p = s->analog_persistent[0];
    bool running = (p & PERSISTENT0_CLOCKSOURCE)
                       ? (p & PERSISTENT0_XTAL32KHZ_PWRUP) != 0
                       : !s->power_off || (p & PERSISTENT0_XTAL24MHZ_PWRUP) != 0;
    ptimer_set_freq(s->seconds_tick, running ? 1 : 0);
}
static void stmp3770_rtc_reset(DeviceState* dev);

/* A transfer already in progress keeps its register and its deadline when
 * other shadow writes arrive (RM 19.3). Each subsequent transfer is selected
 * from the pending register bitmap. */
static void stmp3770_rtc_rearm_copy_timer(STMP3770RTCState* s) {
    if (native_timer_deadline(s->copy_timer) >= 0)
        return;
    uint32_t pending = s->copy_to_shadow | s->copy_to_analog;
    if (!pending)
        return;
    s->copy_reg = ctz32(pending);
    s->copy_shadow = (s->copy_to_shadow & (1U << s->copy_reg)) != 0;
    timer_mod(s->copy_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + RTC_COPY_INTERVAL_NS);
}

static void stmp3770_rtc_queue_shadow_refresh(STMP3770RTCState* s) {
    s->stat |= STAT_STALE_REGS_MASK << STAT_STALE_REGS_SHIFT;
    s->copy_to_shadow = STAT_STALE_REGS_MASK;
    stmp3770_rtc_rearm_copy_timer(s);
}

static void stmp3770_rtc_queue_shadow_write(STMP3770RTCState* s, unsigned reg) {
    uint32_t bit = 1U << reg;

    s->stat |= bit << STAT_NEW_REGS_SHIFT;
    if (!(s->ctrl & CTRL_SUPPRESS_COPY2ANALOG)) {
        s->copy_to_analog |= bit;
        stmp3770_rtc_rearm_copy_timer(s);
    }
}

static void stmp3770_rtc_copy_step(void* opaque) {
    STMP3770RTCState* s = STMP3770_RTC(opaque);
    unsigned reg = s->copy_reg;
    uint32_t bit = 1U << reg;
    if (s->copy_shadow) {
        *stmp3770_rtc_shadow_reg(s, reg) = *stmp3770_rtc_analog_reg(s, reg);
        s->copy_to_shadow &= ~bit;
        s->copy_to_analog &= ~bit;
        s->stat &= ~(bit << STAT_STALE_REGS_SHIFT);
        s->stat &= ~(bit << STAT_NEW_REGS_SHIFT);
    } else {
        *stmp3770_rtc_analog_reg(s, reg) = *stmp3770_rtc_shadow_reg(s, reg);
        s->copy_to_analog &= ~bit;
        s->stat &= ~(bit << STAT_NEW_REGS_SHIFT);
        if (reg == 0)
            stmp3770_rtc_update_seconds_clock(s);
        if (reg == 0 || reg >= 6)
            stmp3770_rtc_check_alarm(s);
    }

    stmp3770_rtc_rearm_copy_timer(s);
}

static void stmp3770_rtc_update_irq(STMP3770RTCState* s) {
    bool alarm = (s->ctrl & CTRL_ALARM_IRQ) && (s->ctrl & CTRL_ALARM_IRQ_EN);
    bool msec = (s->ctrl & CTRL_ONEMSEC_IRQ) && (s->ctrl & CTRL_ONEMSEC_IRQ_EN);

    qemu_set_irq(s->alarm_irq, alarm && stmp3770_rtc_enabled(s));
    qemu_set_irq(s->onemsec_irq, msec && stmp3770_rtc_enabled(s));
}

/* Only the analog RTC domain remains active during functional power off. */
void stmp3770_rtc_power_off(STMP3770RTCState* s) {
    s->power_off = true;
    s->off_msec = 0;
    s->ctrl |= CTRL_CLKGATE;
    stmp3770_rtc_update_seconds_clock(s);
    qemu_set_irq(s->alarm_irq, 0);
    qemu_set_irq(s->onemsec_irq, 0);
}

static void stmp3770_rtc_check_alarm(STMP3770RTCState* s) {
    bool match =
        (s->analog_persistent[0] & PERSISTENT0_ALARM_EN) && s->analog_seconds == s->analog_alarm;
    bool event = match && !s->alarm_match;
    s->alarm_match = match;
    if (!event)
        return;
    if (s->power_off) {
        if ((s->analog_persistent[0] & PERSISTENT0_ALARM_WAKE_EN) && native_request_poweron())
            s->analog_persistent[0] |= PERSISTENT0_ALARM_WAKE;
    } else if (stmp3770_rtc_enabled(s)) {
        s->ctrl |= CTRL_ALARM_IRQ;
        stmp3770_rtc_update_irq(s);
    }
}

static void stmp3770_rtc_seconds_tick(void* opaque) {
    STMP3770RTCState* s = STMP3770_RTC(opaque);
    s->analog_seconds++;
    if (stmp3770_rtc_enabled(s) && !(s->stat & (1U << (STAT_STALE_REGS_SHIFT + 7))))
        s->seconds++;
    stmp3770_rtc_check_alarm(s);
}

static void stmp3770_rtc_tick(void* opaque) {
    STMP3770RTCState* s = STMP3770_RTC(opaque);

    /* AUTO_RESTART is a functional 180 ms analog delay. */
    if (s->power_off && s->off_msec < 180 && ++s->off_msec == 180 &&
        (s->analog_persistent[0] & PERSISTENT0_AUTO_RESTART))
        native_request_poweron();
    if (!stmp3770_rtc_enabled(s)) {
        return;
    }
    if (++s->msec_resolution_phase >= stmp3770_rtc_msec_resolution(s)) {
        s->msec_resolution_phase = 0;
        s->milliseconds++;
    }

    if (!(s->ctrl & CTRL_ONEMSEC_IRQ)) {
        s->ctrl |= CTRL_ONEMSEC_IRQ;
        stmp3770_rtc_update_irq(s);
    }

    if ((s->ctrl & CTRL_WATCHDOGEN) && s->watchdog != 0) {
        s->watchdog--;
        if (s->watchdog == 0) {
            s->debug |= DEBUG_WATCHDOG_RESET;
            if (!(s->debug & DEBUG_WATCHDOG_RESET_MASK)) {
                qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
            }
        }
    }
}

static uint64_t rtc_read_subword(uint32_t value, hwaddr offset, unsigned size) {
    unsigned shift = (offset & 3) * 8;
    uint32_t mask = (size >= 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);

    return (value >> shift) & mask;
}

static void stmp3770_rtc_apply_write(uint32_t* reg, uint32_t mask, uint32_t value, int sct,
                                     hwaddr offset, unsigned size) {
    unsigned shift = (offset & 3) * 8;
    uint32_t smask = (size >= 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);
    uint32_t full_mask = smask << shift;
    uint32_t cur = (*reg >> shift) & smask;

    value &= mask;
    switch (sct) {
    case SCT_SET:
        cur |= value;
        break;
    case SCT_CLR:
        cur &= ~value;
        break;
    case SCT_TOG:
        cur ^= value;
        break;
    default:
        cur = (value & mask) | (cur & ~mask);
        break;
    }

    *reg = (*reg & ~full_mask) | ((cur & smask) << shift);
}

static void stmp3770_rtc_rearm(STMP3770RTCState* s) {
    ptimer_transaction_begin(s->tick);
    ptimer_run(s->tick, 0);
    ptimer_transaction_commit(s->tick);
}

static uint64_t stmp3770_rtc_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770RTCState* s = STMP3770_RTC(opaque);
    hwaddr base = offset & ~0xF;
    int idx;
    uint32_t ret;

    switch (base) {
    case REG_CTRL:
        ret = s->ctrl;
        break;

    case REG_STAT:
        ret = s->stat | STAT_RTC_PRESENT | STAT_ALARM_PRESENT | STAT_WATCHDOG_PRESENT;
        break;

    case REG_MILLISECONDS:
        ret = s->milliseconds;
        break;

    case REG_SECONDS:
        ret = s->seconds;
        break;

    case REG_ALARM:
        ret = s->alarm;
        break;

    case REG_WATCHDOG:
        ret = s->watchdog;
        break;

    case REG_DEBUG:
        ret = s->debug;
        break;

    case REG_VERSION:
        ret = s->version;
        break;

    default:
        ret = 0;
        break;
    }

    if (base >= REG_PERSISTENT0 && base < REG_PERSISTENT0 + (STMP3770_RTC_NUM_PERSISTENT * 0x10)) {
        idx = (base - REG_PERSISTENT0) >> 4;
        ret = s->persistent[idx];
    }

    if (base != REG_CTRL && base != REG_STAT && base != REG_MILLISECONDS && base != REG_SECONDS &&
        base != REG_ALARM && base != REG_WATCHDOG && base != REG_DEBUG && base != REG_VERSION &&
        !(base >= REG_PERSISTENT0 &&
          base < REG_PERSISTENT0 + (STMP3770_RTC_NUM_PERSISTENT * 0x10))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-rtc: read from unimplemented offset " HWADDR_FMT_plx "\n", offset);
    }

    return rtc_read_subword(ret, offset, size);
}

static void stmp3770_rtc_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770RTCState* s = STMP3770_RTC(opaque);
    hwaddr base = offset & ~0xF;
    int sct = offset & 0xF;
    int idx;
    uint32_t old_ctrl;

    switch (base) {
    case REG_CTRL:
        old_ctrl = s->ctrl;
        stmp3770_rtc_apply_write(&s->ctrl, CTRL_WRITABLE_MASK, (uint32_t)value, sct, offset, size);
        /* Local soft reset resets the digital state only. The crystal
         * domain and its phase survive, just as on a chip-wide reset. */
        if ((s->ctrl & CTRL_SFTRST) && !(old_ctrl & CTRL_SFTRST)) {
            stmp3770_rtc_reset(DEVICE(s));
            return;
        }
        if (s->ctrl & CTRL_SFTRST) {
            s->ctrl |= CTRL_CLKGATE;
        }
        if ((old_ctrl & CTRL_FORCE_UPDATE) == 0 && (s->ctrl & CTRL_FORCE_UPDATE)) {
            stmp3770_rtc_queue_shadow_refresh(s);
            s->ctrl &= ~CTRL_FORCE_UPDATE;
        }
        stmp3770_rtc_rearm(s);
        stmp3770_rtc_update_irq(s);
        return;

    case REG_MILLISECONDS:
        stmp3770_rtc_apply_write(&s->milliseconds, 0xFFFFFFFF, (uint32_t)value, sct, offset, size);
        return;

    case REG_SECONDS:
        if (!((s->persistent[0] | s->analog_persistent[0]) & PERSISTENT0_LCK_SECS)) {
            stmp3770_rtc_apply_write(&s->seconds, 0xFFFFFFFF, (uint32_t)value, sct, offset, size);
            stmp3770_rtc_queue_shadow_write(s, 7);
        }
        return;

    case REG_ALARM:
        stmp3770_rtc_apply_write(&s->alarm, 0xFFFFFFFF, (uint32_t)value, sct, offset, size);
        stmp3770_rtc_queue_shadow_write(s, 6);
        return;

    case REG_WATCHDOG:
        stmp3770_rtc_apply_write(&s->watchdog, 0xFFFFFFFF, (uint32_t)value, sct, offset, size);
        return;

    case REG_DEBUG:
        stmp3770_rtc_apply_write(&s->debug, DEBUG_WATCHDOG_RESET_MASK, (uint32_t)value, sct, offset,
                                 size);
        return;

    default:
        break;
    }

    if (base >= REG_PERSISTENT0 && base < REG_PERSISTENT0 + (STMP3770_RTC_NUM_PERSISTENT * 0x10)) {
        idx = (base - REG_PERSISTENT0) >> 4;
        if (idx == 0) {
            uint32_t old = s->persistent[0];
            stmp3770_rtc_apply_write(&s->persistent[0], PERSISTENT0_WRITABLE_MASK, (uint32_t)value,
                                     sct, offset, size);
            /* LCK_SECS is sticky once written */
            if (old & PERSISTENT0_LCK_SECS) {
                s->persistent[0] |= PERSISTENT0_LCK_SECS;
            }
        } else {
            stmp3770_rtc_apply_write(&s->persistent[idx],
                                     idx == 1 ? PERSISTENT1_WRITABLE_MASK : 0xFFFFFFFF,
                                     (uint32_t)value, sct, offset, size);
        }
        stmp3770_rtc_queue_shadow_write(s, idx);
        return;
    }

    qemu_log_mask(LOG_GUEST_ERROR,
                  "stmp3770-rtc: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
}

static const MemoryRegionOps stmp3770_rtc_ops = {
    .read = stmp3770_rtc_read,
    .write = stmp3770_rtc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void stmp3770_rtc_reset(DeviceState* dev) {
    STMP3770RTCState* s = STMP3770_RTC(dev);

    ptimer_transaction_begin(s->tick);
    ptimer_stop(s->tick);
    ptimer_transaction_commit(s->tick);
    timer_del(s->copy_timer);

    s->ctrl = CTRL_SFTRST | CTRL_CLKGATE | CTRL_FORCE_UPDATE;
    s->stat = STAT_STALE_REGS_MASK << STAT_STALE_REGS_SHIFT;
    s->milliseconds = 0;
    s->power_off = false;
    s->off_msec = 0;
    s->msec_resolution_phase = 0;
    s->seconds = 0;
    s->alarm = 0;
    s->watchdog = 0xFFFFFFFF;
    memset(s->persistent, 0, sizeof(s->persistent));
    s->persistent[0] = 0x100; /* MSEC_RES = 1 ms */
    if (!s->analog_initialized) {
        s->analog_seconds = 0;
        s->analog_alarm = 0;
        memset(s->analog_persistent, 0, sizeof(s->analog_persistent));
        s->analog_persistent[0] = 0x100;
        s->analog_initialized = true;
    }
    s->copy_to_shadow = 0;
    s->copy_to_analog = 0;
    s->copy_reg = 0;
    s->copy_shadow = false;
    s->debug = 0;
    s->version = 0x02000000; /* RTC Block v2.0 */
    stmp3770_rtc_queue_shadow_refresh(s);
    s->ctrl &= ~CTRL_FORCE_UPDATE;
    stmp3770_rtc_rearm(s);
    stmp3770_rtc_update_seconds_clock(s);
    ptimer_run(s->seconds_tick, 0);
    stmp3770_rtc_update_irq(s);
}

static void stmp3770_rtc_init(Object* obj) {
    STMP3770RTCState* s = STMP3770_RTC(obj);
    SysBusDevice* sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &stmp3770_rtc_ops, s, TYPE_STMP3770_RTC, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->alarm_irq);
    sysbus_init_irq(sbd, &s->onemsec_irq);

    s->tick = ptimer_init(stmp3770_rtc_tick, s, PTIMER_POLICY_LEGACY);
    ptimer_transaction_begin(s->tick);
    ptimer_set_freq(s->tick, 1000);
    ptimer_set_limit(s->tick, 1, 1);
    ptimer_transaction_commit(s->tick);
    s->seconds_tick = ptimer_init(stmp3770_rtc_seconds_tick, s, PTIMER_POLICY_LEGACY);
    ptimer_set_freq(s->seconds_tick, 1);
    ptimer_set_limit(s->seconds_tick, 1, 1);
    s->copy_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, stmp3770_rtc_copy_step, s);
}

static void stmp3770_rtc_finalize(Object* obj) {
    STMP3770RTCState* s = STMP3770_RTC(obj);

    timer_free(s->copy_timer);
    ptimer_free(s->tick);
    ptimer_free(s->seconds_tick);
}

/* Fixed little-endian RTC component; timer deadlines and IRQ latches
 * belong to the coordinated scheduler and interrupt-controller sections. */
#define RTC_STATE_BYTES 128u
static const uint8_t rtc_magic[8] = {'A', 'S', 'P', 'R', 'T', 'C', 0, 0};
size_t stmp3770_rtc_state_size(void) {
    return RTC_STATE_BYTES;
}
bool stmp3770_rtc_save_state(const STMP3770RTCState* s, uint8_t* bytes, size_t size) {
    if (!s || !bytes || size != RTC_STATE_BYTES)
        return false;
    memcpy(bytes, rtc_magic, sizeof(rtc_magic));
    stl_le_p(bytes + 8, 1);
    stl_le_p(bytes + 12, RTC_STATE_BYTES);
    uint32_t values[28] = {
        s->ctrl,
        s->stat,
        s->milliseconds,
        s->seconds,
        s->alarm,
        s->watchdog,
        s->persistent[0],
        s->persistent[1],
        s->persistent[2],
        s->persistent[3],
        s->persistent[4],
        s->persistent[5],
        s->debug,
        s->version,
        s->analog_seconds,
        s->analog_alarm,
        s->analog_persistent[0],
        s->analog_persistent[1],
        s->analog_persistent[2],
        s->analog_persistent[3],
        s->analog_persistent[4],
        s->analog_persistent[5],
        (s->analog_initialized ? 1u : 0u) | (s->power_off ? 2u : 0u) | (s->alarm_match ? 4u : 0u) |
            (s->copy_shadow ? 8u : 0u),
        s->off_msec,
        s->msec_resolution_phase,
        s->copy_to_shadow,
        s->copy_to_analog,
        s->copy_reg,
    };
    for (unsigned i = 0; i < ARRAY_SIZE(values); ++i)
        stl_le_p(bytes + 16 + 4 * i, values[i]);
    return true;
}
bool stmp3770_rtc_load_state(STMP3770RTCState* s, const uint8_t* bytes, size_t size) {
    if (!s || !bytes || size != RTC_STATE_BYTES || memcmp(bytes, rtc_magic, sizeof(rtc_magic)) ||
        ldl_le_p(bytes + 8) != 1 || ldl_le_p(bytes + 12) != RTC_STATE_BYTES)
        return false;
    uint32_t v[28];
    for (unsigned i = 0; i < ARRAY_SIZE(v); ++i)
        v[i] = ldl_le_p(bytes + 16 + 4 * i);
    if (v[22] & ~15u || v[23] > 180 || v[24] >= 16 || v[25] > 255 || v[26] > 255 ||
        v[27] >= RTC_COPY_REG_COUNT || v[13] != 0x02000000)
        return false;
    s->ctrl = v[0];
    s->stat = v[1];
    s->milliseconds = v[2];
    s->seconds = v[3];
    s->alarm = v[4];
    s->watchdog = v[5];
    memcpy(s->persistent, v + 6, sizeof(s->persistent));
    s->debug = v[12];
    s->version = v[13];
    s->analog_seconds = v[14];
    s->analog_alarm = v[15];
    memcpy(s->analog_persistent, v + 16, sizeof(s->analog_persistent));
    s->analog_initialized = (v[22] & 1u) != 0;
    s->power_off = (v[22] & 2u) != 0;
    s->alarm_match = (v[22] & 4u) != 0;
    s->copy_shadow = (v[22] & 8u) != 0;
    s->off_msec = v[23];
    s->msec_resolution_phase = (uint8_t)v[24];
    s->copy_to_shadow = (uint8_t)v[25];
    s->copy_to_analog = (uint8_t)v[26];
    s->copy_reg = (uint8_t)v[27];
    return true;
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static bool copy_rtc_state(DeviceState* target, const DeviceState* source) {
    STMP3770RTCState* dst = (STMP3770RTCState*)target;
    const STMP3770RTCState* src = (const STMP3770RTCState*)source;
    dst->ctrl = src->ctrl;
    dst->stat = src->stat;
    dst->milliseconds = src->milliseconds;
    dst->seconds = src->seconds;
    dst->alarm = src->alarm;
    dst->watchdog = src->watchdog;
    memcpy(dst->persistent, src->persistent, sizeof(dst->persistent));
    dst->debug = src->debug;
    dst->version = src->version;
    dst->analog_seconds = src->analog_seconds;
    dst->analog_alarm = src->analog_alarm;
    memcpy(dst->analog_persistent, src->analog_persistent, sizeof(dst->analog_persistent));
    dst->analog_initialized = src->analog_initialized;
    dst->power_off = src->power_off;
    dst->alarm_match = src->alarm_match;
    dst->off_msec = src->off_msec;
    dst->msec_resolution_phase = src->msec_resolution_phase;
    dst->copy_to_shadow = src->copy_to_shadow;
    dst->copy_to_analog = src->copy_to_analog;
    dst->copy_reg = src->copy_reg;
    dst->copy_shadow = src->copy_shadow;
    return true;
}

const NativeDeviceType native_type_stmp3770_rtc = {
    .name = TYPE_STMP3770_RTC,
    .bytes = sizeof(STMP3770RTCState),
    .init = stmp3770_rtc_init,
    .defaults = NULL,
    .realize = NULL,
    .reset = stmp3770_rtc_reset,
    .finalize = stmp3770_rtc_finalize,
    .unrealize = NULL,
    .copy_state = copy_rtc_state,
};
