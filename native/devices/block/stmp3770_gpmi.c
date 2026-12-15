/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "device_state.h"
#include "aspem_platform.h"
/*
 * STMP3770 GPMI (General Purpose Memory Interface) NAND controller
 *
 * Based on STMP3770 Reference Manual Chapter 13
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "hw/block/stmp3770_gpmi.h"
#include "aspem/ecc4.h"
#include "hw/stmp3770_profile.h"

#define GPMI_VERSION_VALUE 0x02000000

/* Default NAND geometry (2K page + 64B OOB, 64 pages/block, 1024 blocks) */
#define DEFAULT_PAGE_SIZE 2048
#define DEFAULT_PAGES_PER_BLOCK 64
#define DEFAULT_NUM_BLOCKS 1024
#define DEFAULT_OOB_SIZE 64
#define DEFAULT_PAGE_BUF_SIZE (DEFAULT_PAGE_SIZE + DEFAULT_OOB_SIZE)

static const uint8_t gpmi_appended_oob_magic[16] = "STMP3770GPMIOOB1";

/* Explicit offline device profile. Legacy behavior remains the default.
 * Samsung K9F1G08U0D Rev1.1: one 128MiB die, 2KiB+64B pages,
 * 64 pages/block, 1024 blocks, ID EC F1 00 95 40.
 * Hynix H27U1G8F2B Rev1.2 has the same geometry and address cycles;
 * its observed eight-byte READ ID is AD F1 00 1D AD F1 00 1D.
 * Both profiles expose only CS0. Physical ECC4 backing is independently
 * selected by the machine constructor, not inferred from the NAND ID.
 */
static bool gpmi_nand_present_at(const STMP3770GPMIState* s, unsigned cs) {
    return !s->single_chip_profile || cs == 0;
}
static bool gpmi_nand_selected_present(STMP3770GPMIState* s) {
    unsigned cs = (s->ctrl0 >> GPMI_CTRL0_CS_SHIFT) & GPMI_CTRL0_CS_MASK;
    return gpmi_nand_present_at(s, cs);
}
static bool gpmi_nand_busy(const STMP3770GPMIState* s) {
    return s->nand_operation != NAND_OP_IDLE;
}

static uint8_t gpmi_nand_ready_status(STMP3770GPMIState* s) {
    return s->single_chip_profile && !s->hynix_profile ? 0xC0 : 0xE0;
}

static inline bool gpmi_enabled(STMP3770GPMIState* s) {
    return (s->ctrl0 & (GPMI_CTRL0_SFTRST | GPMI_CTRL0_CLKGATE)) == 0;
}

static void gpmi_apply_sct(uint32_t* reg, uint32_t value, int sct) {
    switch (sct) {
    case 0:
        *reg = value;
        break;
    case 1:
        *reg |= value;
        break;
    case 2:
        *reg &= ~value;
        break;
    case 3:
        *reg ^= value;
        break;
    }
}

static void gpmi_update_irq(STMP3770GPMIState* s);

static bool gpmi_ready_active(STMP3770GPMIState* s, unsigned int cs) {
    bool level;

    if (cs >= STMP3770_GPMI_NUM_CS) {
        return false;
    }

    /* Open-drain R/B#: external input and internal chip busy combine.
     * Legacy CS aliases share one synthetic medium and one operation. */
    level = s->ready_state[cs] != 0 && !(gpmi_nand_present_at(s, cs) && gpmi_nand_busy(s));
    if (cs < 2 && !(s->ctrl1 & GPMI_CTRL1_ATA_IRQRDY_POLARITY)) {
        level = !level;
    }
    return level;
}

static void gpmi_update_ready_view(STMP3770GPMIState* s, unsigned int cs) {
    uint32_t bit;

    if (cs >= STMP3770_GPMI_NUM_CS) {
        return;
    }

    bit = 1U << (GPMI_DEBUG_READY_SHIFT + cs);
    if (gpmi_ready_active(s, cs)) {
        s->debug |= bit;
    } else {
        s->debug &= ~bit;
    }
}

static void gpmi_update_ready_views(STMP3770GPMIState* s) {
    unsigned int cs;

    for (cs = 0; cs < STMP3770_GPMI_NUM_CS; cs++) {
        gpmi_update_ready_view(s, cs);
    }
}

static void gpmi_update_busy(STMP3770GPMIState* s) {
    unsigned int channel;
    bool pending = false;

    for (channel = 0; channel < STMP3770_GPMI_NUM_CS; channel++) {
        if (s->wait[channel].pending) {
            pending = true;
            break;
        }
    }

    if (pending || (s->ctrl0 & GPMI_CTRL0_RUN)) {
        s->debug |= GPMI_DEBUG_BUSY;
    } else {
        s->debug &= ~GPMI_DEBUG_BUSY;
    }
}

/* TIMING1 counts GPMI_CLK input cycles, in groups of 4096.
 * Use the platform's phase-preserving timer, not a fixed ns deadline.
 * A local or source clock gate pauses the remaining input cycles. */
static uint32_t gpmi_wait_clock(const STMP3770GPMIState* s) {
    return (s->ctrl0 & (GPMI_CTRL0_SFTRST | GPMI_CTRL0_CLKGATE)) ? 0 : s->gpmi_clk_hz;
}
static void gpmi_cancel_wait_timer(STMP3770GPMIState* s, unsigned int channel) {
    if (channel < STMP3770_GPMI_NUM_CS && s->wait_timer[channel])
        ptimer_stop(s->wait_timer[channel]);
}
static void gpmi_schedule_wait_timer(STMP3770GPMIState* s, unsigned int channel) {
    if (channel >= STMP3770_GPMI_NUM_CS || !s->wait[channel].pending)
        return;
    ptimer_state* timer = s->wait_timer[channel];
    uint32_t cycles = (s->timing1 >> 16) * 4096u;
    ptimer_transaction_begin(timer);
    ptimer_stop(timer);
    ptimer_set_freq(timer, gpmi_wait_clock(s));
    ptimer_set_limit(timer, cycles, 1);
    if (cycles)
        ptimer_run(timer, 1);
    ptimer_transaction_commit(timer);
}
static void gpmi_retime_waits(STMP3770GPMIState* s) {
    for (unsigned i = 0; i < STMP3770_GPMI_NUM_CS; ++i)
        if (s->wait[i].pending)
            ptimer_set_freq(s->wait_timer[i], gpmi_wait_clock(s));
}

/* Only the descriptor which initiated WAIT_FOR_READY can consume its
 * eventual END. Reset/reload invalidates that association even if the
 * new descriptor happens to occupy the same guest address. */
static bool gpmi_wait_owns_dma(const STMP3770GPMIState* s, const STMP3770GPMIWaitState* w, int ch) {
    return s->dma && ch >= 0 && ch < STMP3770_DMA_NUM_CHANNELS && w->dma_channel == ch &&
           w->dma_generation == s->dma->ch[ch].generation;
}

static void gpmi_complete_wait_for_ready(STMP3770GPMIState* s, unsigned int channel, bool timeout) {
    STMP3770GPMIWaitState* wait;
    unsigned int cs;
    int dma_channel;

    if (channel >= STMP3770_GPMI_NUM_CS) {
        return;
    }

    wait = &s->wait[channel];
    if (!wait->pending) {
        return;
    }

    cs = wait->cs;
    dma_channel = wait->dma_channel;

    wait->pending = false;
    wait->timeout = timeout;
    gpmi_cancel_wait_timer(s, channel);
    /* Controller WAIT is independent of the external NAND protocol. */
    s->ctrl0 &= ~GPMI_CTRL0_RUN;

    if (timeout) {
        s->ctrl1 |= GPMI_CTRL1_TIMEOUT_IRQ;
        s->stat |= 1U << cs;
        s->stat |= 1U << (GPMI_STAT_RDY_TIMEOUT_SHIFT + cs);
        s->debug |= 1U << (GPMI_DEBUG_SENSE_SHIFT + channel);
    } else {
        s->stat &= ~(1U << cs);
        s->stat &= ~(1U << (GPMI_STAT_RDY_TIMEOUT_SHIFT + cs));
        s->debug &= ~(1U << (GPMI_DEBUG_SENSE_SHIFT + channel));
    }

    s->debug ^= 1U << (GPMI_DEBUG_WAIT_END_SHIFT + channel);
    s->debug ^= 1U << (GPMI_DEBUG_CMD_END_SHIFT + channel);
    gpmi_update_busy(s);
    gpmi_update_irq(s);

    bool signal_dma = wait->dma_blocked && gpmi_wait_owns_dma(s, wait, dma_channel);
    wait->dma_blocked = false;
    wait->dma_channel = -1;
    wait->dma_generation = 0;
    if (signal_dma)
        stmp3770_dma_complete_channel_command(s->dma, dma_channel);
}

static void gpmi_check_wait_ready(STMP3770GPMIState* s, unsigned int cs) {
    unsigned int channel;

    if (!gpmi_wait_clock(s) || !gpmi_ready_active(s, cs)) {
        return;
    }

    for (channel = 0; channel < STMP3770_GPMI_NUM_CS; channel++) {
        if (s->wait[channel].pending && s->wait[channel].cs == cs && gpmi_wait_clock(s) &&
            gpmi_ready_active(s, cs)) {
            gpmi_complete_wait_for_ready(s, channel, false);
        }
    }
}

static void gpmi_check_abort_requests(STMP3770GPMIState* s) {
    unsigned int channel;
    uint32_t abort_mask = (s->ctrl1 & GPMI_CTRL1_ABORT_WAIT_FOR_READY_MASK) >> 4;

    for (channel = 0; channel < STMP3770_GPMI_NUM_CS; channel++) {
        if ((abort_mask & (1U << channel)) && s->wait[channel].pending) {
            gpmi_complete_wait_for_ready(s, channel, false);
        }
    }
}

static void gpmi_start_wait_for_ready(STMP3770GPMIState* s, unsigned int cs, unsigned int channel) {
    STMP3770GPMIWaitState* wait;

    if (cs >= STMP3770_GPMI_NUM_CS || channel >= STMP3770_GPMI_NUM_CS) {
        return;
    }

    wait = &s->wait[channel];
    gpmi_cancel_wait_timer(s, channel);
    wait->pending = true;
    wait->timeout = false;
    wait->dma_blocked = false;
    wait->cs = cs;
    wait->dma_channel =
        s->active_dma_channel >= 0 ? s->dma_channel_base + s->active_dma_channel : -1;
    wait->dma_generation =
        wait->dma_channel >= 0 && s->dma ? s->dma->ch[wait->dma_channel].generation : 0;
    gpmi_update_busy(s);

    if (gpmi_wait_clock(s) && gpmi_ready_active(s, cs)) {
        gpmi_complete_wait_for_ready(s, channel, false);
        return;
    }

    gpmi_check_abort_requests(s);
    if (wait->pending) {
        gpmi_schedule_wait_timer(s, channel);
    }
}

static void gpmi_update_irq(STMP3770GPMIState* s) {
    bool pending = false;

    /* Only DEV_IRQ and TIMEOUT_IRQ are routed to the GPMI top-level IRQ */
    if ((s->ctrl0 & GPMI_CTRL0_DEV_IRQ_EN) && (s->ctrl1 & GPMI_CTRL1_DEV_IRQ)) {
        pending = true;
    }
    if ((s->ctrl0 & GPMI_CTRL0_TIME_IRQ_EN) && (s->ctrl1 & GPMI_CTRL1_TIMEOUT_IRQ)) {
        pending = true;
    }

    qemu_set_irq(s->irq, pending);
}

static void gpmi_set_compare_result(STMP3770GPMIState* s, unsigned int cs, unsigned int channel,
                                    bool failed) {
    uint32_t device_bit = 1U << cs;
    uint32_t sense_bit = 1U << (GPMI_DEBUG_SENSE_SHIFT + channel);

    if (failed) {
        s->stat |= device_bit;
        s->debug |= sense_bit;
    } else {
        s->stat &= ~device_bit;
        s->debug &= ~sense_bit;
    }
}

static void gpmi_update_fifo_status(STMP3770GPMIState* s) {
    s->stat &= ~(GPMI_STAT_FIFO_EMPTY | GPMI_STAT_FIFO_FULL);
    if (s->fifo_count == 0) {
        s->stat |= GPMI_STAT_FIFO_EMPTY;
    }
    if (s->fifo_count == ARRAY_SIZE(s->data_fifo)) {
        s->stat |= GPMI_STAT_FIFO_FULL;
    }
}

static void gpmi_fifo_clear(STMP3770GPMIState* s) {
    s->fifo_count = 0;
    memset(s->data_fifo, 0, sizeof(s->data_fifo));
    gpmi_update_fifo_status(s);
}

static bool gpmi_fifo_push_byte(STMP3770GPMIState* s, uint8_t value) {
    if (s->fifo_count == ARRAY_SIZE(s->data_fifo)) {
        gpmi_update_fifo_status(s);
        return false;
    }

    s->data_fifo[s->fifo_count++] = value;
    gpmi_update_fifo_status(s);
    return true;
}

static bool gpmi_fifo_pop_byte(STMP3770GPMIState* s, uint8_t* value) {
    if (s->fifo_count == 0) {
        gpmi_update_fifo_status(s);
        return false;
    }

    *value = s->data_fifo[0];
    memmove(&s->data_fifo[0], &s->data_fifo[1], (s->fifo_count - 1) * sizeof(s->data_fifo[0]));
    s->fifo_count--;
    gpmi_update_fifo_status(s);
    return true;
}

static bool gpmi_data_access_is_valid(STMP3770GPMIState* s, unsigned size) {
    if (s->ctrl0 & GPMI_CTRL0_WORD_LENGTH) {
        return size >= 1 && size <= 4;
    }

    return size == 2;
}

static uint32_t gpmi_data_read(STMP3770GPMIState* s, unsigned size) {
    uint32_t value = 0;
    unsigned i;
    int64_t t0 = EMU_PROF_TIME_START();

    for (i = 0; i < size; i++) {
        uint8_t byte = 0xFF;

        gpmi_fifo_pop_byte(s, &byte);
        value |= (uint32_t)byte << (i * 8);
    }

    EMU_PROF_INC(EMU_PROF_GPMI_DATA);
    EMU_PROF_TIME_END(EMU_PROF_GPMI_DATA, t0);
    return value;
}

static void gpmi_data_write(STMP3770GPMIState* s, uint32_t value, unsigned size) {
    unsigned i;
    int64_t t0 = EMU_PROF_TIME_START();

    for (i = 0; i < size; i++) {
        gpmi_fifo_push_byte(s, value >> (i * 8));
    }

    EMU_PROF_INC(EMU_PROF_GPMI_DATA);
    EMU_PROF_TIME_END(EMU_PROF_GPMI_DATA, t0);
}

static void gpmi_write_ctrl1(STMP3770GPMIState* s, uint32_t value, int sct) {
    unsigned int cs;

    switch (sct) {
    case 0:
        /* DEV_IRQ and TIMEOUT_IRQ are hardware status bits with W0C access. */
        s->ctrl1 &= value | ~GPMI_CTRL1_IRQ_MASK;
        s->ctrl1 = (s->ctrl1 & GPMI_CTRL1_IRQ_MASK) | (value & GPMI_CTRL1_CONFIG_MASK);
        break;
    case 1:
        s->ctrl1 |= value & GPMI_CTRL1_CONFIG_MASK;
        break;
    case 2:
        s->ctrl1 &= ~(value & (GPMI_CTRL1_CONFIG_MASK | GPMI_CTRL1_IRQ_MASK));
        break;
    case 3:
        s->ctrl1 ^= value & GPMI_CTRL1_CONFIG_MASK;
        break;
    }

    gpmi_update_ready_views(s);
    for (cs = 0; cs < STMP3770_GPMI_NUM_CS; cs++) {
        gpmi_check_wait_ready(s, cs);
    }
    gpmi_check_abort_requests(s);
    gpmi_update_irq(s);
}

static void gpmi_wait_timer_cb(void* opaque) {
    STMP3770GPMITimerCtx* ctx = opaque;
    int64_t t0 = EMU_PROF_TIME_START();

    gpmi_complete_wait_for_ready(ctx->s, ctx->channel, true);

    EMU_PROF_INC(EMU_PROF_GPMI_WAIT);
    EMU_PROF_TIME_END(EMU_PROF_GPMI_WAIT, t0);
}

static void stmp3770_gpmi_rdy_busy_set(void* opaque, int n, int level) {
    STMP3770GPMIState* s = STMP3770_GPMI(opaque);

    if (n < 0 || n >= STMP3770_GPMI_NUM_CS) {
        return;
    }

    s->ready_state[n] = !!level;
    gpmi_update_ready_view(s, n);
    gpmi_check_wait_ready(s, n);
}

static void bch_throttle_delay(STMP3770BCHState* bch) {
    uint32_t throttle_cycles = (bch->ctrl & BCH_CTRL_THROTTLE_MASK) >> 24;

    if (throttle_cycles == 0 || bch->hclk_hz == 0) {
        return;
    }

    /* Advance virtual time by throttle_cycles HCLK periods. */
    uint64_t delay_ns = (uint64_t)throttle_cycles * NANOSECONDS_PER_SECOND;
    delay_ns = (delay_ns + bch->hclk_hz - 1) / bch->hclk_hz;
    qemu_clock_advance_virtual_time(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + delay_ns);
}

static void bch_update_irq(STMP3770BCHState* s) {
    bool pending =
        ((s->ctrl & BCH_CTRL_COMPLETE_IRQ) && (s->ctrl & BCH_CTRL_COMPLETE_IRQ_EN)) ||
        ((s->ctrl & BCH_CTRL_DEBUG_STALL_IRQ) && (s->ctrl & BCH_CTRL_DEBUG_STALL_IRQ_EN)) ||
        ((s->ctrl & BCH_CTRL_DEBUG_WRITE_IRQ) && (s->ctrl & BCH_CTRL_DEBUG_WRITE_IRQ_EN)) ||
        (s->ctrl & BCH_CTRL_BM_ERROR_IRQ);
    qemu_set_irq(s->irq, pending);
}

/*
 * Progress callback: log NAND operation progress to stderr so the user can
 * monitor FTL initialisation (dhara journal scan) without modifying firmware.
 */
static void gpmi_log_progress(STMP3770GPMIState* s, const char* op, uint32_t row) {
    uint64_t cnt = s->page_read_cnt + s->page_write_cnt + s->block_erase_cnt;

    /*
     * Log the first few operations and every 256th thereafter.
     * The first two operations report the total page count so the user can
     * estimate how long a full scan will take.
     */
    if (cnt <= 64 || (cnt & 255) == 0) {
        fprintf(stderr,
                "emu-gpmi: [%7" PRIu64 " rd / %7" PRIu64 " wr / %5" PRIu64 " er] "
                "%s row=%u\n",
                s->page_read_cnt, s->page_write_cnt, s->block_erase_cnt, op, row);
    }
}

/*
 * Simulate an ECC8 read completion: copy the page data and metadata into the
 * guest buffers pointed to by GPMI_PAYLOAD/GPMI_AUXILIARY, write the aux
 * status byte, and raise the BCH completion interrupt.
 */
static void gpmi_bch_complete_read(STMP3770GPMIState* s, bool nand_read_ok) {
    STMP3770BCHState* bch = s->bch;
    uint32_t buffer_mask;
    uint32_t status0;
    uint32_t status1 = BCH_STATUS1_NOT_CHECKED;
    unsigned int cs;
    unsigned int block;
    bool bus_error = false;
    bool first_transfer = true;
    uint8_t erased[512], decoded[ASPEM_ECC4_LOGICAL_PAGE];
    uint8_t block_status[ASPEM_ECC4_BLOCKS] = {0};
    const uint8_t* data = s->page_buf;
    int64_t t0 = EMU_PROF_TIME_START();

    memset(erased, 0xFF, sizeof(erased));

    if (!bch || (bch->ctrl & (BCH_CTRL_SFTRST | BCH_CTRL_CLKGATE | BCH_CTRL_AHBM_SFTRST |
                              BCH_CTRL_COMPLETE_IRQ))) {
        goto gpmi_bch_out;
    }

    buffer_mask = s->eccctrl & GPMI_ECCCTRL_BUFFER_MASK_MASK;
    /* The selected physical geometry contains nine parity bytes per
     * codeword. Do not silently apply ECC4 to an ECC8 request. */
    if (s->physical_ecc4 &&
        (s->eccctrl & (GPMI_ECC_CMD_DECODE_8_BIT << GPMI_ECCCTRL_ECC_CMD_SHIFT)))
        nand_read_ok = false;
    if (s->physical_ecc4 && nand_read_ok) {
        aspem_ecc4_decode_page(s->page_buf, decoded, block_status);
        data = decoded;
    } else if (!nand_read_ok) {
        memset(block_status, ASPEM_ECC4_UNCORRECTABLE, sizeof(block_status));
    }
    for (block = 0; block < 8; block++) {
        if ((buffer_mask & (1U << block)) && s->payload) {
            if (!first_transfer) {
                bch_throttle_delay(bch);
            }
            if (address_space_write(
                    &address_space_memory, s->payload + block * 512, MEMTXATTRS_UNSPECIFIED,
                    nand_read_ok && block < s->page_size / 512 ? data + block * 512 : erased,
                    512) != MEMTX_OK) {
                bus_error = true;
            }
            first_transfer = false;
            if (bch->ctrl & BCH_CTRL_DEBUG_WRITE_IRQ_EN) {
                bch->ctrl |= BCH_CTRL_DEBUG_WRITE_IRQ;
            }
            if (bch->ctrl & BCH_CTRL_DEBUG_STALL_IRQ_EN) {
                bch->ctrl |= BCH_CTRL_DEBUG_STALL_IRQ;
            }
        }
    }
    if ((buffer_mask & (1U << 8)) && s->auxiliary) {
        uint8_t aux_meta[19];
        memset(aux_meta, 0xFF, sizeof(aux_meta));
        if (nand_read_ok && s->page_buf_size > s->page_size) {
            memcpy(aux_meta, data + s->page_size,
                   MIN(sizeof(aux_meta), s->page_buf_size - s->page_size));
        }
        if (!first_transfer) {
            bch_throttle_delay(bch);
        }
        if (address_space_write(&address_space_memory, s->auxiliary, MEMTXATTRS_UNSPECIFIED,
                                aux_meta, sizeof(aux_meta)) != MEMTX_OK) {
            bus_error = true;
        }
        first_transfer = false;
        if (bch->ctrl & BCH_CTRL_DEBUG_WRITE_IRQ_EN) {
            bch->ctrl |= BCH_CTRL_DEBUG_WRITE_IRQ;
        }

        /* Legacy decoded fixtures expect a status byte overlaid at 16.
         * The physical ECC4 path preserves the 19 metadata bytes; ECC8
         * STATUS0 and STATUS1 carry the correction results. */
        if (!s->physical_ecc4) {
            uint8_t status = nand_read_ok ? 0x00 : 0x0E;
            if (!first_transfer) {
                bch_throttle_delay(bch);
            }
            if (address_space_write(&address_space_memory, s->auxiliary + 16,
                                    MEMTXATTRS_UNSPECIFIED, &status, 1) != MEMTX_OK) {
                bus_error = true;
            }
        }
        if (bch->ctrl & BCH_CTRL_DEBUG_WRITE_IRQ_EN) {
            bch->ctrl |= BCH_CTRL_DEBUG_WRITE_IRQ;
        }
    }

    cs = (s->ctrl0 >> GPMI_CTRL0_CS_SHIFT) & GPMI_CTRL0_CS_MASK;
    status0 = BCH_STATUS0_PRESENT_MASK |
              ((s->eccctrl >> GPMI_ECCCTRL_HANDLE_SHIFT) & BCH_STATUS0_HANDLE_MASK)
                  << BCH_STATUS0_HANDLE_SHIFT |
              cs;
    if (buffer_mask & (1U << 8)) {
        status0 |= (uint32_t)block_status[4] << BCH_STATUS0_STATUS_AUX_SHIFT;
    } else {
        status0 |= 0xCU << BCH_STATUS0_STATUS_AUX_SHIFT;
    }
    bool any = false, all_erased = true;
    for (block = 0; block < 9; ++block) {
        if (!(buffer_mask & (1U << block)))
            continue;
        unsigned result = block == 8  ? block_status[4]
                          : block < 4 ? block_status[block]
                                      : ASPEM_ECC4_UNCORRECTABLE;
        if (block < 8) {
            status1 &= ~(0xFU << (block * 4));
            status1 |= (uint32_t)result << (block * 4);
        }
        if (result == ASPEM_ECC4_UNCORRECTABLE)
            status0 |= BCH_STATUS0_UNCORRECTABLE;
        else if (result > 0 && result <= 4)
            status0 |= BCH_STATUS0_CORRECTED;
        any = true;
        all_erased &= result == ASPEM_ECC4_ERASED;
    }
    if (any && all_erased)
        status0 |= BCH_STATUS0_ALLONES;

    if (bus_error) {
        bch->ctrl |= BCH_CTRL_BM_ERROR_IRQ;
    }
    bch->status0 = status0;
    bch->status1 = status1;
    bch->ctrl |= BCH_CTRL_COMPLETE_IRQ;
    bch_update_irq(bch);

    s->ecc_complete_cnt++;
    s->page_read_cnt++;
    gpmi_log_progress(s, "ECC-read", s->nand_row);

gpmi_bch_out:
    EMU_PROF_INC(EMU_PROF_GPMI_TRANSFER);
    EMU_PROF_TIME_END(EMU_PROF_GPMI_TRANSFER, t0);
}

static void gpmi_nand_reset_state(STMP3770GPMIState* s) {
    timer_del(s->nand_timer);
    s->nand_operation = NAND_OP_IDLE;
    s->nand_status_mode = false;
    s->nand_read_valid = false;
    s->nand_state = NAND_STATE_IDLE;
    s->nand_cmd = 0;
    s->nand_status = gpmi_nand_ready_status(s);
    s->nand_addr = 0;
    s->nand_addr_cycles = 0;
    s->nand_column = 0;
    s->nand_page = 0;
    s->nand_block = 0;
    s->nand_row = 0;
    s->data_count = 0;
    s->data_ptr = 0;
    s->data_dir_write = false;
    s->write_cmd_sent = false;
}

static void gpmi_decode_address(STMP3770GPMIState* s) {
    s->nand_column = s->nand_addr & 0xFFFF;
    s->nand_row = (s->nand_addr >> 16) & 0xFFFF;
    s->nand_page = s->nand_row % s->pages_per_block;
    s->nand_block = s->nand_row / s->pages_per_block;
}

static uint64_t gpmi_total_pages(STMP3770GPMIState* s) {
    return (uint64_t)s->pages_per_block * s->num_blocks;
}

static uint64_t gpmi_data_area_size(STMP3770GPMIState* s) {
    return gpmi_total_pages(s) * s->page_size;
}

static uint64_t gpmi_oob_area_size(STMP3770GPMIState* s) {
    return gpmi_total_pages(s) * s->oob_size;
}

static uint64_t gpmi_interleaved_area_size(STMP3770GPMIState* s) {
    return gpmi_total_pages(s) * s->page_buf_size;
}

static uint64_t gpmi_appended_oob_offset(STMP3770GPMIState* s) {
    return gpmi_data_area_size(s);
}

static uint64_t gpmi_appended_image_size(STMP3770GPMIState* s) {
    return gpmi_data_area_size(s) + gpmi_oob_area_size(s);
}

static bool gpmi_nand_page_offsets(STMP3770GPMIState* s, uint64_t* data_offset,
                                   uint64_t* oob_offset) {
    /* This is the chip's latched array address, not the controller's
     * current CE setting (which may change while the chip is busy). */
    if (s->nand_row >= gpmi_total_pages(s)) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: page %u out of range\n", s->nand_row);
        return false;
    }

    if (s->storage_layout == GPMI_STORAGE_LAYOUT_INTERLEAVED_OOB) {
        *data_offset = (uint64_t)s->nand_row * s->page_buf_size;
        *oob_offset = *data_offset + s->page_size;
    } else {
        *data_offset = (uint64_t)s->nand_row * s->page_size;
        *oob_offset = gpmi_appended_oob_offset(s) + (uint64_t)s->nand_row * s->oob_size;
    }

    if (*data_offset + s->page_size > s->storage_size ||
        *oob_offset + s->oob_size > s->storage_size) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: page %u outside backing storage\n",
                      s->nand_row);
        return false;
    }

    return true;
}

static bool gpmi_nand_load_page(STMP3770GPMIState* s) {
    uint64_t data_offset;
    uint64_t oob_offset;

    if (!s->storage) {
        return false;
    }

    if (!gpmi_nand_page_offsets(s, &data_offset, &oob_offset)) {
        return false;
    }

    memcpy(s->page_buf, s->storage + data_offset, s->page_size);
    memcpy(s->page_buf + s->page_size, s->storage + oob_offset, s->oob_size);
    return true;
}

static bool gpmi_nand_store_page(STMP3770GPMIState* s) {
    uint64_t data_offset;
    uint64_t oob_offset;

    if (!s->storage) {
        return false;
    }

    if (!gpmi_nand_page_offsets(s, &data_offset, &oob_offset)) {
        return false;
    }

    if (s->physical_ecc4 && s->ecc_program) {
        /* The GPMI DMA stream supplies four 512-byte payloads followed by
         * 19 metadata bytes. Encode before applying NAND one-way bits. */
        if (s->ecc_program_unsupported || s->nand_column || s->data_ptr != ASPEM_ECC4_LOGICAL_PAGE)
            return false;
        uint8_t raw[ASPEM_ECC4_RAW_PAGE];
        aspem_ecc4_encode_page(s->page_buf, raw);
        memcpy(s->page_buf, raw, sizeof(raw));
    }
    /* Page programming can only clear bits. Only block erase can restore
     * them to one. Preserve this for data and spare bytes and persist the
     * programmed result, not the requested buffer. Physical mode retains
     * actual parity; decoded mode retains its historical logical backing.
     * Partial-program count limits are not modeled.
     */
    for (unsigned i = 0; i < s->page_size; i++) {
        s->page_buf[i] &= s->storage[data_offset + i];
    }
    for (unsigned i = 0; i < s->oob_size; i++) {
        s->page_buf[s->page_size + i] &= s->storage[oob_offset + i];
    }
    memcpy(s->storage + data_offset, s->page_buf, s->page_size);
    memcpy(s->storage + oob_offset, s->page_buf + s->page_size, s->oob_size);

    if (s->blk) {
        int ret = blk_pwrite(s->blk, data_offset, s->page_size, s->page_buf, 0);
        if (ret < 0) {
            qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to write page %u\n", s->nand_row);
            return false;
        }
        ret = blk_pwrite(s->blk, oob_offset, s->oob_size, s->page_buf + s->page_size, 0);
        if (ret < 0) {
            qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to write OOB %u\n", s->nand_row);
            return false;
        }
    }

    s->page_write_cnt++;
    gpmi_log_progress(s, "write", s->nand_row);
    return true;
}

static bool gpmi_nand_erase_block(STMP3770GPMIState* s) {
    uint64_t data_offset;
    uint64_t data_size;
    uint64_t oob_offset;
    uint64_t erase_oob_size;

    if (!s->storage) {
        return false;
    }
    if (s->nand_block >= s->num_blocks) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: block %u out of range\n", s->nand_block);
        return false;
    }

    if (s->storage_layout == GPMI_STORAGE_LAYOUT_INTERLEAVED_OOB) {
        data_offset = (uint64_t)s->nand_block * s->pages_per_block * s->page_buf_size;
        data_size = (uint64_t)s->pages_per_block * s->page_buf_size;
        oob_offset = 0;
        erase_oob_size = 0;
    } else {
        data_offset = (uint64_t)s->nand_block * s->pages_per_block * s->page_size;
        data_size = (uint64_t)s->pages_per_block * s->page_size;
        oob_offset = gpmi_appended_oob_offset(s) +
                     (uint64_t)s->nand_block * s->pages_per_block * s->oob_size;
        erase_oob_size = (uint64_t)s->pages_per_block * s->oob_size;
    }

    if (data_offset + data_size > s->storage_size ||
        (erase_oob_size && oob_offset + erase_oob_size > s->storage_size)) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: erase block %u outside backing storage\n",
                      s->nand_block);
        return false;
    }

    memset(s->storage + data_offset, 0xFF, data_size);
    if (erase_oob_size) {
        memset(s->storage + oob_offset, 0xFF, erase_oob_size);
    }

    if (s->blk) {
        int ret = blk_pwrite(s->blk, data_offset, data_size, s->storage + data_offset, 0);
        if (ret < 0) {
            qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to erase block %u\n",
                          s->nand_block);
            return false;
        }
        if (erase_oob_size) {
            ret = blk_pwrite(s->blk, oob_offset, erase_oob_size, s->storage + oob_offset, 0);
            if (ret < 0) {
                qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to erase OOB block %u\n",
                              s->nand_block);
                return false;
            }
        }
    }

    return true;
}

static uint64_t gpmi_appended_magic_offset(STMP3770GPMIState* s) {
    return gpmi_appended_image_size(s);
}

static bool gpmi_has_appended_oob_magic(STMP3770GPMIState* s, uint64_t file_size) {
    uint8_t magic[sizeof(gpmi_appended_oob_magic)];
    uint64_t offset = gpmi_appended_magic_offset(s);

    if (!s->blk || file_size < offset + sizeof(magic)) {
        return false;
    }

    if (blk_pread(s->blk, offset, sizeof(magic), magic, 0) < 0) {
        return false;
    }

    return memcmp(magic, gpmi_appended_oob_magic, sizeof(magic)) == 0;
}

static void gpmi_persist_appended_oob_layout(STMP3770GPMIState* s) {
    uint64_t oob_offset = gpmi_appended_oob_offset(s);
    uint64_t oob_size = gpmi_oob_area_size(s);
    uint64_t magic_offset = gpmi_appended_magic_offset(s);
    Error* local_err = NULL;
    int ret;

    if (!s->blk || s->storage_layout != GPMI_STORAGE_LAYOUT_APPENDED_OOB) {
        return;
    }

    ret = blk_truncate(s->blk, magic_offset + sizeof(gpmi_appended_oob_magic), true,
                       PREALLOC_MODE_OFF, 0, &local_err);
    if (ret < 0) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to resize NAND image: %s\n",
                      local_err ? error_get_pretty(local_err) : "unknown");
        if (local_err) {
            error_free(local_err);
        }
        return;
    }

    ret = blk_pwrite(s->blk, oob_offset, oob_size, s->storage + oob_offset, 0);
    if (ret < 0) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to initialise appended OOB\n");
        return;
    }

    ret = blk_pwrite(s->blk, magic_offset, sizeof(gpmi_appended_oob_magic), gpmi_appended_oob_magic,
                     0);
    if (ret < 0) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: failed to write appended OOB marker\n");
        return;
    }

    s->storage_file_size = magic_offset + sizeof(gpmi_appended_oob_magic);
    blk_flush(s->blk);
}

/* H27U1G8F2B rev 1.2 Tables 11-13 and K9F1G08U0D rev 1.1
 * sections 2.8/2.10: deterministic array delays in virtual nanoseconds.
 * Use documented read/reset maxima and typical program/erase values.
 * Legacy is a synthetic alias profile, using the Hynix nominal values.
 * R/B is driven low immediately; sub-cycle tWB/tRR are not modeled. */
static void gpmi_nand_begin(STMP3770GPMIState* s, STMP3770NandOperation op, uint64_t ns) {
    s->nand_operation = op;
    s->nand_status = 0x80;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    timer_mod(s->nand_timer, now <= INT64_MAX - (int64_t)ns ? now + (int64_t)ns : INT64_MAX);
    gpmi_update_ready_views(s);
}

static void gpmi_nand_complete(void* opaque) {
    STMP3770GPMIState* s = STMP3770_GPMI(opaque);
    bool ok = true;
    switch (s->nand_operation) {
    case NAND_OP_READ:
        ok = gpmi_nand_load_page(s);
        s->nand_read_valid = ok;
        s->data_count = s->physical_ecc4 ? s->page_buf_size : s->page_size;
        s->data_ptr = MIN(s->nand_column, s->data_count);
        s->nand_state = ok ? NAND_STATE_DATA_OUT : NAND_STATE_IDLE;
        break;
    case NAND_OP_PROGRAM:
        ok = gpmi_nand_store_page(s);
        s->data_dir_write = false;
        s->nand_state = NAND_STATE_IDLE;
        break;
    case NAND_OP_ERASE:
        ok = gpmi_nand_erase_block(s);
        if (ok) {
            s->block_erase_cnt++;
            gpmi_log_progress(s, "erase", s->nand_block * s->pages_per_block);
        }
        s->nand_state = NAND_STATE_IDLE;
        break;
    case NAND_OP_RESET:
        s->nand_state = NAND_STATE_IDLE;
        break;
    default:
        return;
    }
    s->nand_operation = NAND_OP_IDLE;
    s->nand_status = gpmi_nand_ready_status(s) | (ok ? 0 : 1);
    gpmi_update_ready_views(s);
    for (unsigned cs = 0; cs < STMP3770_GPMI_NUM_CS; ++cs)
        gpmi_check_wait_ready(s, cs);
}

static void gpmi_nand_command(STMP3770GPMIState* s, uint8_t cmd) {
    if (!gpmi_nand_selected_present(s))
        return;
    if (cmd == NAND_CMD_STATUS) {
        /* Polling the command register cannot overwrite the latched row,
         * buffered program data, or in-flight array operation. */
        s->nand_status_mode = true;
        return;
    }
    if (cmd == NAND_CMD_RESET) {
        STMP3770NandOperation old = s->nand_operation;
        if (old == NAND_OP_RESET && s->hynix_profile)
            return;
        uint64_t delay = old == NAND_OP_ERASE ? 500000 : old == NAND_OP_PROGRAM ? 10000 : 5000;
        /* Deterministic atomic-at-completion abstraction: aborted
         * operations have not committed media bytes. Real cells may be
         * partly programmed/erased; do not claim power-loss fidelity. */
        gpmi_nand_reset_state(s);
        gpmi_nand_begin(s, NAND_OP_RESET, delay);
        return;
    }
    if (gpmi_nand_busy(s))
        return; /* Only status and reset are accepted while busy. */

    bool resume_read = cmd == NAND_CMD_READ_1ST && s->nand_status_mode && s->nand_read_valid;
    s->nand_status_mode = false;
    s->nand_read_valid = resume_read;
    s->nand_cmd = cmd;
    s->nand_addr = 0;
    s->nand_addr_cycles = 0;

    switch (cmd) {
    case NAND_CMD_READ_ID:
    case NAND_CMD_READ_1ST:
    case NAND_CMD_PROGRAM_1ST:
    case NAND_CMD_ERASE_1ST:
        s->nand_state = NAND_STATE_ADDR;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "stmp3770-gpmi: unimplemented NAND command 0x%02x\n", cmd);
        s->nand_state = NAND_STATE_IDLE;
        break;
    }
}

static void gpmi_nand_address(STMP3770GPMIState* s, uint8_t addr) {
    if (!gpmi_nand_selected_present(s) || gpmi_nand_busy(s) || s->nand_status_mode)
        return;
    if (s->nand_cmd == NAND_CMD_READ_1ST && s->nand_addr_cycles == 0)
        s->nand_read_valid = false;
    if (s->single_chip_profile && s->nand_cmd == NAND_CMD_ERASE_1ST && s->nand_addr_cycles >= 2) {
        /* Both explicit 1Gbit SLC profiles use two erase row cycles. */
        return;
    }
    if (s->single_chip_profile && s->nand_addr_cycles >= 4) {
        /* Both explicit SLC profiles use four total address cycles. */
        return;
    }
    if (s->nand_addr_cycles < 4) {
        s->nand_addr |= (uint32_t)addr << (s->nand_addr_cycles * 8);
    }
    s->nand_addr_cycles++;

    switch (s->nand_cmd) {
    case NAND_CMD_READ_ID:
        /* Address 0x00 is sent once, then switch to data input */
        s->nand_state = NAND_STATE_DATA_OUT;
        s->data_count = 6; /* 6 bytes ID (firmware reads byte 4 for geometry) */
        s->data_ptr = 0;
        break;

    case NAND_CMD_READ_1ST:
        /*
         * This board has 64K pages total, so two row cycles are sufficient.
         * Some firmware still sends a fifth zero row byte; keep accepting it.
         */
        if (s->nand_addr_cycles >= 4) {
            gpmi_decode_address(s);
            s->nand_state = NAND_STATE_CMD; /* waiting for READ_2ND */
        }
        break;

    case NAND_CMD_PROGRAM_1ST:
        /* 2 column + 2 row cycles are enough for the modeled NAND geometry. */
        if (s->nand_addr_cycles >= 4) {
            gpmi_decode_address(s);
            s->nand_state = NAND_STATE_DATA_IN;
            s->data_count = s->physical_ecc4 ? s->page_buf_size : s->page_size;
            s->data_ptr = s->physical_ecc4 ? MIN(s->nand_column, s->page_buf_size) : 0;
            s->data_dir_write = true;
            s->ecc_program = false;
            s->ecc_program_unsupported = false;
            memset(s->page_buf, 0xFF, s->page_buf_size);
        }
        break;

    case NAND_CMD_ERASE_1ST:
        /* Expect 3 row address cycles */
        if (s->nand_addr_cycles >= (s->single_chip_profile ? 2 : 3)) {
            s->nand_row = s->nand_addr & 0xFFFFFF;
            s->nand_block = s->nand_row / s->pages_per_block;
            s->nand_page = s->nand_row % s->pages_per_block;
            s->nand_state = NAND_STATE_CMD; /* waiting for ERASE_2ND */
        }
        break;

    default:
        break;
    }
}

static uint8_t gpmi_nand_read_data_byte(STMP3770GPMIState* s) {
    uint8_t val = 0xFF;

    if (!gpmi_nand_selected_present(s)) {
        return 0xFF; /* absent CE: high impedance, board pull-ups */
    }

    if (s->nand_status_mode)
        return s->nand_status;
    if (gpmi_nand_busy(s))
        return 0xff;

    switch (s->nand_cmd) {
    case NAND_CMD_READ_ID: {
        /* Fake ID: Manufacturer=0xEC (Samsung), Device=0xDC, etc. */
        static const uint8_t nand_id[5] = {0xEC, 0xDC, 0x10, 0x95, 0x54};
        static const uint8_t u0d_id[5] = {0xEC, 0xF1, 0x00, 0x95, 0x40};
        static const uint8_t hynix_id[8] = {0xAD, 0xF1, 0x00, 0x1D, 0xAD, 0xF1, 0x00, 0x1D};
        if (s->hynix_profile) {
            if (s->data_ptr < sizeof(hynix_id)) {
                val = hynix_id[s->data_ptr];
            }
        } else if (s->data_ptr < sizeof(nand_id)) {
            val = s->single_chip_profile ? u0d_id[s->data_ptr] : nand_id[s->data_ptr];
        }
        s->data_ptr++;
        if (s->data_ptr >= s->data_count) {
            s->nand_state = NAND_STATE_IDLE;
        }
    } break;

    case NAND_CMD_READ_1ST:
        if (!s->nand_read_valid)
            break;
        if (s->data_ptr < (s->physical_ecc4 ? s->page_buf_size : s->page_size)) {
            val = s->page_buf[s->data_ptr];
        }
        s->data_ptr++;
        if (s->data_ptr >= s->data_count) {
            s->nand_state = NAND_STATE_IDLE;
        }
        break;

    default:
        break;
    }

    return val;
}

static void gpmi_nand_write_data_byte(STMP3770GPMIState* s, uint8_t val) {
    if (!gpmi_nand_selected_present(s) || gpmi_nand_busy(s) || s->nand_status_mode)
        return;
    switch (s->nand_cmd) {
    case NAND_CMD_PROGRAM_1ST:
        if (!s->data_dir_write)
            break;
        if (s->data_ptr < s->page_buf_size) {
            s->page_buf[s->data_ptr] = val;
        }
        s->data_ptr++;
        if (s->data_ptr >= s->data_count) {
            s->nand_state = NAND_STATE_CMD;
        }
        break;

    default:
        break;
    }
}

static void gpmi_nand_second_command(STMP3770GPMIState* s, uint8_t cmd) {
    if (!gpmi_nand_selected_present(s) || gpmi_nand_busy(s) || s->nand_status_mode)
        return;
    bool samsung = s->single_chip_profile && !s->hynix_profile;
    switch (cmd) {
    case NAND_CMD_READ_2ND:
        gpmi_decode_address(s);
        s->nand_read_valid = false;
        gpmi_nand_begin(s, NAND_OP_READ, samsung ? 40000 : 25000);
        break;
    case NAND_CMD_PROGRAM_2ND:
        gpmi_nand_begin(s, NAND_OP_PROGRAM, samsung ? 250000 : 200000);
        break;
    case NAND_CMD_ERASE_2ND:
        gpmi_nand_begin(s, NAND_OP_ERASE, 2000000);
        break;
    default:
        break;
    }
    s->nand_state = NAND_STATE_WAIT_READY;
}

static void gpmi_handle_write_byte(STMP3770GPMIState* s, uint8_t byte) {
    unsigned int address = (s->ctrl0 >> GPMI_CTRL0_ADDRESS_SHIFT) & GPMI_CTRL0_ADDRESS_MASK;
    bool address_increment = (s->ctrl0 & GPMI_CTRL0_ADDRESS_INCREMENT) != 0;

    switch (address) {
    case GPMI_ADDRESS_CLE:
        if (!s->write_cmd_sent) {
            /* First byte on CLE is the command. */
            if (!gpmi_nand_busy(s) && !s->nand_status_mode &&
                (s->nand_state == NAND_STATE_CMD ||
                 (s->nand_state == NAND_STATE_DATA_IN && byte == NAND_CMD_PROGRAM_2ND)) &&
                ((s->nand_cmd == NAND_CMD_READ_1ST && byte == NAND_CMD_READ_2ND) ||
                 (s->nand_cmd == NAND_CMD_PROGRAM_1ST && byte == NAND_CMD_PROGRAM_2ND) ||
                 (s->nand_cmd == NAND_CMD_ERASE_1ST && byte == NAND_CMD_ERASE_2ND))) {
                gpmi_nand_second_command(s, byte);
            } else {
                gpmi_nand_command(s, byte);
            }
            s->write_cmd_sent = true;
        } else if (address_increment) {
            /* Subsequent bytes are address cycles when ADDRESS_INCREMENT is set. */
            gpmi_nand_address(s, byte);
        }
        break;

    case GPMI_ADDRESS_ALE:
        gpmi_nand_address(s, byte);
        break;

    case GPMI_ADDRESS_DATA:
        gpmi_nand_write_data_byte(s, byte);
        break;

    default:
        break;
    }
}

static void gpmi_execute_command(STMP3770GPMIState* s) {
    unsigned int mode = (s->ctrl0 >> GPMI_CTRL0_COMMAND_MODE_SHIFT) & GPMI_CTRL0_COMMAND_MODE_MASK;
    unsigned int address = (s->ctrl0 >> GPMI_CTRL0_ADDRESS_SHIFT) & GPMI_CTRL0_ADDRESS_MASK;
    unsigned int cs = (s->ctrl0 >> GPMI_CTRL0_CS_SHIFT) & GPMI_CTRL0_CS_MASK;
    unsigned int channel = s->active_dma_channel >= 0 ? (unsigned int)s->active_dma_channel : cs;
    uint32_t count = s->ctrl0 & GPMI_CTRL0_XFER_COUNT_MASK;
    unsigned int word_size;
    uint32_t num_bytes;
    uint32_t i;

    if (count == 0) {
        count = 1U << 16;
    }

    word_size = (s->ctrl0 & GPMI_CTRL0_WORD_LENGTH) ? 1 : 2;
    num_bytes = count * word_size;

    if (!gpmi_enabled(s)) {
        s->ctrl0 &= ~GPMI_CTRL0_RUN;
        gpmi_update_busy(s);
        return;
    }

    /* RUN stays asserted for WAIT_FOR_READY and is cleared by completion. */
    s->ctrl0 |= GPMI_CTRL0_RUN;
    gpmi_update_busy(s);

    switch (mode) {
    case GPMI_COMMAND_MODE_WRITE:
        if (address == GPMI_ADDRESS_CLE) {
            uint8_t byte;

            /*
             * Each CLE command sequence starts with a fresh command byte;
             * the following bytes (when ADDRESS_INCREMENT is set) are address
             * cycles.  The FIFO may contain fewer than num_bytes, in which
             * case we consume everything available.
             */
            s->write_cmd_sent = false;
            for (i = 0; i < num_bytes; i++) {
                if (!gpmi_fifo_pop_byte(s, &byte)) {
                    break;
                }
                gpmi_handle_write_byte(s, byte);
            }
        } else if (address == GPMI_ADDRESS_ALE) {
            uint8_t byte;

            for (i = 0; i < num_bytes; i++) {
                if (!gpmi_fifo_pop_byte(s, &byte)) {
                    break;
                }
                gpmi_nand_address(s, byte);
            }
        } else if (address == GPMI_ADDRESS_DATA) {
            /*
             * PIO data writes must terminate at the programmed word count.
             * For a PROGRAM_1ST command, update data_count so the program
             * confirm (0x10) is accepted after the requested byte count.
             */
            if (gpmi_nand_selected_present(s) && !gpmi_nand_busy(s) && !s->nand_status_mode &&
                s->nand_cmd == NAND_CMD_PROGRAM_1ST && s->data_dir_write) {
                s->ecc_program |= (s->eccctrl & GPMI_ECCCTRL_ENABLE_ECC) != 0;
                s->ecc_program_unsupported |=
                    (s->eccctrl & GPMI_ECCCTRL_ENABLE_ECC) &&
                    (s->eccctrl & (GPMI_ECC_CMD_DECODE_8_BIT << GPMI_ECCCTRL_ECC_CMD_SHIFT));
                s->data_count =
                    MIN(s->physical_ecc4 && !s->ecc_program ? s->data_ptr + num_bytes : num_bytes,
                        s->page_buf_size);
            }

            for (i = 0; i < num_bytes; i++) {
                uint8_t byte;

                if (!gpmi_fifo_pop_byte(s, &byte)) {
                    break;
                }
                gpmi_nand_write_data_byte(s, byte);
            }
        }
        break;

    case GPMI_COMMAND_MODE_READ:
        if (address == GPMI_ADDRESS_DATA) {
            if (s->eccctrl & GPMI_ECCCTRL_ENABLE_ECC) {
                /* ECC consumes the completed NAND page register. Do not
                 * bypass array latency by loading media on an ECC request. */
                if (!gpmi_nand_busy(s))
                    gpmi_bch_complete_read(s, gpmi_nand_selected_present(s) && s->nand_read_valid &&
                                                  !s->nand_status_mode);
            } else if (num_bytes <= ARRAY_SIZE(s->data_fifo)) {
                /* Small PIO/DMA read: fill the FIFO so software can pop bytes. */
                gpmi_fifo_clear(s);
                if (gpmi_nand_selected_present(s) && !gpmi_nand_busy(s) && !s->nand_status_mode &&
                    s->nand_read_valid)
                    s->data_count = MIN((uint64_t)s->data_ptr + num_bytes,
                                        s->physical_ecc4 ? s->page_buf_size : s->page_size);
                for (i = 0; i < num_bytes; i++) {
                    gpmi_fifo_push_byte(s, gpmi_nand_read_data_byte(s));
                }
            } else {
                /* Large DMA read: leave data in the page buffer; the DMA
                 * handler will copy it out directly. */
                if (gpmi_nand_selected_present(s) && !gpmi_nand_busy(s) && !s->nand_status_mode &&
                    s->nand_read_valid)
                    s->data_count = MIN((uint64_t)s->data_ptr + num_bytes,
                                        s->physical_ecc4 ? s->page_buf_size : s->page_size);
            }
        }
        break;

    case GPMI_COMMAND_MODE_WAIT_FOR_READY:
        gpmi_start_wait_for_ready(s, cs, channel);
        break;

    case GPMI_COMMAND_MODE_READ_AND_COMPARE: {
        uint16_t data = gpmi_nand_read_data_byte(s);
        uint16_t reference = s->compare;
        uint16_t mask = s->compare >> 16;

        if (!(s->ctrl0 & GPMI_CTRL0_WORD_LENGTH)) {
            data |= (uint16_t)gpmi_nand_read_data_byte(s) << 8;
        }

        gpmi_set_compare_result(s, cs, channel, ((data ^ reference) & mask) != 0);
    } break;

    default:
        break;
    }

    gpmi_update_ready_views(s);
    if (mode != GPMI_COMMAND_MODE_WAIT_FOR_READY) {
        s->ctrl0 &= ~GPMI_CTRL0_RUN;
    }
    gpmi_update_busy(s);

    if (mode != GPMI_COMMAND_MODE_WAIT_FOR_READY) {
        s->debug ^= 1U << (GPMI_DEBUG_CMD_END_SHIFT + channel);
    }
}

static uint64_t gpmi_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770GPMIState* s = STMP3770_GPMI(opaque);

    if (offset == GPMI_DATA) {
        if (!gpmi_data_access_is_valid(s, size)) {
            qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-gpmi: unsupported DATA read size %u\n", size);
            return 0;
        }
        return gpmi_data_read(s, size);
    }

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-gpmi: unsupported read size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return 0;
    }

    switch (offset) {
    case GPMI_CTRL0:
        return s->ctrl0;
    case GPMI_COMPARE:
        return s->compare;
    case GPMI_ECCCTRL:
        return s->eccctrl;
    case GPMI_ECCCOUNT:
        return s->ecccount;
    case GPMI_PAYLOAD:
        return s->payload;
    case GPMI_AUXILIARY:
        return s->auxiliary;
    case GPMI_CTRL1:
        return s->ctrl1;
    case GPMI_TIMING0:
        return s->timing0;
    case GPMI_TIMING1:
        return s->timing1;
    case GPMI_TIMING2:
        return s->timing2;
    case GPMI_STAT:
        return s->stat;
    case GPMI_DEBUG:
        return s->debug;
    case GPMI_VERSION:
        return GPMI_VERSION_VALUE;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-gpmi: read from unimplemented offset " HWADDR_FMT_plx "\n", offset);
        return 0;
    }
}

static void gpmi_controller_reset(STMP3770GPMIState* s);

static void gpmi_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770GPMIState* s = STMP3770_GPMI(opaque);
    int sct = (offset >> 2) & 3;
    hwaddr base = offset & ~0xC;

    if (size != 4) {
        if (offset == GPMI_DATA && gpmi_data_access_is_valid(s, size)) {
            gpmi_data_write(s, value, size);
            return;
        }
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-gpmi: unsupported write size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return;
    }

    switch (base) {
    case GPMI_CTRL0: {
        uint32_t old_ctrl0 = s->ctrl0;
        uint32_t new_ctrl0 = s->ctrl0;

        gpmi_apply_sct(&new_ctrl0, (uint32_t)value, sct);

        /*
         * WORD_LENGTH can only be changed while RUN is clear; ignore
         * any change if a previous command is still busy.
         */
        if (old_ctrl0 & GPMI_CTRL0_RUN) {
            new_ctrl0 =
                (new_ctrl0 & ~GPMI_CTRL0_WORD_LENGTH) | (old_ctrl0 & GPMI_CTRL0_WORD_LENGTH);
        }

        s->ctrl0 = new_ctrl0;

        /* Local reset cancels the controller's waits, not the DMA
         * descriptor; software resets the DMA channel separately. */
        if (s->ctrl0 & GPMI_CTRL0_SFTRST) {
            if (!(old_ctrl0 & GPMI_CTRL0_SFTRST))
                gpmi_controller_reset(s);
            else
                s->ctrl0 = GPMI_CTRL0_SFTRST | GPMI_CTRL0_CLKGATE;
            break;
        }
        if ((old_ctrl0 ^ s->ctrl0) & (GPMI_CTRL0_SFTRST | GPMI_CTRL0_CLKGATE)) {
            gpmi_retime_waits(s);
            for (unsigned cs = 0; cs < STMP3770_GPMI_NUM_CS; ++cs)
                gpmi_check_wait_ready(s, cs);
        }

        /*
         * Only start a new command on the rising edge of RUN.  This
         * prevents re-executing when gpmi_execute_command itself leaves
         * RUN asserted for a pending WAIT_FOR_READY.
         */
        if ((s->ctrl0 & GPMI_CTRL0_RUN) && !(old_ctrl0 & GPMI_CTRL0_RUN)) {
            gpmi_execute_command(s);
        }

        gpmi_update_busy(s);
        gpmi_update_irq(s);
    } break;
    case GPMI_COMPARE:
        if (offset == GPMI_COMPARE) {
            s->compare = (uint32_t)value;
        }
        break;
    case GPMI_ECCCTRL:
        gpmi_apply_sct(&s->eccctrl, (uint32_t)value & GPMI_ECCCTRL_WRITABLE_MASK, sct);
        s->eccctrl &= GPMI_ECCCTRL_WRITABLE_MASK;
        break;
    case GPMI_ECCCOUNT:
        if (offset == GPMI_ECCCOUNT) {
            s->ecccount = (uint32_t)value & GPMI_ECCCOUNT_COUNT_MASK;
        }
        break;
    case GPMI_PAYLOAD:
        if (offset == GPMI_PAYLOAD) {
            s->payload = (uint32_t)value & GPMI_BUFFER_ADDRESS_MASK;
        }
        break;
    case GPMI_AUXILIARY:
        if (offset == GPMI_AUXILIARY) {
            s->auxiliary = (uint32_t)value & GPMI_BUFFER_ADDRESS_MASK;
        }
        break;
    case GPMI_CTRL1:
        gpmi_write_ctrl1(s, (uint32_t)value, sct);
        break;
    case GPMI_TIMING0:
        gpmi_apply_sct(&s->timing0, (uint32_t)value & 0x00FFFFFFU, sct);
        break;
    case GPMI_TIMING1:
        s->timing1 = (uint32_t)value & 0xFFFF0000U;
        break;
    case GPMI_TIMING2:
        if (offset == GPMI_TIMING2) {
            s->timing2 = (uint32_t)value;
        }
        break;
    case GPMI_DATA:
        if (offset == GPMI_DATA && gpmi_data_access_is_valid(s, size)) {
            gpmi_data_write(s, value, size);
        }
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-gpmi: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
        break;
    }
}

static const MemoryRegionOps gpmi_ops = {
    .read = gpmi_read,
    .write = gpmi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static bool gpmi_dma_pio_starts_command(uint32_t ctrl0) {
    unsigned int mode = (ctrl0 >> GPMI_CTRL0_COMMAND_MODE_SHIFT) & GPMI_CTRL0_COMMAND_MODE_MASK;

    /*
     * MXS APBH DMA PIO descriptors launch the GPMI command after the PIO
     * register words are staged. WRITE commands whose bytes come from the DMA
     * data phase are handled as those bytes arrive, so starting here would be
     * too early for them.
     */
    return mode != GPMI_COMMAND_MODE_WRITE;
}

static void gpmi_controller_reset(STMP3770GPMIState* s) {
    unsigned int channel;

    s->ctrl0 = GPMI_CTRL0_SFTRST | GPMI_CTRL0_CLKGATE;
    s->compare = 0;
    s->eccctrl = 0;
    s->ecccount = 0;
    s->payload = 0;
    s->auxiliary = 0;
    s->ctrl1 = GPMI_CTRL1_ATA_IRQRDY_POLARITY;
    s->timing0 = 0x00010203;
    s->timing1 = 0;
    s->timing2 = 0x09020101;
    s->stat = GPMI_STAT_PRESENT | GPMI_STAT_FIFO_EMPTY;
    s->debug = 0;
    s->active_dma_channel = -1;
    s->write_cmd_sent = false;
    for (channel = 0; channel < STMP3770_GPMI_NUM_CS; channel++) {
        s->wait[channel].pending = false;
        s->wait[channel].timeout = false;
        s->wait[channel].dma_blocked = false;
        s->wait[channel].cs = channel;
        s->wait[channel].dma_channel = -1;
        s->wait[channel].dma_generation = 0;
        gpmi_cancel_wait_timer(s, channel);
    }
    gpmi_fifo_clear(s);
    gpmi_update_ready_views(s);
    gpmi_update_busy(s);
    gpmi_update_irq(s);

    /* Progress counters are NOT reset on soft reset so they accumulate
     * across the entire QEMU session. */
}

void stmp3770_gpmi_dig_reset(STMP3770GPMIState* s) {
    gpmi_controller_reset(s);
}
void stmp3770_gpmi_power_off(STMP3770GPMIState* s) {
    gpmi_nand_reset_state(s);
    gpmi_update_ready_views(s);
}

static void gpmi_reset(DeviceState* dev) {
    STMP3770GPMIState* s = STMP3770_GPMI(dev);
    /* Machine reset initializes the abstract external NAND. A local
     * GPMI SFTRST only resets the controller, not the chip. */
    memset(s->ready_state, 1, sizeof(s->ready_state));
    gpmi_nand_reset_state(s);
    gpmi_controller_reset(s);
}

static void gpmi_init(Object* obj) {
    STMP3770GPMIState* s = STMP3770_GPMI(obj);
    SysBusDevice* sbd = SYS_BUS_DEVICE(obj);
    unsigned int channel;

    memory_region_init_io(&s->iomem, obj, &gpmi_ops, s, TYPE_STMP3770_GPMI, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    qdev_init_gpio_in_named(DEVICE(obj), stmp3770_gpmi_rdy_busy_set, "rdy-busy",
                            STMP3770_GPMI_NUM_CS);

    s->nand_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, gpmi_nand_complete, s);

    /* Initialize progress counters */
    s->page_read_cnt = 0;
    s->page_write_cnt = 0;
    s->block_erase_cnt = 0;
    s->ecc_complete_cnt = 0;

    for (channel = 0; channel < STMP3770_GPMI_NUM_CS; channel++) {
        s->wait_timer_ctx[channel].s = s;
        s->wait_timer_ctx[channel].channel = channel;
        s->wait_timer[channel] =
            ptimer_init(gpmi_wait_timer_cb, &s->wait_timer_ctx[channel], PTIMER_POLICY_LEGACY);
        s->wait[channel].dma_blocked = false;
        s->wait[channel].dma_channel = -1;
    }
}

static void gpmi_realize(DeviceState* dev, Error** errp) {
    STMP3770GPMIState* s = STMP3770_GPMI(dev);

    if (s->nand_profile && strcmp(s->nand_profile, "legacy") &&
        strcmp(s->nand_profile, "k9f1g08u0d-cs0") && strcmp(s->nand_profile, "h27u1g8f2b-cs0")) {
        error_setg(errp, "unknown NAND profile: %s", s->nand_profile);
        return;
    }
    s->hynix_profile = s->nand_profile && !strcmp(s->nand_profile, "h27u1g8f2b-cs0");
    s->single_chip_profile =
        s->hynix_profile || (s->nand_profile && !strcmp(s->nand_profile, "k9f1g08u0d-cs0"));

    s->page_size = DEFAULT_PAGE_SIZE;
    s->pages_per_block = DEFAULT_PAGES_PER_BLOCK;
    s->num_blocks = DEFAULT_NUM_BLOCKS;
    s->oob_size = DEFAULT_OOB_SIZE;
    s->block_size = s->page_size * s->pages_per_block;
    s->total_size = s->block_size * s->num_blocks;
    s->page_buf_size = s->page_size + s->oob_size;

    fprintf(stderr,
            "stmp3770-gpmi: NAND geometry: %u blocks × %u pages × %u bytes "
            "(total %u MB), progress tracking enabled\n",
            s->num_blocks, s->pages_per_block, s->page_size, (s->total_size) >> 20);

    if (s->blk) {
        uint64_t perm = BLK_PERM_CONSISTENT_READ | BLK_PERM_WRITE | BLK_PERM_RESIZE;
        int64_t file_size;
        uint64_t read_size;
        bool has_appended_oob;

        if (blk_set_perm(s->blk, perm, BLK_PERM_ALL, errp) < 0) {
            return;
        }

        file_size = blk_getlength(s->blk);
        if (file_size < 0) {
            error_setg(errp, "stmp3770-gpmi: failed to get NAND image size");
            return;
        }
        s->storage_file_size = file_size;
        has_appended_oob = gpmi_has_appended_oob_magic(s, s->storage_file_size);

        if (has_appended_oob) {
            s->storage_layout = GPMI_STORAGE_LAYOUT_APPENDED_OOB;
            s->storage_size = gpmi_appended_image_size(s);
            read_size = MIN(s->storage_file_size, s->storage_size);
        } else if (s->storage_file_size >= gpmi_interleaved_area_size(s)) {
            s->storage_layout = GPMI_STORAGE_LAYOUT_INTERLEAVED_OOB;
            s->storage_size = s->storage_file_size;
            read_size = s->storage_size;
        } else {
            s->storage_layout = GPMI_STORAGE_LAYOUT_APPENDED_OOB;
            s->storage_size = gpmi_appended_image_size(s);
            read_size = MIN(s->storage_file_size, gpmi_data_area_size(s));
        }

        fprintf(stderr, "stmp3770-gpmi: NAND image layout: %s (%" PRIu64 " bytes backing)\n",
                s->storage_layout == GPMI_STORAGE_LAYOUT_INTERLEAVED_OOB ? "interleaved-oob"
                                                                         : "appended-oob",
                s->storage_size);

        s->storage = blk_blockalign(s->blk, s->storage_size);
        memset(s->storage, 0xFF, s->storage_size);
        if (read_size > 0 && blk_pread(s->blk, 0, read_size, s->storage, 0) < 0) {
            error_setg(errp, "stmp3770-gpmi: failed to read NAND image");
            return;
        }
        if (!has_appended_oob) {
            gpmi_persist_appended_oob_layout(s);
        }
    } else {
        s->storage_file_size = 0;
        s->storage_layout = GPMI_STORAGE_LAYOUT_APPENDED_OOB;
        s->storage_size = gpmi_appended_image_size(s);
        s->storage = g_malloc(s->storage_size);
        memset(s->storage, 0xFF, s->storage_size);
    }

    s->page_buf = g_malloc0(s->page_buf_size);
}

static void gpmi_unrealize(DeviceState* dev) {
    STMP3770GPMIState* s = STMP3770_GPMI(dev);
    unsigned int channel;

    timer_free(s->nand_timer);
    s->nand_timer = NULL;
    g_free(s->page_buf);
    s->page_buf = NULL;

    for (channel = 0; channel < STMP3770_GPMI_NUM_CS; channel++) {
        gpmi_cancel_wait_timer(s, channel);
        ptimer_free(s->wait_timer[channel]);
        s->wait_timer[channel] = NULL;
    }

    g_free(s->storage);
    s->storage = NULL;
}

/*
 * APBH DMA handler for GPMI channels.  The PIO words in the DMA descriptor
 * are written to GPMI registers starting at offset 0x00 (CTRL0) and stepping
 * by 0x10, matching the GPMI register layout.  DMA PIO descriptors start
 * non-WRITE GPMI commands even when firmware leaves CTRL0.RUN clear.  Data
 * read/write events copy bytes between the DMA buffer and the GPMI data FIFO.
 */
static int stmp3770_gpmi_dma_handler(STMP3770DMAState* dma, int channel, STMP3770DMAEvent event,
                                     void* buf, size_t len, void* opaque) {
    STMP3770GPMIState* s = STMP3770_GPMI(opaque);
    STMP3770DMAChannel* ch = &dma->ch[channel];
    int i;

    if (event == STMP3770_DMA_EVENT_PIO) {
        uint32_t ctrl0 = 0;
        int nwords = (int)ch->num_pio_words;
        /*
         * PIO words are laid out to match the GPMI register window:
         *   word 0 -> CTRL0     (0x00)
         *   word 1 -> COMPARE   (0x10)
         *   word 2 -> ECCCTRL   (0x20)
         *   word 3 -> ECCCOUNT  (0x30)
         *   word 4 -> PAYLOAD   (0x40)
         *   word 5 -> AUXILIARY (0x50)
         */
        static const hwaddr pio_offsets[] = {GPMI_CTRL0,    GPMI_COMPARE, GPMI_ECCCTRL,
                                             GPMI_ECCCOUNT, GPMI_PAYLOAD, GPMI_AUXILIARY};
        const int max_pio = ARRAY_SIZE(pio_offsets);

        /* Each descriptor's PIO data is independent; clear stale FIFO bytes. */
        gpmi_fifo_clear(s);
        s->write_cmd_sent = false;
        s->active_dma_channel = channel - s->dma_channel_base;

        if (nwords > 0) {
            ctrl0 = ch->pio_words[0];
            /* Defer execution until all PIO data words are staged */
            gpmi_write(s, GPMI_CTRL0, ctrl0 & ~GPMI_CTRL0_RUN, 4);
        }
        for (i = 1; i < nwords; i++) {
            if (i < max_pio) {
                gpmi_write(s, pio_offsets[i], ch->pio_words[i], 4);
            } else {
                qemu_log_mask(LOG_UNIMP, "stmp3770-gpmi: unexpected PIO word %d = 0x%08x\n", i,
                              ch->pio_words[i]);
            }
        }
        if (nwords > 0) {
            if (ctrl0 & GPMI_CTRL0_RUN) {
                gpmi_write(s, GPMI_CTRL0, ctrl0, 4);
            } else if (gpmi_dma_pio_starts_command(ctrl0)) {
                gpmi_execute_command(s);
            }
        }
        s->active_dma_channel = -1;
        return nwords * sizeof(uint32_t);
    }

    if (event == STMP3770_DMA_EVENT_DATA_READ) {
        uint8_t* dst = buf;
        size_t n;
        if (!gpmi_nand_selected_present(s)) {
            memset(dst, 0xFF, len);
            return len;
        }
        for (n = 0; n < len; n++) {
            if (s->fifo_count > 0) {
                gpmi_fifo_pop_byte(s, &dst[n]);
            } else if (s->nand_status_mode || s->data_ptr < s->data_count) {
                dst[n] = gpmi_nand_read_data_byte(s);
            } else {
                break;
            }
        }
        return n;
    }

    if (event == STMP3770_DMA_EVENT_DATA_WRITE) {
        const uint8_t* src = buf;
        unsigned int mode =
            (s->ctrl0 >> GPMI_CTRL0_COMMAND_MODE_SHIFT) & GPMI_CTRL0_COMMAND_MODE_MASK;
        unsigned int address = (s->ctrl0 >> GPMI_CTRL0_ADDRESS_SHIFT) & GPMI_CTRL0_ADDRESS_MASK;
        uint32_t count = s->ctrl0 & GPMI_CTRL0_XFER_COUNT_MASK;
        unsigned int word_size = (s->ctrl0 & GPMI_CTRL0_WORD_LENGTH) ? 1 : 2;
        uint32_t word_count = count ? count : (1U << 16);
        uint32_t byte_count = word_count * word_size;
        size_t n;

        if (!gpmi_nand_selected_present(s)) {
            return len;
        }

        if (mode == GPMI_COMMAND_MODE_WRITE && address == GPMI_ADDRESS_DATA && !gpmi_nand_busy(s) &&
            !s->nand_status_mode && s->nand_cmd == NAND_CMD_PROGRAM_1ST && s->data_dir_write) {
            s->ecc_program |= (s->eccctrl & GPMI_ECCCTRL_ENABLE_ECC) != 0;
            s->ecc_program_unsupported |=
                (s->eccctrl & GPMI_ECCCTRL_ENABLE_ECC) &&
                (s->eccctrl & (GPMI_ECC_CMD_DECODE_8_BIT << GPMI_ECCCTRL_ECC_CMD_SHIFT));
            s->data_count =
                MIN(s->physical_ecc4 && !s->ecc_program ? s->data_ptr + byte_count : byte_count,
                    s->page_buf_size);
        }

        for (n = 0; n < len; n++) {
            gpmi_handle_write_byte(s, src[n]);
        }
        return n;
    }

    if (event == STMP3770_DMA_EVENT_SENSE) {
        unsigned int gpmi_channel = channel - s->dma_channel_base;

        return gpmi_channel < 4 && (s->debug & (1U << (GPMI_DEBUG_SENSE_SHIFT + gpmi_channel)));
    }

    return 0;
}

static void stmp3770_gpmi_dma_completion_cb(STMP3770DMAState* dma, int channel, void* opaque) {
    STMP3770GPMIState* s = STMP3770_GPMI(opaque);
    int gpmi_channel = channel - s->dma_channel_base;

    if (gpmi_channel < 0 || gpmi_channel >= STMP3770_GPMI_NUM_CS) {
        return;
    }

    STMP3770GPMIWaitState* w = &s->wait[gpmi_channel];
    if (w->pending && gpmi_wait_owns_dma(s, w, channel)) {
        w->dma_blocked = true;
        return;
    }

    stmp3770_dma_complete_channel_command(dma, channel);
}

void stmp3770_gpmi_set_dma(STMP3770GPMIState* s, STMP3770DMAState* dma, int channel_base) {
    int i;

    s->dma = dma;
    s->dma_channel_base = channel_base;

    if (!dma) {
        return;
    }

    for (i = 0; i < 4; i++) {
        stmp3770_dma_set_channel_handler(dma, channel_base + i, stmp3770_gpmi_dma_handler, s);
        stmp3770_dma_set_channel_sense_capable(dma, channel_base + i, true);
        stmp3770_dma_set_channel_completion_callback(dma, channel_base + i,
                                                     stmp3770_gpmi_dma_completion_cb, s);
    }
}

void stmp3770_gpmi_set_bch(STMP3770GPMIState* s, STMP3770BCHState* bch) {
    s->bch = bch;
}

void stmp3770_bch_set_hclk_rate(void* opaque, uint32_t hclk_hz) {
    STMP3770BCHState* s = STMP3770_BCH(opaque);

    s->hclk_hz = hclk_hz;
}

void stmp3770_gpmi_set_gpmi_rate(STMP3770GPMIState* s, uint32_t gpmi_hz) {
    s->gpmi_clk_hz = gpmi_hz;
    gpmi_retime_waits(s);
    for (unsigned cs = 0; cs < STMP3770_GPMI_NUM_CS; ++cs)
        gpmi_check_wait_ready(s, cs);
}

/* BCH implementation */

static uint64_t bch_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770BCHState* s = STMP3770_BCH(opaque);

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-bch: unsupported read size %u\n", size);
        return 0;
    }

    switch (offset) {
    case BCH_CTRL:
        return s->ctrl;
    case BCH_STATUS0:
        return s->status0;
    case BCH_STATUS1:
        return s->status1;
    case BCH_DEBUG0:
        return s->debug0;
    case BCH_DBGKESREAD:
    case BCH_DBGCSFEREAD:
    case BCH_DBGSYNDGENREAD:
    case BCH_DBGAHBMREAD:
        return 0;
    case BCH_BLOCKNAME:
        return BCH_BLOCKNAME_VALUE;
    case BCH_VERSION:
        return BCH_VERSION_VALUE;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-bch: read from unimplemented offset " HWADDR_FMT_plx "\n", offset);
        return 0;
    }
}

static void bch_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770BCHState* s = STMP3770_BCH(opaque);
    int sct = (offset >> 2) & 3;
    hwaddr base = offset & ~0xC;

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-bch: unsupported write size %u\n", size);
        return;
    }

    switch (base) {
    case BCH_CTRL:
        switch (sct) {
        case 0:
            s->ctrl =
                (s->ctrl & BCH_CTRL_IRQ_STATUS_MASK) | ((uint32_t)value & BCH_CTRL_CONFIG_MASK);
            break;
        case 1:
            s->ctrl |= (uint32_t)value & BCH_CTRL_CONFIG_MASK;
            break;
        case 2:
            s->ctrl &= ~((uint32_t)value & (BCH_CTRL_CONFIG_MASK | BCH_CTRL_IRQ_STATUS_MASK));
            break;
        case 3:
            s->ctrl ^= (uint32_t)value & BCH_CTRL_CONFIG_MASK;
            break;
        }
        if (s->ctrl & BCH_CTRL_SFTRST) {
            s->ctrl |= BCH_CTRL_CLKGATE;
            s->ctrl &= ~BCH_CTRL_IRQ_STATUS_MASK;
            s->status0 = BCH_STATUS0_RESET_VALUE;
            s->status1 = BCH_STATUS1_NOT_CHECKED;
            s->debug0 = 0;
        }
        bch_update_irq(s);
        break;
    case BCH_DEBUG0:
        switch (sct) {
        case 0:
            s->debug0 = (uint32_t)value & BCH_DEBUG0_WRITABLE_MASK;
            break;
        case 1:
            s->debug0 |= (uint32_t)value & BCH_DEBUG0_WRITABLE_MASK;
            break;
        case 2:
            s->debug0 &= ~((uint32_t)value & BCH_DEBUG0_WRITABLE_MASK);
            break;
        case 3:
            s->debug0 ^= (uint32_t)value & BCH_DEBUG0_WRITABLE_MASK;
            break;
        }
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-bch: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
        break;
    }
}

static const MemoryRegionOps bch_ops = {
    .read = bch_read,
    .write = bch_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void bch_reset(DeviceState* dev) {
    STMP3770BCHState* s = STMP3770_BCH(dev);

    s->ctrl = BCH_CTRL_SFTRST | BCH_CTRL_CLKGATE | BCH_CTRL_AHBM_SFTRST;
    s->status0 = BCH_STATUS0_RESET_VALUE;
    s->status1 = BCH_STATUS1_NOT_CHECKED;
    s->debug0 = 0;
    qemu_set_irq(s->irq, false);
}

static void bch_init(Object* obj) {
    STMP3770BCHState* s = STMP3770_BCH(obj);
    SysBusDevice* sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &bch_ops, s, TYPE_STMP3770_BCH, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static const NativeStateField gpmi_state_fields[] = {
    NS_WORD(STMP3770GPMIState, storage_layout),
    NS_WORD(STMP3770GPMIState, page_size),
    NS_WORD(STMP3770GPMIState, pages_per_block),
    NS_WORD(STMP3770GPMIState, num_blocks),
    NS_WORD(STMP3770GPMIState, oob_size),
    NS_WORD(STMP3770GPMIState, block_size),
    NS_WORD(STMP3770GPMIState, total_size),
    NS_WORD(STMP3770GPMIState, ctrl0),
    NS_WORD(STMP3770GPMIState, compare),
    NS_WORD(STMP3770GPMIState, eccctrl),
    NS_WORD(STMP3770GPMIState, ecccount),
    NS_WORD(STMP3770GPMIState, payload),
    NS_WORD(STMP3770GPMIState, auxiliary),
    NS_WORD(STMP3770GPMIState, ctrl1),
    NS_WORD(STMP3770GPMIState, timing0),
    NS_WORD(STMP3770GPMIState, timing1),
    NS_WORD(STMP3770GPMIState, timing2),
    NS_WORD(STMP3770GPMIState, stat),
    NS_WORD(STMP3770GPMIState, debug),
    NS_WORD(STMP3770GPMIState, fifo),
    NS_WORD(STMP3770GPMIState, fifo_count),
    NS_WORD(STMP3770GPMIState, nand_state),
    NS_WORD(STMP3770GPMIState, nand_addr),
    NS_WORD(STMP3770GPMIState, nand_addr_cycles),
    NS_WORD(STMP3770GPMIState, nand_column),
    NS_WORD(STMP3770GPMIState, nand_page),
    NS_WORD(STMP3770GPMIState, nand_block),
    NS_WORD(STMP3770GPMIState, nand_row),
    NS_WORD(STMP3770GPMIState, data_count),
    NS_WORD(STMP3770GPMIState, data_ptr),
    NS_WORD(STMP3770GPMIState, page_buf_size),
    NS_WORD(STMP3770GPMIState, active_dma_channel),
    NS_WORD(STMP3770GPMIState, gpmi_clk_hz),
    NS_WORD(STMP3770GPMIState, wait[0].cs),
    NS_WORD(STMP3770GPMIState, wait[0].dma_channel),
    NS_WORD(STMP3770GPMIState, wait[1].cs),
    NS_WORD(STMP3770GPMIState, wait[1].dma_channel),
    NS_WORD(STMP3770GPMIState, wait[2].cs),
    NS_WORD(STMP3770GPMIState, wait[2].dma_channel),
    NS_WORD(STMP3770GPMIState, wait[3].cs),
    NS_WORD(STMP3770GPMIState, wait[3].dma_channel),
    NS_LONG(STMP3770GPMIState, storage_size),
    NS_LONG(STMP3770GPMIState, storage_file_size),
    NS_LONG(STMP3770GPMIState, wait[0].dma_generation),
    NS_LONG(STMP3770GPMIState, wait[1].dma_generation),
    NS_LONG(STMP3770GPMIState, wait[2].dma_generation),
    NS_LONG(STMP3770GPMIState, wait[3].dma_generation),
    NS_LONG(STMP3770GPMIState, page_read_cnt),
    NS_LONG(STMP3770GPMIState, page_write_cnt),
    NS_LONG(STMP3770GPMIState, block_erase_cnt),
    NS_LONG(STMP3770GPMIState, ecc_complete_cnt),
    NS_BYTE(STMP3770GPMIState, data_fifo),
    NS_BYTE(STMP3770GPMIState, nand_cmd),
    NS_BYTE(STMP3770GPMIState, nand_status),
    NS_WORD(STMP3770GPMIState, nand_operation),
    NS_FLAG(STMP3770GPMIState, nand_status_mode),
    NS_FLAG(STMP3770GPMIState, nand_read_valid),
    NS_BYTE(STMP3770GPMIState, ready_state),
    NS_FLAG(STMP3770GPMIState, single_chip_profile),
    NS_FLAG(STMP3770GPMIState, hynix_profile),
    NS_FLAG(STMP3770GPMIState, physical_ecc4),
    NS_FLAG(STMP3770GPMIState, write_cmd_sent),
    NS_FLAG(STMP3770GPMIState, data_dir_write),
    NS_FLAG(STMP3770GPMIState, ecc_program),
    NS_FLAG(STMP3770GPMIState, ecc_program_unsupported),
    NS_FLAG(STMP3770GPMIState, wait[0].pending),
    NS_FLAG(STMP3770GPMIState, wait[0].timeout),
    NS_FLAG(STMP3770GPMIState, wait[0].dma_blocked),
    NS_FLAG(STMP3770GPMIState, wait[1].pending),
    NS_FLAG(STMP3770GPMIState, wait[1].timeout),
    NS_FLAG(STMP3770GPMIState, wait[1].dma_blocked),
    NS_FLAG(STMP3770GPMIState, wait[2].pending),
    NS_FLAG(STMP3770GPMIState, wait[2].timeout),
    NS_FLAG(STMP3770GPMIState, wait[2].dma_blocked),
    NS_FLAG(STMP3770GPMIState, wait[3].pending),
    NS_FLAG(STMP3770GPMIState, wait[3].timeout),
    NS_FLAG(STMP3770GPMIState, wait[3].dma_blocked),
};

static size_t gpmi_state_storage_size(const DeviceState* device) {
    return (size_t)((const STMP3770GPMIState*)device)->storage_size;
}
static size_t gpmi_state_page_size(const DeviceState* device) {
    return ((const STMP3770GPMIState*)device)->page_buf_size;
}
static const NativeStateBlob gpmi_state_blobs[] = {
    {offsetof(STMP3770GPMIState, storage), gpmi_state_storage_size},
    {offsetof(STMP3770GPMIState, page_buf), gpmi_state_page_size},
};

static bool validate_gpmi_state(const DeviceState* device) {
    const STMP3770GPMIState* s = (const STMP3770GPMIState*)device;
    if ((unsigned)s->nand_operation > NAND_OP_RESET ||
        (gpmi_nand_busy(s) && (s->nand_read_valid || s->nand_status != 0x80)) ||
        (unsigned)s->nand_state > NAND_STATE_WAIT_READY ||
        s->fifo_count > ARRAY_SIZE(s->data_fifo) || s->active_dma_channel < -1 ||
        s->active_dma_channel >= STMP3770_GPMI_NUM_CS)
        return false;
    for (unsigned i = 0; i < STMP3770_GPMI_NUM_CS; ++i) {
        if (s->ready_state[i] > 1 || s->wait[i].cs >= STMP3770_GPMI_NUM_CS ||
            s->wait[i].dma_channel < -1 || s->wait[i].dma_channel >= STMP3770_DMA_NUM_CHANNELS ||
            (s->wait[i].dma_blocked && (!s->wait[i].pending || s->wait[i].dma_channel < 0)))
            return false;
    }
    return true;
}
static bool gpmi_state_compatible(const DeviceState* target, const DeviceState* decoded) {
    const STMP3770GPMIState* a = (const STMP3770GPMIState*)target;
    const STMP3770GPMIState* b = (const STMP3770GPMIState*)decoded;
    return a->storage_size == b->storage_size && a->page_buf_size == b->page_buf_size &&
           a->storage_layout == b->storage_layout &&
           a->single_chip_profile == b->single_chip_profile &&
           a->hynix_profile == b->hynix_profile && a->physical_ecc4 == b->physical_ecc4 &&
           a->page_size == b->page_size && a->pages_per_block == b->pages_per_block &&
           a->num_blocks == b->num_blocks && a->oob_size == b->oob_size &&
           a->block_size == b->block_size && a->total_size == b->total_size &&
           (a->blk != NULL) == (b->storage_file_size != 0) &&
           b->storage_file_size <=
               b->storage_size + (b->storage_layout == GPMI_STORAGE_LAYOUT_APPENDED_OOB
                                      ? sizeof(gpmi_appended_oob_magic)
                                      : 0);
}

/* The mutable backend is a separate machine-level component. Fork still
 * accepts the old normalized backend construction path with equal sizes. */
static bool copy_gpmi_state(DeviceState* target, const DeviceState* source) {
    STMP3770GPMIState* dst = (STMP3770GPMIState*)target;
    const STMP3770GPMIState* src = (const STMP3770GPMIState*)source;
    return (dst->blk != NULL) == (src->blk != NULL) && native_device_copy_fields(target, source);
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static const NativeStateField bch_state_fields[] = {
    NS_WORD(STMP3770BCHState, ctrl),    NS_WORD(STMP3770BCHState, status0),
    NS_WORD(STMP3770BCHState, status1), NS_WORD(STMP3770BCHState, debug0),
    NS_WORD(STMP3770BCHState, hclk_hz),
};

const NativeDeviceType native_type_stmp3770_gpmi = {
    .name = TYPE_STMP3770_GPMI,
    .bytes = sizeof(STMP3770GPMIState),
    .init = gpmi_init,
    .defaults = NULL,
    .realize = gpmi_realize,
    .reset = gpmi_reset,
    .finalize = NULL,
    .unrealize = gpmi_unrealize,
    .copy_state = copy_gpmi_state,
    .state_fields = gpmi_state_fields,
    .state_field_count = ARRAY_SIZE(gpmi_state_fields),
    .state_version = 3,
    .validate_state = validate_gpmi_state,
    .state_blobs = gpmi_state_blobs,
    .state_blob_count = ARRAY_SIZE(gpmi_state_blobs),
    .state_compatible = gpmi_state_compatible,
};

const NativeDeviceType native_type_stmp3770_bch = {
    .name = TYPE_STMP3770_BCH,
    .bytes = sizeof(STMP3770BCHState),
    .init = bch_init,
    .defaults = NULL,
    .realize = NULL,
    .reset = bch_reset,
    .finalize = NULL,
    .unrealize = NULL,
    .copy_state = native_device_copy_fields,
    .state_fields = bch_state_fields,
    .state_field_count = ARRAY_SIZE(bch_state_fields),
    .state_version = 1,
};
