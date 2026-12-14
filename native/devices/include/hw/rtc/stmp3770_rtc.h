/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "aspem_platform.h"
/*
 * STMP3770 Real-Time Clock (RTC)
 *
 * Based on STMP3770 Reference Manual Chapter 19
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef STMP3770_RTC_H
#define STMP3770_RTC_H

#define TYPE_STMP3770_RTC "stmp3770-rtc"
OBJECT_DECLARE_SIMPLE_TYPE(STMP3770RTCState, STMP3770_RTC)

#define STMP3770_RTC_NUM_PERSISTENT 6

struct STMP3770RTCState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq alarm_irq;
    qemu_irq onemsec_irq;

    /* Registers */
    uint32_t ctrl;
    uint32_t stat;
    uint32_t milliseconds;
    uint32_t seconds;
    uint32_t alarm;
    uint32_t watchdog;
    uint32_t persistent[STMP3770_RTC_NUM_PERSISTENT];
    uint32_t debug;
    uint32_t version;

    /* Always-on analog copies of the eight shadow registers. */
    uint32_t analog_seconds;
    uint32_t analog_alarm;
    uint32_t analog_persistent[STMP3770_RTC_NUM_PERSISTENT];
    bool analog_initialized, power_off, alarm_match;
    unsigned off_msec;
    uint8_t msec_resolution_phase;
    uint8_t copy_to_shadow;
    uint8_t copy_to_analog;
    uint8_t copy_reg;
    bool copy_shadow;

    /* Separate digital millisecond and selected analog seconds clocks. */
    ptimer_state* tick;
    ptimer_state* seconds_tick;
    QEMUTimer* copy_timer;
};

void stmp3770_rtc_power_off(STMP3770RTCState* s);
size_t stmp3770_rtc_state_size(void);
bool stmp3770_rtc_save_state(const STMP3770RTCState* s, uint8_t* bytes, size_t size);
bool stmp3770_rtc_load_state(STMP3770RTCState* s, const uint8_t* bytes, size_t size);

#endif /* STMP3770_RTC_H */
