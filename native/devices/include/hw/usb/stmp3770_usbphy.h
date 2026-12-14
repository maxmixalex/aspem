/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "aspem_platform.h"
/*
 * STMP3770 USB PHY emulation
 *
 * Based on STMP3770 Reference Manual Chapter 17
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef STMP3770_USBPHY_H
#define STMP3770_USBPHY_H

#define TYPE_STMP3770_USBPHY "stmp3770-usbphy"
OBJECT_DECLARE_SIMPLE_TYPE(STMP3770USBPHYState, STMP3770_USBPHY)

struct STMP3770USBPHYState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    bool host_connected, cable_configured;
    bool plugin_condition;
    void (*clock_cb)(void*, bool);
    void* clock_opaque;

    uint32_t pwd;
    uint32_t tx;
    uint32_t rx;
    uint32_t ctrl;
    uint32_t status;
    uint32_t debug;
    uint32_t debug1;
};

/* Logical D+/D- sample while the resistive detector is enabled. */
unsigned stmp3770_usbphy_detect_lines(const STMP3770USBPHYState* s, bool* active);

/* Upstream resume or reset while the device was suspended. */
void stmp3770_usbphy_signal_resume(STMP3770USBPHYState* s);
void stmp3770_usbphy_set_clock_callback(STMP3770USBPHYState* s, void (*cb)(void*, bool),
                                        void* opaque);
bool stmp3770_usbphy_data_ready(const STMP3770USBPHYState* s, bool high_speed);

#endif /* STMP3770_USBPHY_H */
