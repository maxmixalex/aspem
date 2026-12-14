/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "device_state.h"
#include "aspem_platform.h"
/*
 * STMP3770 DMA controllers (APBH + APBX)
 *
 * Based on STMP3770 Reference Manual Chapters 11 (APBH) and 12 (APBX)
 *
 * Features:
 * - 8 channels per controller
 * - Linked-list command descriptors
 * - PIO word transfers, memory-to-peripheral and peripheral-to-memory
 * - Command completion interrupts
 * - SET/CLR/TOG register variants on global registers
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "hw/dma/stmp3770_dma.h"
#include "hw/stmp3770_profile.h"

/* Register offsets */
#define REG_CTRL0 0x000
#define REG_CTRL1 0x010
#define REG_DEVSEL 0x020

#define CH_BASE(n) (0x040 + ((n) * 0x70))
#define REG_CH_CURCMDAR(n) (CH_BASE(n) + 0x00)
#define REG_CH_NXTCMDAR(n) (CH_BASE(n) + 0x10)
#define REG_CH_CMD(n) (CH_BASE(n) + 0x20)
#define REG_CH_BAR(n) (CH_BASE(n) + 0x30)
#define REG_CH_SEMA(n) (CH_BASE(n) + 0x40)
#define REG_CH_DEBUG1(n) (CH_BASE(n) + 0x50)
#define REG_CH_DEBUG2(n) (CH_BASE(n) + 0x60)

#define REG_VERSION 0x3F0

/* SET/CLR/TOG selector values decoded from register offset bits [3:2]. */
#define SCT_SET 1
#define SCT_CLR 2
#define SCT_TOG 3

/* CTRL0 bits */
#define CTRL0_SFTRST (1U << 31)
#define CTRL0_CLKGATE (1U << 30)
#define CTRL0_RESET_CHANNEL_SHIFT 16
#define CTRL0_RESET_CHANNEL_MASK 0xFF
#define CTRL0_CLKGATE_CHANNEL_SHIFT 8
#define CTRL0_CLKGATE_CHANNEL_MASK 0xFF
#define CTRL0_FREEZE_CHANNEL_SHIFT 0
#define CTRL0_FREEZE_CHANNEL_MASK 0xFF

/* CTRL1 bits */
#define CTRL1_AHB_ERROR_IRQ_SHIFT 16
#define CTRL1_AHB_ERROR_IRQ_MASK 0xFF
#define CTRL1_CMDCMPLT_IRQ_EN_SHIFT 8
#define CTRL1_CMDCMPLT_IRQ_EN_MASK 0xFF
#define CTRL1_CMDCMPLT_IRQ_SHIFT 0
#define CTRL1_CMDCMPLT_IRQ_MASK 0xFF

/* DEVSEL bit positions (APBX only) */
#define DEVSEL_CH7_SHIFT 28
#define DEVSEL_CH6_SHIFT 24
#define DEVSEL_CH2_SHIFT 8

/*
 * APBX DEVSEL writable mask: CH7 (31:28), CH6 (27:24), CH2 (11:8).
 * APBH DEVSEL is entirely read-only.
 */
#define DEVSEL_APBX_WRITABLE_MASK 0xFF000F00u

/* Channel command word bits */
#define CMD_XFER_COUNT_SHIFT 16
#define CMD_XFER_COUNT_MASK 0xFFFF
#define CMD_CMDWORDS_SHIFT 12
#define CMD_CMDWORDS_MASK 0xF
#define CMD_HALTONTERMINATE (1U << 8)
#define CMD_WAIT4ENDCMD (1U << 7)
#define CMD_SEMAPHORE (1U << 6)
#define CMD_NANDWAIT4READY (1U << 5)
#define CMD_NANDLOCK (1U << 4)
#define CMD_IRQONCMPLT (1U << 3)
#define CMD_CHAIN (1U << 2)
#define CMD_COMMAND_SHIFT 0
#define CMD_COMMAND_MASK 0x3

/* COMMAND values */
#define COMMAND_NO_DMA_XFER 0
#define COMMAND_DMA_WRITE 1
#define COMMAND_DMA_READ 2
#define COMMAND_DMA_SENSE 3

/* SEMA register bits */
#define SEMA_PHORE_SHIFT 16
#define SEMA_PHORE_MASK 0xFF
#define SEMA_INCREMENT_SHIFT 0
#define SEMA_INCREMENT_MASK 0xFF

/* DEBUG1 bits */
#define DEBUG1_NAND_LOCK (1U << 25)
#define DEBUG1_NEXTCMDADDRVALID (1U << 24)
#define DEBUG1_RD_FIFO_EMPTY (1U << 23)
#define DEBUG1_WR_FIFO_EMPTY (1U << 21)
#define DEBUG1_STATEMACHINE_SHIFT 0
#define DEBUG1_STATEMACHINE_MASK 0x1F

/* State machine values */
#define STATEMACHINE_IDLE 0x00
#define STATEMACHINE_XFER_COMPLETE 0x0F
#define STATEMACHINE_WAIT_END 0x15

/* VERSION value */
#define DMA_VERSION 0x01010000 /* v1.1 */

static inline bool stmp3770_dma_channel_active_for_ctrl(STMP3770DMAState* s, uint32_t ctrl0,
                                                        int ch_idx) {
    if ((ctrl0 & (CTRL0_SFTRST | CTRL0_CLKGATE)) != 0) {
        return false;
    }
    if (ctrl0 & (1U << (ch_idx + CTRL0_RESET_CHANNEL_SHIFT))) {
        return false;
    }
    if (ctrl0 & (1U << (ch_idx + CTRL0_FREEZE_CHANNEL_SHIFT))) {
        return false;
    }
    if (!s->is_apbx && (ctrl0 & (1U << (ch_idx + CTRL0_CLKGATE_CHANNEL_SHIFT)))) {
        return false;
    }
    return true;
}

static inline bool stmp3770_dma_channel_active(STMP3770DMAState* s, int ch_idx) {
    return stmp3770_dma_channel_active_for_ctrl(s, s->ctrl0, ch_idx);
}

/* The NAND sub-arbiter only serializes APBH channels 4-7. */
static bool stmp3770_dma_nand_blocked(const STMP3770DMAState* s, int ch) {
    return !s->is_apbx && ch >= 4 && s->nand_owner && s->nand_owner != ch;
}

static void stmp3770_dma_update_irq(STMP3770DMAState* s, int ch) {
    bool cmdcmplt =
        (s->ctrl1 & (1U << ch)) && (s->ctrl1 & (1U << (ch + CTRL1_CMDCMPLT_IRQ_EN_SHIFT)));
    bool ahb_error = (s->ctrl1 & (1U << (ch + CTRL1_AHB_ERROR_IRQ_SHIFT))) != 0;
    qemu_set_irq(s->irq[ch], cmdcmplt || ahb_error);
}

static void stmp3770_dma_update_all_irqs(STMP3770DMAState* s) {
    int i;

    for (i = 0; i < STMP3770_DMA_NUM_CHANNELS; i++) {
        stmp3770_dma_update_irq(s, i);
    }
}

static void stmp3770_dma_reset_channel(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];

    ++ch->generation;
    ch->curcmdar = 0;
    ch->nxtcmdar = 0;
    ch->next_valid = false;
    if (s->nand_owner == ch_idx)
        s->nand_owner = 0;
    ch->cmd = 0;
    ch->bar = 0;
    ch->sema = 0;
    ch->debug1 = DEBUG1_RD_FIFO_EMPTY | DEBUG1_WR_FIFO_EMPTY | STATEMACHINE_IDLE;
    ch->debug2 = 0;
    ch->loaded_nxtcmdar = 0;
    ch->loaded_cmd = 0;
    ch->loaded_bar = 0;
    ch->num_pio_words = 0;
    ch->wait4endcmd_pending = false;
    ch->wait4endcmd_completion = false;
    ch->transfer_count = ch->transfer_offset = 0;
    ch->transfer_pending = ch->transfer_busy = false;
    s->pending_channels &= ~(1u << ch_idx);
    if (!s->pending_channels)
        timer_del(s->continuation_timer);
}

static void stmp3770_dma_kick_channel(STMP3770DMAState* s, int ch_idx);
static void stmp3770_dma_reset(DeviceState* dev);

static void stmp3770_dma_resume_nand_waiters(STMP3770DMAState* s, int released) {
    for (int ch = 4; ch < STMP3770_DMA_NUM_CHANNELS; ++ch) {
        if (ch != released)
            stmp3770_dma_kick_channel(s, ch);
    }
}

static void stmp3770_dma_resume_channels(STMP3770DMAState* s, uint32_t old_ctrl0,
                                         uint32_t new_ctrl0) {
    int i;

    for (i = 0; i < STMP3770_DMA_NUM_CHANNELS; i++) {
        bool was_active = stmp3770_dma_channel_active_for_ctrl(s, old_ctrl0, i);
        bool now_active = stmp3770_dma_channel_active_for_ctrl(s, new_ctrl0, i);

        if (!was_active && now_active) {
            stmp3770_dma_kick_channel(s, i);
        }
    }
}

void stmp3770_dma_set_channel_handler(STMP3770DMAState* s, int channel, STMP3770DMAHandler handler,
                                      void* opaque) {
    if (channel < 0 || channel >= STMP3770_DMA_NUM_CHANNELS) {
        return;
    }
    s->ch_handler[channel].handler = handler;
    s->ch_handler[channel].opaque = opaque;
}

void stmp3770_dma_set_channel_sense_capable(STMP3770DMAState* s, int channel, bool capable) {
    if (channel < 0 || channel >= STMP3770_DMA_NUM_CHANNELS) {
        return;
    }
    s->ch_handler[channel].sense_capable = capable;
}

void stmp3770_dma_set_channel_completion_callback(STMP3770DMAState* s, int channel,
                                                  STMP3770DMACompletionFn cb, void* opaque) {
    if (channel < 0 || channel >= STMP3770_DMA_NUM_CHANNELS) {
        return;
    }
    s->completion_cb[channel] = cb;
    s->completion_opaque[channel] = opaque;
}

/*
 * Load a command descriptor from guest memory.  Returns false if the read
 * fails (bad address).  On success, the loaded_* fields of the channel are
 * updated and the visible CMD/BAR registers reflect the loaded command.
 */
void stmp3770_dma_set_channel_request(STMP3770DMAState* s, int channel,
                                      STMP3770DMARequestFn request) {
    if (s && channel >= 0 && channel < STMP3770_DMA_NUM_CHANNELS)
        s->ch_handler[channel].request = request;
}
bool stmp3770_dma_data_pending(const STMP3770DMAState* s, int channel) {
    return s && channel >= 0 && channel < STMP3770_DMA_NUM_CHANNELS &&
           s->ch[channel].transfer_pending;
}
void stmp3770_dma_request_channel(STMP3770DMAState* s, int channel) {
    if (stmp3770_dma_data_pending(s, channel))
        stmp3770_dma_kick_channel(s, channel);
}
void stmp3770_dma_abort_transfer(STMP3770DMAState* s, int channel) {
    if (stmp3770_dma_data_pending(s, channel)) {
        STMP3770DMAChannel* ch = &s->ch[channel];
        ch->transfer_pending = false;
        ch->next_valid = false;
        /* Early termination leaves the residue and credit for software recovery. */
    }
}
static bool stmp3770_dma_load_command(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];
    hwaddr addr = ch->nxtcmdar;
    uint32_t words[3];
    int i;

    if (address_space_rw(&address_space_memory, addr, MEMTXATTRS_UNSPECIFIED, words, sizeof(words),
                         0) != MEMTX_OK) {
        s->ctrl1 |= 1U << (ch_idx + CTRL1_AHB_ERROR_IRQ_SHIFT);
        stmp3770_dma_update_irq(s, ch_idx);
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: channel %d failed to read command at " HWADDR_FMT_plx "\n",
                      s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", ch_idx, addr);
        return false;
    }

    ch->loaded_nxtcmdar = words[0];
    ch->loaded_cmd = words[1];
    ch->loaded_bar = words[2];

    ch->num_pio_words = (ch->loaded_cmd >> CMD_CMDWORDS_SHIFT) & CMD_CMDWORDS_MASK;
    if (ch->num_pio_words > 15) {
        ch->num_pio_words = 15;
    }

    if (ch->num_pio_words > 0) {
        size_t pio_size = ch->num_pio_words * sizeof(uint32_t);
        if (address_space_rw(&address_space_memory, addr + 3 * sizeof(uint32_t),
                             MEMTXATTRS_UNSPECIFIED, ch->pio_words, pio_size, 0) != MEMTX_OK) {
            s->ctrl1 |= 1U << (ch_idx + CTRL1_AHB_ERROR_IRQ_SHIFT);
            stmp3770_dma_update_irq(s, ch_idx);
            qemu_log_mask(
                LOG_GUEST_ERROR, "%s: channel %d failed to read PIO words at " HWADDR_FMT_plx "\n",
                s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", ch_idx, addr + 12);
            return false;
        }
    }

    /* CHAIN, not the numeric value of the pointer, determines validity.
     * Acquire the NAND grant before issuing any peripheral PIO. */
    ch->next_valid = false;
    if (!s->is_apbx && ch_idx >= 4 && (ch->loaded_cmd & CMD_NANDLOCK))
        s->nand_owner = ch_idx;

    /* Reflect loaded command in visible registers */
    ++ch->generation;
    ch->curcmdar = addr;
    ch->cmd = ch->loaded_cmd;
    ch->bar = ch->loaded_bar;

    /*
     * A newly loaded descriptor cannot be carrying stale WAIT4ENDCMD state.
     */
    ch->wait4endcmd_pending = false;
    ch->wait4endcmd_completion = false;

    /*
     * CHn_DEBUG2 exposes the number of APB and AHB bytes remaining in the
     * current transfer.  Load both fields with the command's XFER_COUNT so
     * the register is observable while the descriptor is pending.
     */
    {
        unsigned int command = (ch->loaded_cmd >> CMD_COMMAND_SHIFT) & CMD_COMMAND_MASK;
        if (command == COMMAND_DMA_WRITE || command == COMMAND_DMA_READ) {
            uint32_t xfer_count = (ch->loaded_cmd >> CMD_XFER_COUNT_SHIFT) & CMD_XFER_COUNT_MASK;
            ch->debug2 = (xfer_count << 16) | xfer_count;
        } else {
            ch->debug2 = 0;
        }
    }

    /* Arm request-driven data before the PIO phase starts the peripheral. */
    unsigned command = (ch->loaded_cmd >> CMD_COMMAND_SHIFT) & CMD_COMMAND_MASK;
    ch->transfer_pending = s->ch_handler[ch_idx].request &&
                           (command == COMMAND_DMA_WRITE || command == COMMAND_DMA_READ);
    ch->transfer_offset = 0;
    ch->transfer_count = (ch->loaded_cmd >> CMD_XFER_COUNT_SHIFT) & CMD_XFER_COUNT_MASK;
    if (!ch->transfer_count)
        ch->transfer_count = 1U << 16;
    ch->transfer_busy = ch->transfer_pending;
    /*
     * Forward PIO words to the registered peripheral handler.  If no handler
     * is installed, just log them for debugging.
     */
    if (ch->num_pio_words > 0) {
        if (s->ch_handler[ch_idx].handler) {
            s->ch_handler[ch_idx].handler(s, ch_idx, STMP3770_DMA_EVENT_PIO, ch->pio_words,
                                          ch->num_pio_words * sizeof(uint32_t),
                                          s->ch_handler[ch_idx].opaque);
        } else {
            qemu_log_mask(LOG_UNIMP, "%s: channel %d PIO words not yet forwarded\n",
                          s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", ch_idx);
            for (i = 0; (unsigned)i < ch->num_pio_words; i++) {
                qemu_log_mask(LOG_UNIMP, "  pio[%d] = 0x%08x\n", i, ch->pio_words[i]);
            }
        }
    }

    ch->transfer_busy = false;
    return true;
}

/* Retire a completed descriptor exactly once. WAIT4ENDCMD uses the same
 * retirement path after the peripheral signals END. PHORE controls admission
 * to the next descriptor, regardless of that descriptor's SEMAPHORE bit. */
static void stmp3770_dma_retire_command(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];

    ch->wait4endcmd_pending = false;
    ch->wait4endcmd_completion = false;
    ch->debug2 = 0;

    if (ch->loaded_cmd & CMD_SEMAPHORE) {
        uint32_t phore = (ch->sema >> SEMA_PHORE_SHIFT) & SEMA_PHORE_MASK;
        if (phore)
            ch->sema = (phore - 1) << SEMA_PHORE_SHIFT;
    }
    if (ch->loaded_cmd & CMD_IRQONCMPLT) {
        s->ctrl1 |= 1U << ch_idx;
        stmp3770_dma_update_irq(s, ch_idx);
    }

    /* An unlocked final command still executes under the old grant.
     * Release only at retirement, including a delayed peripheral END. */
    if (s->nand_owner && s->nand_owner == ch_idx && !(ch->loaded_cmd & CMD_NANDLOCK)) {
        s->nand_owner = 0;
        stmp3770_dma_resume_nand_waiters(s, ch_idx);
    }
    stmp3770_dma_kick_channel(s, ch_idx);
}

static void stmp3770_dma_finish_data(STMP3770DMAState* s, int ch_idx, bool sense_branch) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];
    bool chain = (ch->loaded_cmd & CMD_CHAIN) != 0;
    ch->next_valid = chain || sense_branch;
    if (!sense_branch)
        ch->nxtcmdar = chain ? ch->loaded_nxtcmdar : 0;
    if ((ch->loaded_cmd & CMD_WAIT4ENDCMD) && s->completion_cb[ch_idx]) {
        ch->wait4endcmd_pending = true;
        ch->wait4endcmd_completion = false;
        s->completion_cb[ch_idx](s, ch_idx, s->completion_opaque[ch_idx]);
        return;
    }
    stmp3770_dma_retire_command(s, ch_idx);
}

/* One bounded peripheral request, retaining the actual accepted byte count.
 * This is a FIFO/byte-level handshake, not AHB/APB bus-cycle arbitration. */
static void stmp3770_dma_service_request(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];
    if (ch->transfer_busy || !ch->transfer_pending)
        return;
    STMP3770DMAChannelHandler* peripheral = &s->ch_handler[ch_idx];
    bool to_memory = (ch->loaded_cmd & CMD_COMMAND_MASK) == COMMAND_DMA_WRITE;
    /* A request may remain asserted after a short burst. Drain further
     * requests only while actual progress is possible, never pad a FIFO. */
    while (ch->transfer_pending && stmp3770_dma_channel_active(s, ch_idx) &&
           !stmp3770_dma_nand_blocked(s, ch_idx)) {
        uint32_t remaining = ch->transfer_count - ch->transfer_offset;
        size_t offered = peripheral->request(peripheral->opaque, to_memory);
        uint8_t buffer[64];
        size_t len = MIN(MIN(offered, (size_t)remaining), sizeof(buffer));
        if (!len)
            return;
        hwaddr address = (hwaddr)ch->loaded_bar + ch->transfer_offset;
        int done = 0;
        bool ok = true;
        ch->transfer_busy = true;
        if (to_memory) {
            done = peripheral->handler(s, ch_idx, STMP3770_DMA_EVENT_DATA_READ, buffer, len,
                                       peripheral->opaque);
            if (done > 0 && (size_t)done <= len)
                ok = address_space_rw(&address_space_memory, address, MEMTXATTRS_UNSPECIFIED,
                                      buffer, (size_t)done, 1) == MEMTX_OK;
        } else {
            ok = address_space_rw(&address_space_memory, address, MEMTXATTRS_UNSPECIFIED, buffer,
                                  len, 0) == MEMTX_OK;
            if (ok)
                done = peripheral->handler(s, ch_idx, STMP3770_DMA_EVENT_DATA_WRITE, buffer, len,
                                           peripheral->opaque);
        }
        ch->transfer_busy = false;
        if (!ok || done < 0 || (size_t)done > len) {
            s->ctrl1 |= 1U << (ch_idx + CTRL1_AHB_ERROR_IRQ_SHIFT);
            stmp3770_dma_update_irq(s, ch_idx);
            stmp3770_dma_abort_transfer(s, ch_idx);
            return;
        }
        if (!ch->transfer_pending)
            return;
        ch->transfer_offset += (uint32_t)done;
        remaining -= (uint32_t)done;
        uint32_t residue = remaining & CMD_XFER_COUNT_MASK;
        ch->debug2 = (residue << 16) | residue;
        if (!remaining) {
            ch->transfer_pending = false;
            stmp3770_dma_finish_data(s, ch_idx, false);
            return;
        }
        if (!done)
            return;
        /* A peer request raised by this peripheral burst must be
         * serviced before continuously draining the same channel. */
        if (s->pending_channels & ~(1u << ch_idx)) {
            s->pending_channels |= 1u << ch_idx;
            return;
        }
    }
}

/* Execute an admitted descriptor. Data movement remains transaction-level;
 * the peripheral may delay retirement by requesting WAIT4ENDCMD. */
static void stmp3770_dma_run_channel(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];
    uint32_t cmd = ch->loaded_cmd;

    EMU_PROF_INC(EMU_PROF_DMA_RUN);
    unsigned int command = (cmd >> CMD_COMMAND_SHIFT) & CMD_COMMAND_MASK;
    bool sense_branch = false;
    if (ch->transfer_pending) {
        stmp3770_dma_service_request(s, ch_idx);
        return;
    }

    if (command == COMMAND_DMA_SENSE && !s->is_apbx) {
        bool sense = false;

        if (s->ch_handler[ch_idx].sense_capable) {
            sense = s->ch_handler[ch_idx].handler(s, ch_idx, STMP3770_DMA_EVENT_SENSE, NULL, 0,
                                                  s->ch_handler[ch_idx].opaque) > 0;
            ch->nxtcmdar = sense ? ch->loaded_bar : ch->loaded_nxtcmdar;
            sense_branch = true;
        }
        command = COMMAND_NO_DMA_XFER;
    }

    /*
     * Perform data transfer when requested.  In MXS DMA terminology the
     * command name describes the peripheral's action: WRITE means the
     * peripheral writes to memory, READ means it reads from memory.
     */
    if (command == COMMAND_DMA_WRITE || command == COMMAND_DMA_READ) {
        uint32_t xfer_count = (cmd >> CMD_XFER_COUNT_SHIFT) & CMD_XFER_COUNT_MASK;
        hwaddr bar = ch->loaded_bar;

        /*
         * XFER_COUNT is a 16-bit byte count; a value of zero requests a
         * 64-Kbyte transfer.  BAR is a byte address, so zero is valid.
         */
        if (xfer_count == 0) {
            xfer_count = 1U << 16;
        }

        if (xfer_count > 0) {
            uint8_t* buf = ch->xfer_buf;
            bool transfer_ok = false;
            int consumed = 0;

            /* Reuse or grow per-channel pre-allocated buffer. */
            if (xfer_count > ch->xfer_buf_size) {
                g_free(ch->xfer_buf);
                ch->xfer_buf = g_malloc(xfer_count);
                ch->xfer_buf_size = xfer_count;
                buf = ch->xfer_buf;
            }

            if (command == COMMAND_DMA_WRITE) {
                /* Ensure unhandled bytes written to guest memory are zero. */
                memset(buf, 0, xfer_count);
                /*
                 * WRITE (MXS convention): peripheral -> memory.  Ask the
                 * handler to fill the buffer, then write it to guest memory
                 * at BAR.
                 */
                int handled = 0;
                if (s->ch_handler[ch_idx].handler) {
                    handled =
                        s->ch_handler[ch_idx].handler(s, ch_idx, STMP3770_DMA_EVENT_DATA_READ, buf,
                                                      xfer_count, s->ch_handler[ch_idx].opaque);
                }
                if (handled < 0) {
                    handled = 0;
                }
                if (handled > (int)xfer_count) {
                    handled = (int)xfer_count;
                }
                if ((uint32_t)handled < xfer_count) {
                    qemu_log_mask(LOG_UNIMP, "%s: channel %d only handled %u/%u write bytes\n",
                                  s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", ch_idx,
                                  handled, xfer_count);
                }
                consumed = handled;
                transfer_ok = address_space_rw(&address_space_memory, bar, MEMTXATTRS_UNSPECIFIED,
                                               buf, xfer_count, 1) == MEMTX_OK;
            } else {
                /*
                 * READ (MXS convention): memory -> peripheral.  Read the
                 * buffer from guest memory at BAR and pass it to the handler.
                 */
                int written = 0;
                transfer_ok = address_space_rw(&address_space_memory, bar, MEMTXATTRS_UNSPECIFIED,
                                               buf, xfer_count, 0) == MEMTX_OK;
                if (transfer_ok && s->ch_handler[ch_idx].handler) {
                    written =
                        s->ch_handler[ch_idx].handler(s, ch_idx, STMP3770_DMA_EVENT_DATA_WRITE, buf,
                                                      xfer_count, s->ch_handler[ch_idx].opaque);
                }
                if (written < 0) {
                    written = 0;
                }
                if (written > (int)xfer_count) {
                    written = (int)xfer_count;
                }
                if ((uint32_t)written < xfer_count) {
                    qemu_log_mask(LOG_UNIMP, "%s: channel %d only consumed %u/%u read bytes\n",
                                  s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", ch_idx,
                                  written, xfer_count);
                }
                consumed = written;
            }

            /*
             * CHn_DEBUG2 reflects the number of AHB and APB bytes still
             * remaining in the current transfer.  The AHB side is complete
             * once the memory access succeeds, while the APB side reflects
             * the portion the peripheral handler did not consume.
             */
            {
                uint32_t apb_remaining = xfer_count - (uint32_t)consumed;
                uint32_t ahb_remaining = transfer_ok ? 0 : xfer_count;
                ch->debug2 = (apb_remaining << 16) | ahb_remaining;
            }

            if (!transfer_ok) {
                s->ctrl1 |= (1U << (ch_idx + CTRL1_AHB_ERROR_IRQ_SHIFT));
                stmp3770_dma_update_irq(s, ch_idx);
                qemu_log_mask(LOG_GUEST_ERROR,
                              "%s: channel %d failed to %s %u bytes at " HWADDR_FMT_plx "\n",
                              s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", ch_idx,
                              command == COMMAND_DMA_WRITE ? "write" : "read", xfer_count, bar);
            }
        }
    }

    stmp3770_dma_finish_data(s, ch_idx, sense_branch);
}

void stmp3770_dma_complete_channel_command(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch;

    if (!s || ch_idx < 0 || ch_idx >= STMP3770_DMA_NUM_CHANNELS) {
        return;
    }

    ch = &s->ch[ch_idx];

    if (!stmp3770_dma_channel_active(s, ch_idx) || stmp3770_dma_nand_blocked(s, ch_idx)) {
        if (ch->wait4endcmd_pending) {
            ch->wait4endcmd_completion = true;
        }
        return;
    }

    if (ch->wait4endcmd_pending)
        stmp3770_dma_retire_command(s, ch_idx);
}

static void stmp3770_dma_service_channel(STMP3770DMAState* s, int ch_idx) {
    STMP3770DMAChannel* ch = &s->ch[ch_idx];
    uint32_t phore;

    if (!stmp3770_dma_channel_active(s, ch_idx) || stmp3770_dma_nand_blocked(s, ch_idx)) {
        return;
    }

    /*
     * If a WAIT4ENDCMD completion was deferred while the channel was frozen,
     * clock-gated or reset, finish it now.  If the WAIT4ENDCMD is still
     * pending but no completion has arrived yet, do nothing.
     */
    if (ch->transfer_pending) {
        stmp3770_dma_service_request(s, ch_idx);
        return;
    }
    if (ch->wait4endcmd_pending) {
        if (ch->wait4endcmd_completion) {
            stmp3770_dma_complete_channel_command(s, ch_idx);
        }
        return;
    }

    phore = (ch->sema >> SEMA_PHORE_SHIFT) & SEMA_PHORE_MASK;
    if (phore == 0 || !ch->next_valid) {
        return;
    }

    if (stmp3770_dma_load_command(s, ch_idx)) {
        stmp3770_dma_run_channel(s, ch_idx);
    }
}

/* Retiring a descriptor used to call kick recursively, including through
 * peripheral END callbacks. Drain queued channels iteratively instead.
 * A long/cyclic chain yields to the native scheduler after a bounded
 * service quantum. The continuation delay is a functional fairness
 * interval, not a claim about AHB/APB cycle timing. */
#define DMA_SERVICE_QUANTUM 256u
#define DMA_CONTINUATION_NS 1000

static void stmp3770_dma_drain(STMP3770DMAState* s) {
    if (s->dispatching)
        return;
    s->dispatching = true;
    unsigned budget = DMA_SERVICE_QUANTUM;
    uint32_t served = 0;
    while (s->pending_channels && budget--) {
        if (!(s->pending_channels & ~served))
            served = 0;
        unsigned ch = ctz32(s->pending_channels & ~served);
        served |= 1u << ch;
        s->pending_channels &= ~(1u << ch);
        stmp3770_dma_service_channel(s, (int)ch);
    }
    s->dispatching = false;
    if (s->pending_channels) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        if (now <= INT64_MAX - DMA_CONTINUATION_NS)
            timer_mod(s->continuation_timer, now + DMA_CONTINUATION_NS);
    } else {
        timer_del(s->continuation_timer);
    }
}

static void stmp3770_dma_continue(void* opaque) {
    stmp3770_dma_drain(STMP3770_DMA(opaque));
}

static void stmp3770_dma_kick_channel(STMP3770DMAState* s, int ch_idx) {
    s->pending_channels |= 1u << ch_idx;
    if (!s->dispatching && native_timer_deadline(s->continuation_timer) < 0)
        stmp3770_dma_drain(s);
}

static uint64_t dma_read_subword(uint32_t value, hwaddr offset, unsigned size) {
    unsigned shift = (offset & 3) * 8;
    uint32_t mask = (size >= 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);

    return (value >> shift) & mask;
}

static uint64_t stmp3770_dma_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770DMAState* s = STMP3770_DMA(opaque);
    hwaddr base = offset & ~0xFULL;
    int ch_idx;
    uint32_t ret;

    switch (base) {
    case REG_CTRL0:
        ret = s->ctrl0;
        return dma_read_subword(ret, offset, size);
    case REG_CTRL1:
        ret = s->ctrl1;
        return dma_read_subword(ret, offset, size);
    case REG_DEVSEL:
        ret = s->devsel;
        return dma_read_subword(ret, offset, size);
    case REG_VERSION:
        ret = DMA_VERSION;
        return dma_read_subword(ret, offset, size);
    default:
        break;
    }

    for (ch_idx = 0; ch_idx < STMP3770_DMA_NUM_CHANNELS; ch_idx++) {
        STMP3770DMAChannel* ch = &s->ch[ch_idx];
        if (base == (hwaddr)REG_CH_CURCMDAR(ch_idx)) {
            return dma_read_subword(ch->curcmdar, offset, size);
        }
        if (base == (hwaddr)REG_CH_NXTCMDAR(ch_idx)) {
            return dma_read_subword(ch->nxtcmdar, offset, size);
        }
        if (base == (hwaddr)REG_CH_CMD(ch_idx)) {
            return dma_read_subword(ch->cmd, offset, size);
        }
        if (base == (hwaddr)REG_CH_BAR(ch_idx)) {
            return dma_read_subword(ch->bar, offset, size);
        }
        if (base == (hwaddr)REG_CH_SEMA(ch_idx)) {
            /*
             * SEMA register layout (STMP3770/i.MX23):
             * - 31:24 RSVD RO
             * - 23:16 PHORE RO (current semaphore count)
             * - 15:8  RSVD RO
             * - 7:0   INCREMENT_SEMA (write-only, reads back as 0)
             */
            uint32_t phore = (ch->sema >> SEMA_PHORE_SHIFT) & SEMA_PHORE_MASK;
            uint32_t sema_read = phore << SEMA_PHORE_SHIFT;
            return dma_read_subword(sema_read, offset, size);
        }
        if (base == (hwaddr)REG_CH_DEBUG1(ch_idx)) {
            uint32_t phore = (ch->sema >> SEMA_PHORE_SHIFT) & SEMA_PHORE_MASK;
            ret = DEBUG1_RD_FIFO_EMPTY | DEBUG1_WR_FIFO_EMPTY |
                  (ch->wait4endcmd_pending ? STATEMACHINE_WAIT_END
                   : phore                 ? STATEMACHINE_XFER_COMPLETE
                                           : STATEMACHINE_IDLE) |
                  (ch->next_valid ? DEBUG1_NEXTCMDADDRVALID : 0) |
                  ((!s->is_apbx && ch_idx >= 4 && s->nand_owner == ch_idx) ? DEBUG1_NAND_LOCK : 0);
            return dma_read_subword(ret, offset, size);
        }
        if (base == (hwaddr)REG_CH_DEBUG2(ch_idx)) {
            return dma_read_subword(ch->debug2, offset, size);
        }
    }

    qemu_log_mask(LOG_GUEST_ERROR, "%s: read from unimplemented offset " HWADDR_FMT_plx "\n",
                  s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", offset);
    return 0;
}

static void stmp3770_dma_apply_sct(uint32_t* reg, uint32_t value, int sct) {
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
        *reg = value;
        break;
    }
}

static void stmp3770_dma_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770DMAState* s = STMP3770_DMA(opaque);
    int sct = (offset >> 2) & 3;
    hwaddr base = offset & ~0xFULL;
    unsigned shift = (offset & 3) * 8;
    uint32_t mask = (size >= 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);
    uint32_t full_mask = mask << shift;
    uint32_t cur;
    int ch_idx;

    switch (base) {
    case REG_CTRL0: {
        /*
         * APBH: SFTRST(31), CLKGATE(30), RESET_CHANNEL(23:16),
         *        CLKGATE_CHANNEL(15:8), FREEZE_CHANNEL(7:0)
         * APBX: SFTRST(31), CLKGATE(30), RESET_CHANNEL(23:16),
         *        RSVD(15:8), FREEZE_CHANNEL(7:0)
         */
        uint32_t ctrl0_writable = CTRL0_SFTRST | CTRL0_CLKGATE |
                                  (CTRL0_RESET_CHANNEL_MASK << CTRL0_RESET_CHANNEL_SHIFT) |
                                  (CTRL0_FREEZE_CHANNEL_MASK << CTRL0_FREEZE_CHANNEL_SHIFT);
        if (!s->is_apbx) {
            ctrl0_writable |= (CTRL0_CLKGATE_CHANNEL_MASK << CTRL0_CLKGATE_CHANNEL_SHIFT);
        }
        uint32_t wmask = ctrl0_writable & full_mask;
        uint32_t old_ctrl0 = s->ctrl0;
        uint32_t new_ctrl0;
        cur = s->ctrl0;
        stmp3770_dma_apply_sct(&cur, (uint32_t)value << shift, sct);
        new_ctrl0 = (s->ctrl0 & ~wmask) | (cur & wmask);
        /* SFTRST resets the block and eventually asserts CLKGATE. The
         * native model completes reset synchronously, but clearing SFTRST
         * alone must leave the independent clock gate closed. */
        if ((new_ctrl0 & CTRL0_SFTRST) && !(old_ctrl0 & CTRL0_SFTRST)) {
            stmp3770_dma_reset(DEVICE(s));
            return;
        }
        if (new_ctrl0 & CTRL0_SFTRST)
            new_ctrl0 |= CTRL0_CLKGATE;
        int old_nand_owner = s->nand_owner;
        /* Per-channel RESET is self-clearing: reset the channel and then
         * drop the RESET bit(s) so firmware sees them as auto-cleared. */
        {
            uint32_t reset_bits =
                (new_ctrl0 >> CTRL0_RESET_CHANNEL_SHIFT) & CTRL0_RESET_CHANNEL_MASK;
            int i;

            for (i = 0; i < STMP3770_DMA_NUM_CHANNELS; i++) {
                if (reset_bits & (1U << i)) {
                    stmp3770_dma_reset_channel(s, i);
                }
            }
            new_ctrl0 &= ~(CTRL0_RESET_CHANNEL_MASK << CTRL0_RESET_CHANNEL_SHIFT);
        }
        s->ctrl0 = new_ctrl0;
        stmp3770_dma_resume_channels(s, old_ctrl0, new_ctrl0);
        if (old_nand_owner && !s->nand_owner)
            stmp3770_dma_resume_nand_waiters(s, old_nand_owner);
        return;
    }
    case REG_CTRL1: {
        /*
         * Per PDF Table 346: bits 31:24 are RSVD RO, bits 23:0 are all RW
         * (AHB_ERROR_IRQ + CMDCMPLT_IRQ_EN + CMDCMPLT_IRQ).
         */
        uint32_t ctrl1_writable = (CTRL1_AHB_ERROR_IRQ_MASK << CTRL1_AHB_ERROR_IRQ_SHIFT) |
                                  (CTRL1_CMDCMPLT_IRQ_EN_MASK << CTRL1_CMDCMPLT_IRQ_EN_SHIFT) |
                                  (CTRL1_CMDCMPLT_IRQ_MASK << CTRL1_CMDCMPLT_IRQ_SHIFT);
        uint32_t wmask = ctrl1_writable & full_mask;
        cur = s->ctrl1;
        stmp3770_dma_apply_sct(&cur, (uint32_t)value << shift, sct);
        s->ctrl1 = (s->ctrl1 & ~wmask) | (cur & wmask);
        stmp3770_dma_update_all_irqs(s);
        return;
    }
    case REG_DEVSEL: {
        uint32_t devsel_writable = s->is_apbx ? DEVSEL_APBX_WRITABLE_MASK : 0;
        uint32_t wmask = devsel_writable & full_mask;
        cur = s->devsel;
        stmp3770_dma_apply_sct(&cur, (uint32_t)value << shift, sct);
        s->devsel = (s->devsel & ~wmask) | (cur & wmask);
        return;
    }
    default:
        break;
    }

    for (ch_idx = 0; ch_idx < STMP3770_DMA_NUM_CHANNELS; ch_idx++) {
        STMP3770DMAChannel* ch = &s->ch[ch_idx];
        if (base == (hwaddr)REG_CH_NXTCMDAR(ch_idx)) {
            cur = (ch->nxtcmdar >> shift) & mask;
            stmp3770_dma_apply_sct(&cur, (uint32_t)value, sct);
            ch->nxtcmdar = (ch->nxtcmdar & ~full_mask) | ((cur & mask) << shift);
            ch->next_valid = true;
            return;
        }
        if (base == (hwaddr)REG_CH_SEMA(ch_idx)) {
            uint32_t increment = ((uint32_t)value << shift) & SEMA_INCREMENT_MASK;
            uint32_t phore = (ch->sema >> SEMA_PHORE_SHIFT) & SEMA_PHORE_MASK;
            phore += increment;
            if (phore > SEMA_PHORE_MASK) {
                phore = SEMA_PHORE_MASK;
            }
            ch->sema = (phore << SEMA_PHORE_SHIFT);
            if (increment > 0) {
                stmp3770_dma_kick_channel(s, ch_idx);
            }
            return;
        }
    }

    qemu_log_mask(LOG_GUEST_ERROR, "%s: write to unimplemented offset " HWADDR_FMT_plx "\n",
                  s->is_apbx ? "stmp3770-apbx-dma" : "stmp3770-apbh-dma", offset);
}

static const MemoryRegionOps stmp3770_dma_ops = {
    .read = stmp3770_dma_read,
    .write = stmp3770_dma_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void stmp3770_dma_reset(DeviceState* dev) {
    STMP3770DMAState* s = STMP3770_DMA(dev);
    int i;

    s->ctrl0 = CTRL0_SFTRST | CTRL0_CLKGATE;
    s->ctrl1 = 0;
    s->devsel = 0;
    s->nand_owner = 0;
    s->pending_channels = 0;
    timer_del(s->continuation_timer);

    for (i = 0; i < STMP3770_DMA_NUM_CHANNELS; i++) {
        stmp3770_dma_reset_channel(s, i);
    }

    stmp3770_dma_update_all_irqs(s);
}

static void stmp3770_dma_init(Object* obj) {
    STMP3770DMAState* s = STMP3770_DMA(obj);
    SysBusDevice* sbd = SYS_BUS_DEVICE(obj);
    int i;

    memory_region_init_io(&s->iomem, obj, &stmp3770_dma_ops, s, object_get_typename(obj), 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    s->continuation_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, stmp3770_dma_continue, s);

    for (i = 0; i < STMP3770_DMA_NUM_CHANNELS; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
        s->ch[i].xfer_buf = NULL;
        s->ch[i].xfer_buf_size = 0;
    }
}

static void stmp3770_dma_finalize(Object* obj) {
    STMP3770DMAState* s = STMP3770_DMA(obj);
    int i;
    timer_free(s->continuation_timer);

    for (i = 0; i < STMP3770_DMA_NUM_CHANNELS; i++) {
        g_free(s->ch[i].xfer_buf);
        s->ch[i].xfer_buf = NULL;
        s->ch[i].xfer_buf_size = 0;
    }
}

static void stmp3770_apbh_dma_instance_init(Object* obj) {
    STMP3770DMAState* s = STMP3770_DMA(obj);
    s->is_apbx = false;
}

static void stmp3770_apbx_dma_instance_init(Object* obj) {
    STMP3770DMAState* s = STMP3770_DMA(obj);
    s->is_apbx = true;
}

static void native_type_stmp3770_apbh_dma_defaults(DeviceState* dev) {
    stmp3770_apbh_dma_instance_init(dev);
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static const NativeStateField dma_state_fields[] = {
    NS_WORD(STMP3770DMAState, ctrl0),
    NS_WORD(STMP3770DMAState, ctrl1),
    NS_WORD(STMP3770DMAState, devsel),
    NS_WORD(STMP3770DMAState, nand_owner),
    NS_WORD(STMP3770DMAState, pending_channels),
    NS_WORD(STMP3770DMAState, ch[0].curcmdar),
    NS_WORD(STMP3770DMAState, ch[0].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[0].cmd),
    NS_WORD(STMP3770DMAState, ch[0].bar),
    NS_WORD(STMP3770DMAState, ch[0].sema),
    NS_WORD(STMP3770DMAState, ch[0].debug1),
    NS_WORD(STMP3770DMAState, ch[0].debug2),
    NS_WORD(STMP3770DMAState, ch[0].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[0].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[0].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[0].pio_words),
    NS_WORD(STMP3770DMAState, ch[0].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[0].transfer_count),
    NS_WORD(STMP3770DMAState, ch[0].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[1].curcmdar),
    NS_WORD(STMP3770DMAState, ch[1].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[1].cmd),
    NS_WORD(STMP3770DMAState, ch[1].bar),
    NS_WORD(STMP3770DMAState, ch[1].sema),
    NS_WORD(STMP3770DMAState, ch[1].debug1),
    NS_WORD(STMP3770DMAState, ch[1].debug2),
    NS_WORD(STMP3770DMAState, ch[1].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[1].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[1].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[1].pio_words),
    NS_WORD(STMP3770DMAState, ch[1].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[1].transfer_count),
    NS_WORD(STMP3770DMAState, ch[1].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[2].curcmdar),
    NS_WORD(STMP3770DMAState, ch[2].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[2].cmd),
    NS_WORD(STMP3770DMAState, ch[2].bar),
    NS_WORD(STMP3770DMAState, ch[2].sema),
    NS_WORD(STMP3770DMAState, ch[2].debug1),
    NS_WORD(STMP3770DMAState, ch[2].debug2),
    NS_WORD(STMP3770DMAState, ch[2].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[2].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[2].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[2].pio_words),
    NS_WORD(STMP3770DMAState, ch[2].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[2].transfer_count),
    NS_WORD(STMP3770DMAState, ch[2].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[3].curcmdar),
    NS_WORD(STMP3770DMAState, ch[3].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[3].cmd),
    NS_WORD(STMP3770DMAState, ch[3].bar),
    NS_WORD(STMP3770DMAState, ch[3].sema),
    NS_WORD(STMP3770DMAState, ch[3].debug1),
    NS_WORD(STMP3770DMAState, ch[3].debug2),
    NS_WORD(STMP3770DMAState, ch[3].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[3].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[3].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[3].pio_words),
    NS_WORD(STMP3770DMAState, ch[3].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[3].transfer_count),
    NS_WORD(STMP3770DMAState, ch[3].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[4].curcmdar),
    NS_WORD(STMP3770DMAState, ch[4].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[4].cmd),
    NS_WORD(STMP3770DMAState, ch[4].bar),
    NS_WORD(STMP3770DMAState, ch[4].sema),
    NS_WORD(STMP3770DMAState, ch[4].debug1),
    NS_WORD(STMP3770DMAState, ch[4].debug2),
    NS_WORD(STMP3770DMAState, ch[4].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[4].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[4].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[4].pio_words),
    NS_WORD(STMP3770DMAState, ch[4].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[4].transfer_count),
    NS_WORD(STMP3770DMAState, ch[4].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[5].curcmdar),
    NS_WORD(STMP3770DMAState, ch[5].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[5].cmd),
    NS_WORD(STMP3770DMAState, ch[5].bar),
    NS_WORD(STMP3770DMAState, ch[5].sema),
    NS_WORD(STMP3770DMAState, ch[5].debug1),
    NS_WORD(STMP3770DMAState, ch[5].debug2),
    NS_WORD(STMP3770DMAState, ch[5].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[5].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[5].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[5].pio_words),
    NS_WORD(STMP3770DMAState, ch[5].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[5].transfer_count),
    NS_WORD(STMP3770DMAState, ch[5].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[6].curcmdar),
    NS_WORD(STMP3770DMAState, ch[6].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[6].cmd),
    NS_WORD(STMP3770DMAState, ch[6].bar),
    NS_WORD(STMP3770DMAState, ch[6].sema),
    NS_WORD(STMP3770DMAState, ch[6].debug1),
    NS_WORD(STMP3770DMAState, ch[6].debug2),
    NS_WORD(STMP3770DMAState, ch[6].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[6].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[6].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[6].pio_words),
    NS_WORD(STMP3770DMAState, ch[6].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[6].transfer_count),
    NS_WORD(STMP3770DMAState, ch[6].transfer_offset),
    NS_WORD(STMP3770DMAState, ch[7].curcmdar),
    NS_WORD(STMP3770DMAState, ch[7].nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[7].cmd),
    NS_WORD(STMP3770DMAState, ch[7].bar),
    NS_WORD(STMP3770DMAState, ch[7].sema),
    NS_WORD(STMP3770DMAState, ch[7].debug1),
    NS_WORD(STMP3770DMAState, ch[7].debug2),
    NS_WORD(STMP3770DMAState, ch[7].loaded_nxtcmdar),
    NS_WORD(STMP3770DMAState, ch[7].loaded_cmd),
    NS_WORD(STMP3770DMAState, ch[7].loaded_bar),
    NS_WORD(STMP3770DMAState, ch[7].pio_words),
    NS_WORD(STMP3770DMAState, ch[7].num_pio_words),
    NS_WORD(STMP3770DMAState, ch[7].transfer_count),
    NS_WORD(STMP3770DMAState, ch[7].transfer_offset),
    NS_LONG(STMP3770DMAState, ch[0].generation),
    NS_FLAG(STMP3770DMAState, ch[0].next_valid),
    NS_FLAG(STMP3770DMAState, ch[0].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[0].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[0].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[1].generation),
    NS_FLAG(STMP3770DMAState, ch[1].next_valid),
    NS_FLAG(STMP3770DMAState, ch[1].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[1].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[1].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[2].generation),
    NS_FLAG(STMP3770DMAState, ch[2].next_valid),
    NS_FLAG(STMP3770DMAState, ch[2].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[2].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[2].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[3].generation),
    NS_FLAG(STMP3770DMAState, ch[3].next_valid),
    NS_FLAG(STMP3770DMAState, ch[3].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[3].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[3].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[4].generation),
    NS_FLAG(STMP3770DMAState, ch[4].next_valid),
    NS_FLAG(STMP3770DMAState, ch[4].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[4].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[4].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[5].generation),
    NS_FLAG(STMP3770DMAState, ch[5].next_valid),
    NS_FLAG(STMP3770DMAState, ch[5].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[5].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[5].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[6].generation),
    NS_FLAG(STMP3770DMAState, ch[6].next_valid),
    NS_FLAG(STMP3770DMAState, ch[6].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[6].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[6].transfer_pending),
    NS_LONG(STMP3770DMAState, ch[7].generation),
    NS_FLAG(STMP3770DMAState, ch[7].next_valid),
    NS_FLAG(STMP3770DMAState, ch[7].wait4endcmd_pending),
    NS_FLAG(STMP3770DMAState, ch[7].wait4endcmd_completion),
    NS_FLAG(STMP3770DMAState, ch[7].transfer_pending),
};
static bool validate_dma_state(const DeviceState* device) {
    const STMP3770DMAState* s = (const STMP3770DMAState*)device;
    if (s->pending_channels & ~0xffu ||
        (s->nand_owner && (s->nand_owner < 4 || s->nand_owner >= 8)) ||
        (s->parent_obj.base == 0x80024000u && s->nand_owner))
        return false;
    for (unsigned i = 0; i < ARRAY_SIZE(s->ch); ++i) {
        const STMP3770DMAChannel* c = &s->ch[i];
        if (c->num_pio_words > 15 || c->transfer_count > 65536 ||
            c->transfer_offset > c->transfer_count ||
            (c->transfer_pending &&
             (c->transfer_offset == c->transfer_count || c->wait4endcmd_pending)) ||
            (c->wait4endcmd_completion && !c->wait4endcmd_pending))
            return false;
    }
    return true;
}

const NativeDeviceType native_type_stmp3770_apbh_dma = {
    .name = TYPE_STMP3770_APBH_DMA,
    .bytes = sizeof(STMP3770DMAState),
    .init = stmp3770_dma_init,
    .defaults = native_type_stmp3770_apbh_dma_defaults,
    .realize = NULL,
    .reset = stmp3770_dma_reset,
    .finalize = stmp3770_dma_finalize,
    .unrealize = NULL,
    .copy_state = native_device_copy_fields,
    .state_fields = dma_state_fields,
    .state_field_count = ARRAY_SIZE(dma_state_fields),
    .state_version = 2,
    .validate_state = validate_dma_state,
};

static void native_type_stmp3770_apbx_dma_defaults(DeviceState* dev) {
    stmp3770_apbx_dma_instance_init(dev);
}

const NativeDeviceType native_type_stmp3770_apbx_dma = {
    .name = TYPE_STMP3770_APBX_DMA,
    .bytes = sizeof(STMP3770DMAState),
    .init = stmp3770_dma_init,
    .defaults = native_type_stmp3770_apbx_dma_defaults,
    .realize = NULL,
    .reset = stmp3770_dma_reset,
    .finalize = stmp3770_dma_finalize,
    .unrealize = NULL,
    .copy_state = native_device_copy_fields,
    .state_fields = dma_state_fields,
    .state_field_count = ARRAY_SIZE(dma_state_fields),
    .state_version = 2,
    .validate_state = validate_dma_state,
};
