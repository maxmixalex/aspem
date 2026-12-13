/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "aspem_platform.h"
/*
 * STMP3770 Debug UART
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef STMP3770_UARTDBG_H
#define STMP3770_UARTDBG_H

#define TYPE_STMP3770_UARTDBG "stmp3770-uartdbg"
OBJECT_DECLARE_SIMPLE_TYPE(STMP3770UARTDebugState, STMP3770_UARTDBG)

struct STMP3770UARTDebugState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    CharBackend chr;

    uint32_t rsr;
    uint32_t ibrd;
    uint32_t fbrd;
    uint32_t lcr;
    uint32_t cr;
    uint32_t ifls;
    uint32_t imsc;
    uint32_t ris;
    uint32_t dmacr;
    uint16_t rx_fifo[16];
    uint8_t rx_pos;
    uint8_t rx_count;
    uint8_t tx_count;
    uint8_t tx_byte;
    /* FEN=1: queued bytes exclude the independently shifting tx_byte.
     * FEN=0: retain the existing one-byte holding-register timing. */
    uint8_t tx_fifo[16];
    uint8_t tx_pos;
    bool tx_shift_busy;
    /* Derived occupancy conditions; reconstructed after migration. */
    bool rx_irq_level;
    bool tx_irq_level;
    bool tx_baud_timer_active;
    QEMUTimer* tx_baud_timer;
};

#endif
