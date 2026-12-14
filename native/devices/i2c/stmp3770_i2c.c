/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "aspem_platform.h"
/*
 * STMP3770 I2C controller
 *
 * Based on STMP3770 Reference Manual Chapter 24
 *
 * Features:
 * - Minimal register stub sufficient for firmware probing
 * - Reports bus free and acknowledges all writes
 * - Supports SET/CLR/TOG aliases
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "hw/i2c/stmp3770_i2c.h"
#include "hw/dma/stmp3770_dma.h"

/* SET/CLR/TOG sub-offsets */
#define SCT_SET 0x4
#define SCT_CLR 0x8
#define SCT_TOG 0xC

/* I2C timing is based on the APBX clock, 24 MHz */
#define I2C_APBX_CLK_HZ 24000000ULL

static uint64_t stmp3770_i2c_byte_time_ns(const STMP3770I2CState* s) {
    uint32_t high_count = (s->timing0 >> 16) & 0x3FF;
    uint32_t low_count = (s->timing1 >> 16) & 0x3FF;
    uint64_t cycles = (uint64_t)(high_count + low_count) * 9;

    if (cycles == 0) {
        cycles = 9;
    }

    return cycles * NANOSECONDS_PER_SECOND / I2C_APBX_CLK_HZ;
}

static uint64_t stmp3770_i2c_leadin_time_ns(const STMP3770I2CState* s) {
    uint32_t leadin_count = s->timing2 & 0x3FF;

    return (uint64_t)leadin_count * NANOSECONDS_PER_SECOND / I2C_APBX_CLK_HZ;
}

static uint64_t stmp3770_i2c_bus_free_time_ns(const STMP3770I2CState* s) {
    uint32_t bus_free_count = (s->timing2 >> 16) & 0x3FF;

    return (uint64_t)bus_free_count * NANOSECONDS_PER_SECOND / I2C_APBX_CLK_HZ;
}

static inline bool stmp3770_i2c_enabled(STMP3770I2CState* s) {
    return (s->ctrl0 & (I2C_CTRL0_SFTRST | I2C_CTRL0_CLKGATE)) == 0;
}

static void stmp3770_i2c_apply_sct(uint32_t* reg, uint32_t value, int sct, uint32_t writable_mask) {
    value &= writable_mask;

    switch (sct) {
    case SCT_SET:
        *reg |= value;
        break;
    case SCT_CLR:
        *reg &= ~value;
        break;
    case SCT_TOG:
        *reg ^= value;
        break;
    default:
        *reg = (*reg & ~writable_mask) | value;
        break;
    }
}

static void stmp3770_i2c_update_irq(STMP3770I2CState* s) {
    uint32_t pending =
        (s->ctrl1 & I2C_CTRL1_STATUS_MASK) & ((s->ctrl1 & I2C_CTRL1_ENABLE_MASK) >> 8);

    qemu_set_irq(s->irq_error, pending != 0);
}

static void stmp3770_i2c_update_debug0_state(STMP3770I2CState* s);

static bool stmp3770_i2c_fifo_push(STMP3770I2CState* s, uint8_t byte) {
    if (s->fifo_count >= I2C_FIFO_DEPTH) {
        return false;
    }

    s->fifo[s->fifo_wptr] = byte;
    s->fifo_wptr = (s->fifo_wptr + 1) % I2C_FIFO_DEPTH;
    s->fifo_count++;
    stmp3770_i2c_update_debug0_state(s);
    return true;
}

static bool stmp3770_i2c_fifo_pop(STMP3770I2CState* s, uint8_t* byte) {
    if (s->fifo_count == 0) {
        return false;
    }

    *byte = s->fifo[s->fifo_rptr];
    s->fifo_rptr = (s->fifo_rptr + 1) % I2C_FIFO_DEPTH;
    s->fifo_count--;
    stmp3770_i2c_update_debug0_state(s);
    return true;
}

static void stmp3770_i2c_update_debug0_state(STMP3770I2CState* s) {
    bool dma_req;
    uint32_t debug0;

    debug0 = s->debug0 & ~0x03FF0000; /* clear DMA_STATE */
    debug0 |= s->data_engine_busy ? (0x2U << 16) : 0;

    dma_req = stmp3770_i2c_enabled(s) && s->data_engine_busy &&
              (s->current_is_recv ? s->fifo_count >= I2C_FIFO_THRESHOLD
                                  : s->fifo_count <= I2C_FIFO_THRESHOLD);

    s->debug0 = (debug0 & ~(1U << 31)) | (dma_req ? (1U << 31) : 0);
}

static void stmp3770_i2c_update_local_slave_test(STMP3770I2CState* s) {
    bool local_slave_test = (s->debug1 >> 8) & 1;
    uint8_t lst_mode = (s->debug1 >> 9) & 0x3;
    bool slave_address_en = (s->ctrl0 & I2C_CTRL0_SLAVE_ADDRESS_EN) != 0;
    bool bcast_en = (s->ctrl1 >> 24) & 1;
    uint8_t slave_addr = (s->ctrl1 >> 16) & 0xFF;
    uint8_t rcvd_addr = 0;
    bool is_write = false;
    bool match = false;

    if (!local_slave_test) {
        if (s->slave_found) {
            s->ctrl1 |= I2C_CTRL1_SLAVE_STOP_IRQ;
            stmp3770_i2c_update_irq(s);
        }
        s->slave_found = false;
        s->slave_searching = false;
        s->slave_busy = false;
        s->slave_hold_clk = false;
        s->slave_state = 0;
        s->rcvd_slave_addr = 0;
        s->slave_addr_eq_zero = false;
        s->ctrl0 &= ~I2C_CTRL0_CLOCK_HELD;
        s->debug0 &= ~0x000007FF;
        return;
    }

    if (s->slave_found || s->slave_searching) {
        return;
    }

    if (!slave_address_en) {
        return;
    }

    switch (lst_mode) {
    case 0: /* BCAST */
        if (bcast_en) {
            rcvd_addr = 0x00;
            is_write = true;
            match = true;
        }
        break;
    case 1: /* MY_WRITE */
        rcvd_addr = slave_addr & 0xFE;
        is_write = true;
        match = true;
        break;
    case 2: /* MY_READ */
        rcvd_addr = (slave_addr & 0xFE) | 1;
        is_write = false;
        match = true;
        break;
    case 3: /* NOT_ME */
    default:
        match = false;
        break;
    }

    if (!match) {
        s->slave_searching = false;
        s->slave_busy = false;
        s->slave_state = 0;
        s->debug0 &= ~0x000007FF;
        return;
    }

    s->slave_found = true;
    s->slave_searching = false;
    s->slave_busy = true;
    s->slave_hold_clk = true;
    s->slave_state = 2;
    s->rcvd_slave_addr = rcvd_addr;
    s->slave_addr_eq_zero = (rcvd_addr == 0x00);

    s->ctrl0 = (s->ctrl0 & ~I2C_CTRL0_DIRECTION) | (is_write ? 0 : I2C_CTRL0_DIRECTION);
    s->ctrl0 |= I2C_CTRL0_CLOCK_HELD;

    s->ctrl1 |= I2C_CTRL1_SLAVE_IRQ;
    stmp3770_i2c_update_irq(s);

    s->debug0 = (s->debug0 & ~0x000003FF) | (s->slave_state & 0x3FF);
    s->debug0 |= (1U << 10);
}

static void stmp3770_i2c_complete(STMP3770I2CState* s) {
    s->ctrl0 &= ~I2C_CTRL0_RUN;
    s->data_engine_busy = false;
    s->ack_error = 0;
    stmp3770_i2c_update_debug0_state(s);
    s->ctrl1 |= I2C_CTRL1_DATA_ENGINE_CMPLT_IRQ;
    stmp3770_i2c_update_irq(s);

    if (s->ctrl0 & I2C_CTRL0_POST_SEND_STOP) {
        i2c_end_transfer(s->bus);
        s->ctrl0 &= ~I2C_CTRL0_POST_SEND_STOP;
        s->ctrl0 &= ~I2C_CTRL0_RETAIN_CLOCK;

        if (s->bus_free_timer_active) {
            timer_del(s->bus_free_timer);
        }
        s->bus_free_timer_active = true;
        timer_mod(s->bus_free_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + stmp3770_i2c_bus_free_time_ns(s));
    } else if (s->ctrl0 & I2C_CTRL0_RETAIN_CLOCK) {
        s->ctrl0 |= I2C_CTRL0_CLOCK_HELD;
        s->ctrl0 &= ~I2C_CTRL0_RETAIN_CLOCK;
    }

    if (s->dma && s->dma_wait4endcmd) {
        s->dma_wait4endcmd = false;
        stmp3770_dma_complete_channel_command(s->dma, s->dma_channel);
    }
}

static void stmp3770_i2c_complete_with_error(STMP3770I2CState* s, uint32_t irq) {
    s->ctrl1 |= irq;
    stmp3770_dma_abort_transfer(s->dma, s->dma_channel);
    stmp3770_i2c_complete(s);
}

static void stmp3770_i2c_schedule(STMP3770I2CState* s, uint64_t delay_ns) {
    s->xfer_timer_active = true;
    timer_mod(s->xfer_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + delay_ns);
    stmp3770_i2c_update_debug0_state(s);
}

static uint32_t stmp3770_i2c_get_xfer_count(STMP3770I2CState* s) {
    uint32_t count = s->ctrl0 & I2C_CTRL0_XFER_COUNT_MASK;

    return count ? count : (1U << 16);
}

static int stmp3770_i2c_start_transaction(STMP3770I2CState* s) {
    if (s->current_is_recv) {
        return i2c_start_recv(s->bus, s->current_addr) != 0;
    }

    return i2c_start_send(s->bus, s->current_addr) != 0;
}

static void stmp3770_i2c_xfer_cb(void* opaque);

static void stmp3770_i2c_process(STMP3770I2CState* s) {
    uint8_t addr_byte;

    if (!stmp3770_i2c_enabled(s) || !s->data_engine_busy || s->xfer_timer_active) {
        return;
    }

    if (s->xfer_count == 0) {
        stmp3770_i2c_complete(s);
        return;
    }

    if (s->ctrl0 & I2C_CTRL0_PRE_SEND_START) {
        if (s->fifo_count > 0) {
            stmp3770_i2c_fifo_pop(s, &addr_byte);
            s->current_addr = addr_byte >> 1;
            s->current_is_recv = (addr_byte & 1) != 0;
            s->xfer_count--;
        } else if (stmp3770_dma_data_pending(s->dma, s->dma_channel)) {
            return; /* DMA PIO precedes the first address byte. */
        } else if (s->last_addr != 0) {
            s->current_addr = s->last_addr;
            s->current_is_recv = !(s->ctrl0 & I2C_CTRL0_DIRECTION);
        } else {
            s->ack_error = I2C_CTRL1_NO_SLAVE_ACK_IRQ;
            stmp3770_i2c_schedule(s, stmp3770_i2c_byte_time_ns(s));
            return;
        }

        s->last_addr = s->current_addr;

        if (stmp3770_i2c_start_transaction(s)) {
            s->ack_error = I2C_CTRL1_NO_SLAVE_ACK_IRQ;
            s->bus_busy = true;
            stmp3770_i2c_schedule(s, stmp3770_i2c_leadin_time_ns(s) + stmp3770_i2c_byte_time_ns(s));
            return;
        }

        s->bus_busy = true;
        s->ctrl0 &= ~I2C_CTRL0_PRE_SEND_START;
        stmp3770_i2c_schedule(s, stmp3770_i2c_leadin_time_ns(s) + stmp3770_i2c_byte_time_ns(s));
        return;
    }

    /* Continue the current transaction */
    if (s->current_addr == 0 && s->last_addr != 0) {
        s->current_addr = s->last_addr;
    }

    s->current_is_recv = !(s->ctrl0 & I2C_CTRL0_DIRECTION);

    if (s->current_is_recv) {
        if (s->fifo_count >= I2C_FIFO_DEPTH) {
            stmp3770_i2c_update_debug0_state(s);
            return;
        }
    } else {
        if (s->fifo_count == 0) {
            stmp3770_i2c_update_debug0_state(s);
            return;
        }
    }

    stmp3770_i2c_schedule(s, stmp3770_i2c_byte_time_ns(s));
}

static void stmp3770_i2c_xfer_byte(STMP3770I2CState* s) {
    uint8_t byte;

    s->xfer_timer_active = false;

    if (!s->data_engine_busy) {
        return;
    }

    if (s->ack_error) {
        uint32_t err = s->ack_error;

        s->ack_error = 0;
        stmp3770_i2c_complete_with_error(s, err);
        return;
    }

    if (s->xfer_count == 0) {
        stmp3770_i2c_complete(s);
        return;
    }

    if (s->current_is_recv) {
        if (s->fifo_count >= I2C_FIFO_DEPTH) {
            stmp3770_i2c_update_debug0_state(s);
            return;
        }

        byte = i2c_recv(s->bus);
        stmp3770_i2c_fifo_push(s, byte);
        s->xfer_count--;

        if (s->xfer_count == 0) {
            if (s->ctrl0 & I2C_CTRL0_SEND_NAK_ON_LAST) {
                i2c_nack(s->bus);
            }
            stmp3770_i2c_complete(s);
        } else {
            stmp3770_i2c_schedule(s, stmp3770_i2c_byte_time_ns(s));
        }
    } else {
        if (s->fifo_count == 0) {
            stmp3770_i2c_update_debug0_state(s);
            return;
        }

        stmp3770_i2c_fifo_pop(s, &byte);
        if (i2c_send(s->bus, byte) != 0) {
            stmp3770_i2c_complete_with_error(s, I2C_CTRL1_NO_SLAVE_ACK_IRQ);
        } else {
            s->xfer_count--;
            if (s->xfer_count == 0) {
                stmp3770_i2c_complete(s);
            } else {
                stmp3770_i2c_schedule(s, stmp3770_i2c_byte_time_ns(s));
            }
        }
    }
}

static void stmp3770_i2c_xfer_cb(void* opaque) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);
    stmp3770_i2c_xfer_byte(s);
    stmp3770_dma_request_channel(s->dma, s->dma_channel);
    stmp3770_i2c_process(s);
}

static void stmp3770_i2c_bus_free_cb(void* opaque) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);

    s->bus_free_timer_active = false;
    s->bus_busy = false;
    s->bus_free_irq_pending = false;
    s->ctrl1 |= I2C_CTRL1_BUS_FREE_IRQ;
    stmp3770_i2c_update_irq(s);
}

static void stmp3770_i2c_reset(DeviceState* dev) {
    STMP3770I2CState* s = STMP3770_I2C(dev);

    if (s->bus) {
        i2c_end_transfer(s->bus);
    }
    if (s->xfer_timer_active) {
        timer_del(s->xfer_timer);
    }
    if (s->bus_free_timer_active) {
        timer_del(s->bus_free_timer);
    }

    s->ctrl0 = I2C_CTRL0_SFTRST | I2C_CTRL0_CLKGATE;
    s->ctrl1 = 0x00860000;
    s->timing0 = 0x00780030;
    s->timing1 = 0x00800030;
    s->timing2 = 0x00300030;
    s->data = 0;
    s->debug0 = 0;
    s->debug1 = 0;

    s->fifo_count = 0;
    s->fifo_rptr = 0;
    s->fifo_wptr = 0;
    s->xfer_count = 0;
    s->data_engine_busy = false;
    s->dma_wait4endcmd = false;
    s->xfer_timer_active = false;
    s->bus_free_timer_active = false;
    s->xfer_gate_remaining = s->bus_free_gate_remaining = 0;
    s->bus_busy = false;
    s->bus_free_irq_pending = false;
    s->last_addr = 0;
    s->current_addr = 0;
    s->current_is_recv = false;
    s->ack_error = 0;

    s->slave_found = false;
    s->slave_searching = false;
    s->slave_busy = false;
    s->slave_hold_clk = false;
    s->slave_state = 0;
    s->rcvd_slave_addr = 0;
    s->slave_addr_eq_zero = false;

    stmp3770_i2c_update_irq(s);
    stmp3770_i2c_update_debug0_state(s);
}

static uint64_t stmp3770_i2c_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);

    if (size != 4 && (offset & ~0xFULL) != I2C_DATA) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-i2c: unsupported read size %u at offset " HWADDR_FMT_plx "\n", size,
                      offset);
        return 0;
    }

    switch (offset) {
    case I2C_CTRL0:
    case I2C_CTRL0 + SCT_SET:
    case I2C_CTRL0 + SCT_CLR:
    case I2C_CTRL0 + SCT_TOG:
        return s->ctrl0;
    case I2C_TIMING0:
    case I2C_TIMING0 + SCT_SET:
    case I2C_TIMING0 + SCT_CLR:
    case I2C_TIMING0 + SCT_TOG:
        return s->timing0;
    case I2C_TIMING1:
    case I2C_TIMING1 + SCT_SET:
    case I2C_TIMING1 + SCT_CLR:
    case I2C_TIMING1 + SCT_TOG:
        return s->timing1;
    case I2C_TIMING2:
    case I2C_TIMING2 + SCT_SET:
    case I2C_TIMING2 + SCT_CLR:
    case I2C_TIMING2 + SCT_TOG:
        return s->timing2;
    case I2C_CTRL1:
    case I2C_CTRL1 + SCT_SET:
    case I2C_CTRL1 + SCT_CLR:
    case I2C_CTRL1 + SCT_TOG:
        return s->ctrl1;
    case I2C_STAT: {
        uint32_t pending =
            (s->ctrl1 & I2C_CTRL1_STATUS_MASK) & ((s->ctrl1 & I2C_CTRL1_ENABLE_MASK) >> 8);
        uint32_t stat = 0xC0000000 | (pending ? (1U << 29) : 0) | pending;

        if (s->data_engine_busy) {
            stat |= (1U << 9) /* DATA_ENGINE_BUSY */ | (1U << 10) /* CLK_GEN_BUSY */;
            if (s->current_is_recv ? s->fifo_count >= I2C_FIFO_DEPTH : s->fifo_count == 0) {
                stat |= (1U << 12); /* DATA_ENGINE_DMA_WAIT */
            }
        }
        if (s->bus_busy) {
            stat |= (1U << 11); /* BUS_BUSY */
        }
        if (s->slave_busy) {
            stat |= (1U << 8); /* SLAVE_BUSY */
        }
        if (s->slave_searching) {
            stat |= (1U << 13); /* SLAVE_SEARCHING */
        }
        if (s->slave_found) {
            stat |= (1U << 14); /* SLAVE_FOUND */
        }
        if (s->slave_addr_eq_zero) {
            stat |= (1U << 15); /* SLAVE_ADDR_EQ_ZERO */
        }
        stat |= (uint32_t)s->rcvd_slave_addr << 16;
        return stat;
    }
    case I2C_DATA: {
        uint32_t val = 0;
        unsigned int i;

        if (!stmp3770_i2c_enabled(s)) {
            return s->data;
        }

        for (i = 0; i < size; i++) {
            uint8_t byte;
            if (!stmp3770_i2c_fifo_pop(s, &byte)) {
                break;
            }
            val |= (uint32_t)byte << (i * 8);
        }

        stmp3770_i2c_process(s);
        return val;
    }
    case I2C_DEBUG0:
    case I2C_DEBUG0 + SCT_SET:
    case I2C_DEBUG0 + SCT_CLR:
    case I2C_DEBUG0 + SCT_TOG:
        return 0x00100000 | s->debug0;
    case I2C_DEBUG1:
    case I2C_DEBUG1 + SCT_SET:
    case I2C_DEBUG1 + SCT_CLR:
    case I2C_DEBUG1 + SCT_TOG:
        return 0xC0000000 | s->debug1;
    case I2C_VERSION:
        return I2C_VERSION_VALUE;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-i2c: read from unimplemented offset " HWADDR_FMT_plx "\n", offset);
        return 0;
    }
}

static uint64_t stmp3770_i2c_pause_event(QEMUTimer* timer) {
    int64_t deadline = native_timer_deadline(timer);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    timer_del(timer);
    return deadline > now ? (uint64_t)(deadline - now) : 0;
}

static void stmp3770_i2c_set_clock_gate(STMP3770I2CState* s, bool enabled) {
    if (!enabled) {
        if (s->xfer_timer_active)
            s->xfer_gate_remaining = stmp3770_i2c_pause_event(s->xfer_timer);
        if (s->bus_free_timer_active)
            s->bus_free_gate_remaining = stmp3770_i2c_pause_event(s->bus_free_timer);
    } else {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        if (s->xfer_timer_active)
            timer_mod(s->xfer_timer, now + (int64_t)s->xfer_gate_remaining);
        if (s->bus_free_timer_active)
            timer_mod(s->bus_free_timer, now + (int64_t)s->bus_free_gate_remaining);
        s->xfer_gate_remaining = s->bus_free_gate_remaining = 0;
    }
}

static void stmp3770_i2c_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);
    int sct = offset & 0xF;

    if (size != 4 && (offset & ~0xFULL) != I2C_DATA) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-i2c: unsupported write size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return;
    }

    switch (offset & ~0xFULL) {
    case I2C_CTRL0: {
        bool was_enabled = stmp3770_i2c_enabled(s);
        stmp3770_i2c_apply_sct(&s->ctrl0, (uint32_t)value, sct, I2C_CTRL0_RW_MASK);
        if (s->ctrl0 & I2C_CTRL0_SFTRST) {
            stmp3770_i2c_reset(DEVICE(s));
            break;
        }
        bool enabled = stmp3770_i2c_enabled(s);
        if (enabled != was_enabled)
            stmp3770_i2c_set_clock_gate(s, enabled);
        if ((s->ctrl0 & I2C_CTRL0_RUN) && enabled && !s->data_engine_busy) {
            s->data_engine_busy = true;
            s->xfer_count = stmp3770_i2c_get_xfer_count(s);
            s->current_is_recv = !(s->ctrl0 & I2C_CTRL0_DIRECTION);
        }
        stmp3770_i2c_update_debug0_state(s);
        if (enabled) {
            stmp3770_i2c_process(s);
            /* A CPU-started engine or a newly enabled clock can expose a
             * FIFO request without there being any pending byte event. */
            stmp3770_dma_request_channel(s->dma, s->dma_channel);
            stmp3770_i2c_process(s);
        }
        break;
    }
    case I2C_TIMING0:
        stmp3770_i2c_apply_sct(&s->timing0, (uint32_t)value, sct, 0x03FF03FF);
        break;
    case I2C_TIMING1:
        stmp3770_i2c_apply_sct(&s->timing1, (uint32_t)value, sct, 0x03FF03FF);
        break;
    case I2C_TIMING2:
        stmp3770_i2c_apply_sct(&s->timing2, (uint32_t)value, sct, 0x03FF03FF);
        break;
    case I2C_CTRL1:
        stmp3770_i2c_apply_sct(&s->ctrl1, (uint32_t)value, sct, I2C_CTRL1_RW_MASK);
        stmp3770_i2c_update_irq(s);
        break;
    case I2C_DATA:
        if (sct == 0) {
            if (!stmp3770_i2c_enabled(s)) {
                s->data = (uint32_t)value;
            } else {
                unsigned int i;

                for (i = 0; i < size; i++) {
                    stmp3770_i2c_fifo_push(s, (value >> (i * 8)) & 0xFF);
                }
                s->data = (uint32_t)value;
                stmp3770_i2c_process(s);
            }
        }
        break;
    case I2C_DEBUG0:
        stmp3770_i2c_apply_sct(&s->debug0, (uint32_t)value, sct, 0x1C000800);
        break;
    case I2C_DEBUG1:
        stmp3770_i2c_apply_sct(&s->debug1, (uint32_t)value, sct, 0x0000073F);
        stmp3770_i2c_update_local_slave_test(s);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-i2c: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
        break;
    }
}

static const MemoryRegionOps stmp3770_i2c_ops = {
    .read = stmp3770_i2c_read,
    .write = stmp3770_i2c_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void stmp3770_i2c_init(Object* obj) {
    STMP3770I2CState* s = STMP3770_I2C(obj);
    SysBusDevice* sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &stmp3770_i2c_ops, s, TYPE_STMP3770_I2C, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq_error);

    s->bus = i2c_init_bus(DEVICE(obj), "i2c");
    s->xfer_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, stmp3770_i2c_xfer_cb, s);
    s->bus_free_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, stmp3770_i2c_bus_free_cb, s);
    s->xfer_timer_active = false;
    s->bus_free_timer_active = false;
}

static void stmp3770_i2c_instance_finalize(Object* obj) {
    STMP3770I2CState* s = STMP3770_I2C(obj);

    if (s->xfer_timer) {
        timer_free(s->xfer_timer);
        s->xfer_timer = NULL;
    }
    if (s->bus_free_timer) {
        timer_free(s->bus_free_timer);
        s->bus_free_timer = NULL;
    }
}

static void stmp3770_i2c_dma_completion(STMP3770DMAState* dma, int channel, void* opaque) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);

    s->dma_wait4endcmd = true;
    if (!(s->ctrl0 & I2C_CTRL0_RUN)) {
        s->dma_wait4endcmd = false;
        stmp3770_dma_complete_channel_command(dma, channel);
    }
}

static int stmp3770_i2c_dma_handler(STMP3770DMAState* dma, int channel, STMP3770DMAEvent event,
                                    void* buf, size_t len, void* opaque) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);
    size_t i;

    if (event == STMP3770_DMA_EVENT_PIO) {
        uint32_t* pio = (uint32_t*)buf;

        if (len >= sizeof(uint32_t)) {
            stmp3770_i2c_write(s, I2C_CTRL0, pio[0], 4);
        }
        return (int)len;
    }

    if (event == STMP3770_DMA_EVENT_DATA_WRITE) {
        const uint8_t* src = (const uint8_t*)buf;

        for (i = 0; i < len; i++) {
            if (!stmp3770_i2c_fifo_push(s, src[i])) {
                break;
            }
            stmp3770_i2c_process(s);
        }
        return (int)i;
    }

    if (event == STMP3770_DMA_EVENT_DATA_READ) {
        uint8_t* dst = (uint8_t*)buf;

        for (i = 0; i < len; i++) {
            uint8_t byte;

            if (s->fifo_count == 0) {
                stmp3770_i2c_process(s);
            }
            if (!stmp3770_i2c_fifo_pop(s, &byte)) {
                break;
            }
            dst[i] = byte;
        }
        stmp3770_i2c_process(s);
        return (int)i;
    }

    return 0;
}

/* Requests reflect FIFO capacity/occupancy and the peripheral count.
 * Final RX bytes are serviceable after RUN clears, even below threshold. */
static size_t stmp3770_i2c_dma_request(void* opaque, bool to_memory) {
    STMP3770I2CState* s = STMP3770_I2C(opaque);
    if (!stmp3770_i2c_enabled(s))
        return 0;
    if (to_memory)
        return !s->data_engine_busy || s->fifo_count >= I2C_FIFO_THRESHOLD ? s->fifo_count : 0;
    if (!s->data_engine_busy || s->fifo_count > I2C_FIFO_THRESHOLD ||
        s->xfer_count <= s->fifo_count)
        return 0;
    return MIN(I2C_FIFO_DEPTH - s->fifo_count, s->xfer_count - s->fifo_count);
}

void stmp3770_i2c_set_dma(STMP3770I2CState* s, STMP3770DMAState* dma, int channel) {
    s->dma = dma;
    s->dma_channel = channel;

    if (!dma) {
        return;
    }

    stmp3770_dma_set_channel_handler(dma, channel, stmp3770_i2c_dma_handler, s);
    stmp3770_dma_set_channel_request(dma, channel, stmp3770_i2c_dma_request);
    stmp3770_dma_set_channel_completion_callback(dma, channel, stmp3770_i2c_dma_completion, s);
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static bool copy_i2c_state(DeviceState* target, const DeviceState* source) {
    STMP3770I2CState* dst = (STMP3770I2CState*)target;
    const STMP3770I2CState* src = (const STMP3770I2CState*)source;
    dst->ctrl0 = src->ctrl0;
    dst->ctrl1 = src->ctrl1;
    dst->timing0 = src->timing0;
    dst->timing1 = src->timing1;
    dst->timing2 = src->timing2;
    dst->data = src->data;
    dst->debug0 = src->debug0;
    dst->debug1 = src->debug1;
    memcpy(dst->fifo, src->fifo, sizeof(dst->fifo));
    dst->fifo_count = src->fifo_count;
    dst->fifo_rptr = src->fifo_rptr;
    dst->fifo_wptr = src->fifo_wptr;
    dst->xfer_count = src->xfer_count;
    dst->data_engine_busy = src->data_engine_busy;
    dst->dma_wait4endcmd = src->dma_wait4endcmd;
    dst->xfer_timer_active = src->xfer_timer_active;
    dst->bus_free_timer_active = src->bus_free_timer_active;
    dst->xfer_gate_remaining = src->xfer_gate_remaining;
    dst->bus_free_gate_remaining = src->bus_free_gate_remaining;
    dst->bus_busy = src->bus_busy;
    dst->bus_free_irq_pending = src->bus_free_irq_pending;
    dst->last_addr = src->last_addr;
    dst->current_addr = src->current_addr;
    dst->current_is_recv = src->current_is_recv;
    dst->ack_error = src->ack_error;
    dst->slave_found = src->slave_found;
    dst->slave_searching = src->slave_searching;
    dst->slave_busy = src->slave_busy;
    dst->slave_hold_clk = src->slave_hold_clk;
    dst->slave_state = src->slave_state;
    dst->rcvd_slave_addr = src->rcvd_slave_addr;
    dst->slave_addr_eq_zero = src->slave_addr_eq_zero;
    dst->dma_channel = src->dma_channel;
    if (!dst->bus || !src->bus)
        return false;
    *dst->bus = *src->bus;
    return true;
}

const NativeDeviceType native_type_stmp3770_i2c = {
    .name = TYPE_STMP3770_I2C,
    .bytes = sizeof(STMP3770I2CState),
    .init = stmp3770_i2c_init,
    .defaults = NULL,
    .realize = NULL,
    .reset = stmp3770_i2c_reset,
    .finalize = stmp3770_i2c_instance_finalize,
    .unrealize = NULL,
    .copy_state = copy_i2c_state,
};
