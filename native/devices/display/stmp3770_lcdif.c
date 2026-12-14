/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "device_state.h"
#include "aspem_platform.h"
/*
 * STMP3770 LCD Interface (LCDIF) emulation
 *
 * Based on STMP3770 Reference Manual Chapter 18
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License
 * for more details.
 */

#include "hw/stmp3770_profile.h"
#include "hw/display/stmp3770_lcdif.h"

#define LCDIF_VERSION 0x02000000

/* Register offsets */
#define REG_CTRL0 0x000
#define REG_CTRL0_SET 0x004
#define REG_CTRL0_CLR 0x008
#define REG_CTRL0_TOG 0x00C
#define REG_CTRL1 0x010
#define REG_CTRL1_SET 0x014
#define REG_CTRL1_CLR 0x018
#define REG_CTRL1_TOG 0x01C
#define REG_TIMING 0x020
#define REG_VDCTRL0 0x030
#define REG_VDCTRL0_SET 0x034
#define REG_VDCTRL0_CLR 0x038
#define REG_VDCTRL0_TOG 0x03C
#define REG_VDCTRL1 0x040
#define REG_VDCTRL2 0x050
#define REG_VDCTRL3 0x060
#define REG_DVICTRL0 0x070
#define REG_DVICTRL1 0x080
#define REG_DVICTRL2 0x090
#define REG_DVICTRL3 0x0A0
#define REG_DATA 0x0B0
#define REG_STAT 0x0C0
#define REG_VERSION 0x0D0
#define REG_DEBUG0 0x0E0

/* CTRL0 bits */
#define CTRL0_SFTRST (1U << 31)
#define CTRL0_CLKGATE (1U << 30)
#define CTRL0_READ_WRITEB (1U << 29)
#define CTRL0_WAIT_FOR_VSYNC_EDGE (1U << 28)
#define CTRL0_DATA_SHIFT_DIR (1U << 27)
#define CTRL0_SHIFT_NUM_BITS_MASK (3U << 25)
#define CTRL0_DVI_MODE (1U << 24)
#define CTRL0_BYPASS_COUNT (1U << 23)
#define CTRL0_DATA_SWIZZLE_MASK (3U << 21)
#define CTRL0_VSYNC_MODE (1U << 20)
#define CTRL0_DOTCLK_MODE (1U << 19)
#define CTRL0_DATA_SELECT (1U << 18)
#define CTRL0_WORD_LENGTH (1U << 17)
#define CTRL0_RUN (1U << 16)
#define CTRL0_COUNT_MASK 0xFFFF
#define CTRL0_WRITABLE_MASK 0xFFFFFFFFU

/* CTRL1 bits */
#define CTRL1_OVERFLOW_IRQ_EN (1U << 15)
#define CTRL1_UNDERFLOW_IRQ_EN (1U << 14)
#define CTRL1_CUR_FRAME_DONE_IRQ_EN (1U << 13)
#define CTRL1_VSYNC_EDGE_IRQ_EN (1U << 12)
#define CTRL1_OVERFLOW_IRQ (1U << 11)
#define CTRL1_UNDERFLOW_IRQ (1U << 10)
#define CTRL1_CUR_FRAME_DONE_IRQ (1U << 9)
#define CTRL1_VSYNC_EDGE_IRQ (1U << 8)

#define CTRL1_IRQ_EN_MASK                                                                          \
    (CTRL1_OVERFLOW_IRQ_EN | CTRL1_UNDERFLOW_IRQ_EN | CTRL1_CUR_FRAME_DONE_IRQ_EN |                \
     CTRL1_VSYNC_EDGE_IRQ_EN)
#define CTRL1_IRQ_MASK                                                                             \
    (CTRL1_OVERFLOW_IRQ | CTRL1_UNDERFLOW_IRQ | CTRL1_CUR_FRAME_DONE_IRQ | CTRL1_VSYNC_EDGE_IRQ)
#define CTRL1_WRITABLE_MASK 0x000FFFFFU
#define CTRL1_RESET_VALUE (0xFU << 16)

#define VDCTRL0_WRITABLE_MASK 0x3F3803FFU
#define VDCTRL3_WRITABLE_MASK 0x01FFF1FFU
#define DVICTRL1_WRITABLE_MASK 0x3FFFFFFFU
#define DVICTRL3_WRITABLE_MASK 0x03FF03FFU

/* IRQ bits */
#define IRQ_VSYNC (1U << 0)
#define IRQ_CUR_FRAME_DONE (1U << 1)
#define IRQ_UNDERFLOW (1U << 2)
#define IRQ_OVERFLOW (1U << 3)

/* STAT bits */
#define STAT_PRESENT (1U << 31)
#define STAT_DMA_REQ (1U << 30)
#define STAT_RXFIFO_FULL (1U << 29)
#define STAT_RXFIFO_EMPTY (1U << 28)
#define STAT_TXFIFO_FULL (1U << 27)
#define STAT_TXFIFO_EMPTY (1U << 26)
#define STAT_BUSY (1U << 25)
#define STAT_DVI_CURRENT_FIELD (1U << 24)
#define STAT_RESET_VALUE (STAT_PRESENT | STAT_RXFIFO_EMPTY)
#define DEBUG0_RESET_VALUE 0x0E810000U

#define REFRESH_RATE_HZ 60

static inline bool lcdif_enabled(STMP3770LCDIFState* s) {
    return (s->ctrl0 & (CTRL0_SFTRST | CTRL0_CLKGATE)) == 0 && (s->ctrl0 & CTRL0_RUN) != 0;
}

static uint32_t lcdif_status(STMP3770LCDIFState* s) {
    uint32_t status = STAT_RESET_VALUE;

    if (lcdif_enabled(s) && ((s->ctrl0 & CTRL0_COUNT_MASK) || (s->ctrl0 & CTRL0_BYPASS_COUNT))) {
        status |= STAT_DMA_REQ;
        if (!(s->ctrl0 & CTRL0_READ_WRITEB))
            status |= STAT_TXFIFO_EMPTY;
    }
    return status;
}

static void lcdif_update_irq(STMP3770LCDIFState* s) {
    bool pending = (s->irq & s->irq_en) != 0;
    qemu_set_irq(s->irq_out, pending);
}

static uint32_t lcdif_ctrl1_to_irq_en(uint32_t ctrl1) {
    uint32_t irq_en = 0;

    if (ctrl1 & CTRL1_VSYNC_EDGE_IRQ_EN) {
        irq_en |= IRQ_VSYNC;
    }
    if (ctrl1 & CTRL1_CUR_FRAME_DONE_IRQ_EN) {
        irq_en |= IRQ_CUR_FRAME_DONE;
    }
    if (ctrl1 & CTRL1_UNDERFLOW_IRQ_EN) {
        irq_en |= IRQ_UNDERFLOW;
    }
    if (ctrl1 & CTRL1_OVERFLOW_IRQ_EN) {
        irq_en |= IRQ_OVERFLOW;
    }

    return irq_en;
}

static uint32_t lcdif_irq_to_ctrl1(uint32_t irq) {
    uint32_t ctrl1 = 0;

    if (irq & IRQ_VSYNC) {
        ctrl1 |= CTRL1_VSYNC_EDGE_IRQ;
    }
    if (irq & IRQ_CUR_FRAME_DONE) {
        ctrl1 |= CTRL1_CUR_FRAME_DONE_IRQ;
    }
    if (irq & IRQ_UNDERFLOW) {
        ctrl1 |= CTRL1_UNDERFLOW_IRQ;
    }
    if (irq & IRQ_OVERFLOW) {
        ctrl1 |= CTRL1_OVERFLOW_IRQ;
    }

    return ctrl1;
}

static uint32_t lcdif_ctrl1_status_to_irq(uint32_t ctrl1) {
    uint32_t irq = 0;

    if (ctrl1 & CTRL1_VSYNC_EDGE_IRQ) {
        irq |= IRQ_VSYNC;
    }
    if (ctrl1 & CTRL1_CUR_FRAME_DONE_IRQ) {
        irq |= IRQ_CUR_FRAME_DONE;
    }
    if (ctrl1 & CTRL1_UNDERFLOW_IRQ) {
        irq |= IRQ_UNDERFLOW;
    }
    if (ctrl1 & CTRL1_OVERFLOW_IRQ) {
        irq |= IRQ_OVERFLOW;
    }

    return irq;
}

static void lcdif_panel_seek_start(STMP3770LCDIFState* s) {
    s->panel_x = s->panel_x_start;
    s->panel_y = s->panel_y_start;
}

static void lcdif_panel_reset_window(STMP3770LCDIFState* s) {
    s->panel_x_start = 0;
    s->panel_x_end = STMP3770_LCDIF_PANEL_WIDTH - 1;
    s->panel_y_start = 0;
    s->panel_y_end = STMP3770_LCDIF_PANEL_HEIGHT - 1;
    lcdif_panel_seek_start(s);
}

static void lcdif_panel_advance(STMP3770LCDIFState* s) {
    if (s->panel_x < s->panel_x_end) {
        s->panel_x++;
        return;
    }

    s->panel_x = s->panel_x_start;
    if (s->panel_y < s->panel_y_end) {
        s->panel_y++;
    }
}

static uint16_t lcdif_panel_clamp_x(uint32_t x) {
    return MIN(x, STMP3770_LCDIF_PANEL_WIDTH - 1);
}

static uint16_t lcdif_panel_clamp_y(uint32_t y) {
    return MIN(y, STMP3770_LCDIF_PANEL_HEIGHT - 1);
}

static void lcdif_panel_finish_param(STMP3770LCDIFState* s) {
    uint32_t start = (s->panel_param[0] << 8) | s->panel_param[1];
    uint32_t end = (s->panel_param[2] << 8) | s->panel_param[3];

    if (end < start) {
        uint32_t tmp = start;
        start = end;
        end = tmp;
    }

    switch (s->panel_param_cmd) {
    case 0x2A: /* Column address set: panel columns are 3 byte-wide. */
        s->panel_x_start = lcdif_panel_clamp_x(start * 3);
        s->panel_x_end = lcdif_panel_clamp_x(end * 3 + 2);
        break;
    case 0x2B: /* Page/row address set. */
        s->panel_y_start = lcdif_panel_clamp_y(start);
        s->panel_y_end = lcdif_panel_clamp_y(end);
        break;
    default:
        break;
    }

    s->panel_param_cmd = 0;
    s->panel_param_len = 0;
    lcdif_panel_seek_start(s);
}

static void lcdif_panel_command_byte(STMP3770LCDIFState* s, uint8_t value) {
    s->panel_cmd = value;

    switch (value) {
    case 0x01: /* Software reset: reset panel commands, retain DDRAM. */
        s->display_on = false;
        s->panel_sleep = true;
        s->panel_interface = 0;
        s->first_read_dummy_pending = false;
        lcdif_panel_reset_window(s);
        s->panel_dirty = true;
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        break;
    case 0x10: /* Sleep in: stop scanning without clearing DDRAM. */
    case 0x11: /* Sleep out: display enable is independent. */
        s->panel_sleep = value == 0x10;
        s->panel_dirty = true;
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        break;
    case 0x2A: /* Column address set. */
    case 0x2B: /* Page/row address set. */
        s->panel_param_cmd = value;
        s->panel_param_len = 0;
        break;
    case 0x3A: /* DDRAM interface format, one parameter byte. */
        s->panel_param_cmd = value;
        s->panel_param_len = 0;
        break;
    case 0x2C: /* Memory write. */
    case 0x2E: /* Memory read. */
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        lcdif_panel_seek_start(s);
        break;
    case 0x28: /* Display off: the glass goes blank. */
        s->display_on = false;
        s->panel_dirty = true;
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        break;
    case 0x29: /* Display on. */
        s->display_on = true;
        s->panel_dirty = true;
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        break;
    default:
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        break;
    }
}

static void lcdif_panel_write_pixel_byte(STMP3770LCDIFState* s, uint8_t value) {
    if (s->panel_x < STMP3770_LCDIF_PANEL_WIDTH && s->panel_y < STMP3770_LCDIF_PANEL_HEIGHT) {
        uint32_t offset = s->panel_y * STMP3770_LCDIF_PANEL_WIDTH + s->panel_x;

        if (s->panel_vram[offset] != value) {
            s->panel_vram[offset] = value;
            s->panel_dirty = true;
        }
    }
    lcdif_panel_advance(s);
}

static uint8_t lcdif_panel_read_pixel_byte(STMP3770LCDIFState* s) {
    uint8_t value = 0;

    if (s->panel_x < STMP3770_LCDIF_PANEL_WIDTH && s->panel_y < STMP3770_LCDIF_PANEL_HEIGHT) {
        value = s->panel_vram[s->panel_y * STMP3770_LCDIF_PANEL_WIDTH + s->panel_x];
    }
    lcdif_panel_advance(s);
    return value;
}

/* ST7586S v1.1a Fig. 3: legal 3-bit gray codes 7/4/2/0 are
 * black/dark/light/white. The frontend uses 0=ink, 255=glass.
 * Reserved codes are outside the verified stock path; report and use white.
 */
static uint8_t lcdif_panel_packed_gray(uint8_t code) {
    switch (code) {
    case 7:
        return 0;
    case 4:
        return 85;
    case 2:
        return 170;
    case 0:
        return 255;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770_lcdif: reserved packed gray code %u\n", code);
        return 255;
    }
}

static void lcdif_panel_data_byte(STMP3770LCDIFState* s, uint8_t value) {
    if (s->panel_param_cmd == 0x3A) {
        s->panel_interface = value;
        s->panel_param_cmd = 0;
        s->panel_param_len = 0;
        return;
    }
    if (s->panel_param_cmd != 0) {
        if (s->panel_param_len < sizeof(s->panel_param)) {
            s->panel_param[s->panel_param_len++] = value;
        }
        if (s->panel_param_len == sizeof(s->panel_param)) {
            lcdif_panel_finish_param(s);
        }
        return;
    }

    if (s->panel_cmd == 0x2C) {
        if (s->panel_interface == 0x02) {
            lcdif_panel_write_pixel_byte(s, lcdif_panel_packed_gray((value >> 5) & 7));
            lcdif_panel_write_pixel_byte(s, lcdif_panel_packed_gray((value >> 2) & 7));
            lcdif_panel_write_pixel_byte(s, 255 - (value & 3) * 85);
        } else {
            /* Preserve the pre-existing default/ExistOS 0x07 byte path.
             * This compatibility path is not a specification of other modes.
             */
            lcdif_panel_write_pixel_byte(s, value);
        }
    }
}

static uint8_t lcdif_panel_read_data_byte(STMP3770LCDIFState* s) {
    switch (s->panel_cmd) {
    case 0x2E:
        return lcdif_panel_read_pixel_byte(s);
    case 0xDA:
        return 0x00;
    case 0xDB:
        return 0x80;
    case 0xDC:
        return 0x00;
    default:
        return 0;
    }
}

static void lcdif_panel_write(STMP3770LCDIFState* s, const uint8_t* buf, size_t len,
                              bool data_select) {
    size_t i;

    for (i = 0; i < len; i++) {
        if (data_select) {
            lcdif_panel_data_byte(s, buf[i]);
        } else {
            lcdif_panel_command_byte(s, buf[i]);
        }
    }
}

static void lcdif_panel_read(STMP3770LCDIFState* s, uint8_t* buf, size_t len) {
    size_t i;

    for (i = 0; i < len; i++) {
        buf[i] = lcdif_panel_read_data_byte(s);
    }
}

static void lcdif_refresh(void* opaque) {
    STMP3770LCDIFState* s = opaque;
    int64_t t0 = EMU_PROF_TIME_START();

    if (lcdif_enabled(s)) {
        s->irq |= IRQ_VSYNC;
        lcdif_update_irq(s);
    }

    timer_mod(s->refresh_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + NS_PER_SEC / REFRESH_RATE_HZ);

    EMU_PROF_INC(EMU_PROF_LCDIF_REFRESH);
    EMU_PROF_TIME_END(EMU_PROF_LCDIF_REFRESH, t0);
}

static void lcdif_apply_sct(uint32_t* reg, uint32_t value, int sct) {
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

static void lcdif_soft_reset(STMP3770LCDIFState* s) {
    uint32_t panel_reset = s->ctrl1 & 1;

    s->ctrl0 = CTRL0_SFTRST | CTRL0_CLKGATE;
    s->ctrl1 = CTRL1_RESET_VALUE | panel_reset;
    s->cur_buf = 0;
    s->next_buf = 0;
    memset(s->timing, 0, sizeof(s->timing));
    s->vdctrl0 = 0;
    s->vdctrl1 = 0;
    s->vdctrl2 = 0;
    s->vdctrl3 = 0;
    s->hw_timing = 0;
    memset(s->vdctrl, 0, sizeof(s->vdctrl));
    memset(s->dvctrl, 0, sizeof(s->dvctrl));
    s->irq = 0;
    s->irq_en = 0;
    s->width = 0;
    s->height = 0;
    s->dma_pio_ctrl = 0;
    lcdif_update_irq(s);
}

static void lcdif_data_swizzle(STMP3770LCDIFState* s, uint8_t data[4], uint8_t* valid_bytes) {
    uint8_t tmp;
    uint8_t valid = *valid_bytes;

    switch ((s->ctrl0 & CTRL0_DATA_SWIZZLE_MASK) >> 21) {
    case 1:
        tmp = data[0];
        data[0] = data[3];
        data[3] = tmp;
        tmp = data[1];
        data[1] = data[2];
        data[2] = tmp;
        valid = ((valid & 0x1) << 3) | ((valid & 0x2) << 1) | ((valid & 0x4) >> 1) |
                ((valid & 0x8) >> 3);
        break;
    case 2:
        tmp = data[0];
        data[0] = data[2];
        data[2] = tmp;
        tmp = data[1];
        data[1] = data[3];
        data[3] = tmp;
        valid = ((valid & 0x3) << 2) | ((valid & 0xc) >> 2);
        break;
    case 3:
        tmp = data[0];
        data[0] = data[1];
        data[1] = tmp;
        tmp = data[2];
        data[2] = data[3];
        data[3] = tmp;
        valid = ((valid & 0x5) << 1) | ((valid & 0xa) >> 1);
        break;
    default:
        break;
    }

    *valid_bytes = valid;
}

static void lcdif_data_shift(STMP3770LCDIFState* s, uint8_t data[4]) {
    unsigned int shift = (s->ctrl0 & CTRL0_SHIFT_NUM_BITS_MASK) >> 25;
    unsigned int i;

    if (!shift) {
        return;
    }

    if (s->ctrl0 & CTRL0_WORD_LENGTH) {
        for (i = 0; i < 4; i++) {
            data[i] = (s->ctrl0 & CTRL0_DATA_SHIFT_DIR) ? data[i] >> shift : data[i] << shift;
        }
        return;
    }

    for (i = 0; i < 4; i += 2) {
        uint16_t word = data[i] | ((uint16_t)data[i + 1] << 8);

        word = (s->ctrl0 & CTRL0_DATA_SHIFT_DIR) ? word >> shift : word << shift;
        data[i] = word;
        data[i + 1] = word >> 8;
    }
}

/* Functional system-mode transfer limit. There is no modeled preload FIFO;
 * writes while stopped are not driven onto the panel bus. BYPASS retains the
 * old unbounded functional path, not cycle-accurate streaming.
 */
static unsigned int lcdif_transfer_words_remaining(STMP3770LCDIFState* s) {
    if (!lcdif_enabled(s)) {
        return 0;
    }
    if (s->ctrl0 & CTRL0_BYPASS_COUNT) {
        return UINT_MAX;
    }
    return s->ctrl0 & CTRL0_COUNT_MASK;
}

static unsigned int lcdif_panel_write_packed(STMP3770LCDIFState* s, uint8_t data[4],
                                             uint8_t valid_bytes, bool data_select,
                                             unsigned int max_words) {
    uint8_t packed[4];
    uint8_t byte_packing = (s->ctrl1 >> 16) & 0xf;
    unsigned int i;
    unsigned int packed_len = 0;
    unsigned int words = 0;

    valid_bytes &= byte_packing;
    lcdif_data_swizzle(s, data, &valid_bytes);
    lcdif_data_shift(s, data);
    if (s->ctrl0 & CTRL0_WORD_LENGTH) {
        for (i = 0; i < 4; i++) {
            if ((valid_bytes & (1U << i)) && words < max_words) {
                packed[packed_len++] = data[i];
                words++;
            }
        }
    } else {
        for (i = 0; i < 4; i += 2) {
            if ((valid_bytes & (3U << i)) == (3U << i) && words < max_words) {
                packed[packed_len++] = data[i];
                packed[packed_len++] = data[i + 1];
                words++;
            }
        }
    }

    lcdif_panel_write(s, packed, packed_len, data_select);
    return words;
}

static void lcdif_consume_data_words(STMP3770LCDIFState* s, unsigned int words) {
    uint32_t count;

    if (!words || !(s->ctrl0 & CTRL0_RUN) || (s->ctrl0 & CTRL0_BYPASS_COUNT)) {
        return;
    }

    count = s->ctrl0 & CTRL0_COUNT_MASK;
    if (words >= count) {
        s->ctrl0 &= ~(CTRL0_RUN | CTRL0_COUNT_MASK);
    } else {
        s->ctrl0 = (s->ctrl0 & ~CTRL0_COUNT_MASK) | (count - words);
    }
}

static void lcdif_panel_read_for_fifo(STMP3770LCDIFState* s, uint8_t* buf, size_t len) {
    if (s->first_read_dummy_pending) {
        uint8_t dummy;

        lcdif_panel_read(s, &dummy, sizeof(dummy));
        s->first_read_dummy_pending = false;
    }
    lcdif_panel_read(s, buf, len);
}

static uint64_t lcdif_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770LCDIFState* s = opaque;

    if (offset != REG_DATA && size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-lcdif: unsupported read size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return 0;
    }
    if (offset == REG_DATA && size != 1 && size != 2 && size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-lcdif: unsupported data read size %u\n", size);
        return 0;
    }

    switch (offset) {
    case REG_CTRL0:
        return s->ctrl0;
    case REG_CTRL1:
        return (s->ctrl1 & ~CTRL1_IRQ_MASK) | lcdif_irq_to_ctrl1(s->irq);
    case REG_TIMING:
        return s->hw_timing;
    case REG_VDCTRL0:
        return s->vdctrl[0];
    case REG_VDCTRL1:
        return s->vdctrl[1];
    case REG_VDCTRL2:
        return s->vdctrl[2];
    case REG_VDCTRL3:
        return s->vdctrl[3];
    case REG_DVICTRL0:
        return s->dvctrl[0];
    case REG_DVICTRL1:
        return s->dvctrl[1];
    case REG_DVICTRL2:
        return s->dvctrl[2];
    case REG_DVICTRL3:
        return s->dvctrl[3];
    case REG_DATA: {
        uint8_t data[4] = {0};
        uint32_t value = 0;
        unsigned int i;
        unsigned int width = (s->ctrl0 & CTRL0_WORD_LENGTH) ? 1 : 2;
        unsigned int remaining = lcdif_transfer_words_remaining(s);
        unsigned int actual = MIN(size, (uint64_t)remaining * width);
        if ((s->ctrl0 & CTRL0_READ_WRITEB) && actual) {
            lcdif_panel_read_for_fifo(s, data, actual);
            lcdif_consume_data_words(s, DIV_ROUND_UP(actual, width));
        }
        for (i = 0; i < size; i++) {
            value |= (uint32_t)data[i] << (i * 8);
        }
        return value;
    }
    case REG_STAT:
        return lcdif_status(s);
    case REG_VERSION:
        return LCDIF_VERSION;
    case REG_DEBUG0:
        return DEBUG0_RESET_VALUE;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-lcdif: read from unimplemented offset " HWADDR_FMT_plx "\n",
                      offset);
        return 0;
    }
}

static void lcdif_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770LCDIFState* s = opaque;
    int sct = (offset >> 2) & 3;
    hwaddr base = offset & ~0xC;

    if (offset != REG_DATA && size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-lcdif: unsupported write size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return;
    }
    if (offset == REG_DATA && size != 1 && size != 2 && size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "stmp3770-lcdif: unsupported data write size %u\n", size);
        return;
    }

    if (base == REG_CTRL0) {
        uint32_t old_ctrl0 = s->ctrl0;
        uint32_t streaming_modes = CTRL0_VSYNC_MODE | CTRL0_DOTCLK_MODE | CTRL0_DVI_MODE;

        lcdif_apply_sct(&s->ctrl0, (uint32_t)value & CTRL0_WRITABLE_MASK, sct);
        if (old_ctrl0 & CTRL0_RUN) {
            s->ctrl0 = (s->ctrl0 & ~CTRL0_DATA_SELECT) | (old_ctrl0 & CTRL0_DATA_SELECT);
        }
        if (!(old_ctrl0 & CTRL0_RUN) && (s->ctrl0 & CTRL0_RUN) && (s->ctrl0 & CTRL0_READ_WRITEB) &&
            (s->ctrl1 & (1U << 4))) {
            s->first_read_dummy_pending = true;
        }
        if ((old_ctrl0 & (CTRL0_RUN | CTRL0_BYPASS_COUNT)) == (CTRL0_RUN | CTRL0_BYPASS_COUNT) &&
            (old_ctrl0 & streaming_modes & ~(s->ctrl0 & streaming_modes))) {
            s->ctrl0 &= ~CTRL0_RUN;
        }
        /*
         * Hardware ties CLKGATE to SFTRST: asserting reset automatically
         * gates the clock, so firmware polls CLKGATE after setting SFTRST.
         */
        if (s->ctrl0 & CTRL0_SFTRST)
            lcdif_soft_reset(s);
        else
            stmp3770_dma_request_channel(s->dma, s->dma_channel);
        return;
    }

    if (base == REG_CTRL1) {
        uint32_t old_ctrl1 = s->ctrl1;

        lcdif_apply_sct(&s->ctrl1, (uint32_t)value & CTRL1_WRITABLE_MASK, sct);
        if (s->ctrl0 & CTRL0_RUN) {
            s->ctrl1 = (s->ctrl1 & ~2U) | (old_ctrl1 & 2U);
        }
        if (sct == 0) {
            s->irq = lcdif_ctrl1_status_to_irq(s->ctrl1);
        } else if (sct == 1) {
            s->irq |= lcdif_ctrl1_status_to_irq((uint32_t)value);
        } else if (sct == 2) {
            s->irq &= ~lcdif_ctrl1_status_to_irq((uint32_t)value);
        } else {
            s->irq ^= lcdif_ctrl1_status_to_irq((uint32_t)value);
        }
        s->ctrl1 = (s->ctrl1 & ~CTRL1_IRQ_MASK) | lcdif_irq_to_ctrl1(s->irq);
        s->irq_en = lcdif_ctrl1_to_irq_en(s->ctrl1);
        lcdif_update_irq(s);
        stmp3770_dma_request_channel(s->dma, s->dma_channel);
        return;
    }

    if (base == REG_VDCTRL0) {
        lcdif_apply_sct(&s->vdctrl[0], (uint32_t)value & VDCTRL0_WRITABLE_MASK, sct);
        return;
    }

    if (sct != 0) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-lcdif: write to undocumented alias " HWADDR_FMT_plx "\n", offset);
        return;
    }

    switch (offset) {
    case REG_TIMING:
        s->hw_timing = (uint32_t)value;
        break;
    case REG_VDCTRL1:
        s->vdctrl[1] = (uint32_t)value;
        break;
    case REG_VDCTRL2:
        s->vdctrl[2] = (uint32_t)value;
        break;
    case REG_VDCTRL3:
        s->vdctrl[3] = (uint32_t)value & VDCTRL3_WRITABLE_MASK;
        break;
    case REG_DVICTRL0:
        s->dvctrl[0] = (uint32_t)value;
        break;
    case REG_DVICTRL1:
        s->dvctrl[1] = (uint32_t)value & DVICTRL1_WRITABLE_MASK;
        break;
    case REG_DVICTRL2:
        s->dvctrl[2] = (uint32_t)value & DVICTRL1_WRITABLE_MASK;
        break;
    case REG_DVICTRL3:
        s->dvctrl[3] = (uint32_t)value & DVICTRL3_WRITABLE_MASK;
        break;
    case REG_DATA: {
        uint8_t data[4] = {0};
        bool data_select = (s->ctrl0 & CTRL0_DATA_SELECT) != 0;
        unsigned int i;

        for (i = 0; i < size; i++) {
            data[i] = value >> (i * 8);
        }
        if (!(s->ctrl0 & CTRL0_READ_WRITEB))
            lcdif_consume_data_words(
                s, lcdif_panel_write_packed(s, data, (1U << size) - 1, data_select,
                                            lcdif_transfer_words_remaining(s)));
        break;
    }
    case REG_STAT:
    case REG_VERSION:
    case REG_DEBUG0:
        /* Read-only. */
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-lcdif: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
        break;
    }
}

/* Requests are functional system-bus transactions, not a timed
 * LCDIF preload FIFO. The four-byte packing/swizzle unit must stay
 * intact for sparse byte lanes or non-linear swizzle. */
static size_t lcdif_dma_request(void* opaque, bool to_memory) {
    STMP3770LCDIFState* s = STMP3770_LCDIF(opaque);
    unsigned int remaining = lcdif_transfer_words_remaining(s);
    unsigned int width = (s->ctrl0 & CTRL0_WORD_LENGTH) ? 1 : 2;
    if (!remaining || to_memory != ((s->ctrl0 & CTRL0_READ_WRITEB) != 0))
        return 0;
    if (to_memory ||
        ((s->ctrl1 & (0xfu << 16)) == (0xfu << 16) && !(s->ctrl0 & CTRL0_DATA_SWIZZLE_MASK)))
        return MIN((uint64_t)remaining * width, 64u);
    return 4;
}

static int stmp3770_lcdif_dma_handler(STMP3770DMAState* dma, int channel, STMP3770DMAEvent event,
                                      void* buf, size_t len, void* opaque) {
    STMP3770LCDIFState* s = STMP3770_LCDIF(opaque);
    STMP3770DMAChannel* ch = &dma->ch[channel];
    if (event == STMP3770_DMA_EVENT_PIO) {
        if (ch->num_pio_words > 0) {
            s->dma_pio_ctrl = ch->pio_words[0];
            uint32_t gates = CTRL0_SFTRST | CTRL0_CLKGATE;
            lcdif_write(s, REG_CTRL0, (s->ctrl0 & gates) | (s->dma_pio_ctrl & ~gates), 4);
        }
        return ch->num_pio_words * sizeof(uint32_t);
    }
    bool to_memory = event == STMP3770_DMA_EVENT_DATA_READ;
    if (!to_memory && event != STMP3770_DMA_EVENT_DATA_WRITE)
        return 0;
    len = MIN(len, lcdif_dma_request(s, to_memory));
    unsigned int width = (s->ctrl0 & CTRL0_WORD_LENGTH) ? 1 : 2;
    len -= len % width;
    if (!len)
        return 0;
    if (to_memory) {
        lcdif_panel_read_for_fifo(s, buf, len);
        lcdif_consume_data_words(s, len / width);
        return (int)len;
    }
    const uint8_t* bytes = buf;
    size_t done = 0;
    while (done < len && lcdif_transfer_words_remaining(s)) {
        uint8_t data[4] = {0};
        size_t chunk = MIN(len - done, sizeof(data));
        memcpy(data, bytes + done, chunk);
        unsigned int words = lcdif_panel_write_packed(s, data, (1u << chunk) - 1,
                                                      (s->ctrl0 & CTRL0_DATA_SELECT) != 0,
                                                      lcdif_transfer_words_remaining(s));
        lcdif_consume_data_words(s, words);
        done += chunk;
    }
    return (int)done;
}

void stmp3770_lcdif_set_dma(STMP3770LCDIFState* s, STMP3770DMAState* dma, int channel) {
    s->dma = dma;
    s->dma_channel = channel;

    if (!dma) {
        return;
    }

    stmp3770_dma_set_channel_handler(dma, channel, stmp3770_lcdif_dma_handler, s);
    stmp3770_dma_set_channel_request(dma, channel, lcdif_dma_request);
}

void stmp3770_lcdif_set_pinctrl(STMP3770LCDIFState* s, STMP3770PINCTRLState* pinctrl) {
    int key;

    s->pinctrl = pinctrl;
    if (!pinctrl) {
        return;
    }

    for (key = 0; key < 128; key++) {
        stmp3770_pinctrl_set_key(pinctrl, key,
                                 ((s->frontpanel_key_state[key >> 6] >> (key & 63)) & 1u) != 0);
    }
}

static const MemoryRegionOps lcdif_ops = {
    .read = lcdif_read,
    .write = lcdif_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void lcdif_reset(DeviceState* dev) {
    STMP3770LCDIFState* s = STMP3770_LCDIF(dev);

    s->ctrl0 = CTRL0_SFTRST | CTRL0_CLKGATE;
    s->ctrl1 = CTRL1_RESET_VALUE;
    s->cur_buf = 0;
    s->next_buf = 0;
    memset(s->timing, 0, sizeof(s->timing));
    s->vdctrl0 = 0;
    s->vdctrl1 = 0;
    s->vdctrl2 = 0;
    s->vdctrl3 = 0;
    s->hw_timing = 0;
    memset(s->vdctrl, 0, sizeof(s->vdctrl));
    memset(s->dvctrl, 0, sizeof(s->dvctrl));
    s->irq = 0;
    s->irq_en = 0;
    s->width = 0;
    s->height = 0;
    s->dma_pio_ctrl = 0;
    s->panel_cmd = 0;
    s->panel_interface = 0;
    s->panel_param_cmd = 0;
    s->panel_param_len = 0;
    s->first_read_dummy_pending = false;
    memset(s->panel_param, 0, sizeof(s->panel_param));
    memset(s->panel_vram, 0, sizeof(s->panel_vram));
    memset(s->frontpanel_key_state, 0, sizeof(s->frontpanel_key_state));
    s->frontpanel_mouse_x = 0;
    s->frontpanel_mouse_y = 0;
    s->frontpanel_mouse_key = -1;
    s->display_on = false;
    s->panel_sleep = true;
    s->panel_dirty = true;
    lcdif_panel_reset_window(s);
}

static void lcdif_realize(DeviceState* dev, Error** errp) {
    STMP3770LCDIFState* s = STMP3770_LCDIF(dev);
    SysBusDevice* sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &lcdif_ops, s, TYPE_STMP3770_LCDIF, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq_out);

    s->refresh_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, lcdif_refresh, s);
    timer_mod(s->refresh_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + NS_PER_SEC / REFRESH_RATE_HZ);
}

static void lcdif_init(Object* obj) {
    STMP3770LCDIFState* s = STMP3770_LCDIF(obj);

    s->width = 0;
    s->height = 0;
    s->panel_dirty = true;
    s->dma_channel = -1;
    s->frontpanel_mouse_key = -1;
    lcdif_panel_reset_window(s);
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static const NativeStateField lcdif_state_fields[] = {
    NS_WORD(STMP3770LCDIFState, ctrl0),
    NS_WORD(STMP3770LCDIFState, ctrl1),
    NS_WORD(STMP3770LCDIFState, cur_buf),
    NS_WORD(STMP3770LCDIFState, next_buf),
    NS_WORD(STMP3770LCDIFState, timing),
    NS_WORD(STMP3770LCDIFState, vdctrl0),
    NS_WORD(STMP3770LCDIFState, vdctrl1),
    NS_WORD(STMP3770LCDIFState, vdctrl2),
    NS_WORD(STMP3770LCDIFState, vdctrl3),
    NS_WORD(STMP3770LCDIFState, hw_timing),
    NS_WORD(STMP3770LCDIFState, vdctrl),
    NS_WORD(STMP3770LCDIFState, dvctrl),
    NS_WORD(STMP3770LCDIFState, irq),
    NS_WORD(STMP3770LCDIFState, irq_en),
    NS_WORD(STMP3770LCDIFState, dma_pio_ctrl),
    NS_WORD(STMP3770LCDIFState, frontpanel_mouse_x),
    NS_WORD(STMP3770LCDIFState, frontpanel_mouse_y),
    NS_WORD(STMP3770LCDIFState, frontpanel_mouse_key),
    NS_WORD(STMP3770LCDIFState, width),
    NS_WORD(STMP3770LCDIFState, height),
    NS_BYTE(STMP3770LCDIFState, panel_cmd),
    NS_BYTE(STMP3770LCDIFState, panel_param_cmd),
    NS_BYTE(STMP3770LCDIFState, panel_param_len),
    NS_BYTE(STMP3770LCDIFState, panel_param),
    NS_BYTE(STMP3770LCDIFState, panel_vram),
    NS_BYTE(STMP3770LCDIFState, panel_interface),
    NS_HALF(STMP3770LCDIFState, panel_x_start),
    NS_HALF(STMP3770LCDIFState, panel_x_end),
    NS_HALF(STMP3770LCDIFState, panel_y_start),
    NS_HALF(STMP3770LCDIFState, panel_y_end),
    NS_HALF(STMP3770LCDIFState, panel_x),
    NS_HALF(STMP3770LCDIFState, panel_y),
    NS_FLAG(STMP3770LCDIFState, first_read_dummy_pending),
    NS_FLAG(STMP3770LCDIFState, panel_dirty),
    NS_FLAG(STMP3770LCDIFState, display_on),
    NS_FLAG(STMP3770LCDIFState, panel_sleep),
    NS_LONG(STMP3770LCDIFState, frontpanel_key_state),
};
static bool validate_lcdif_state(const DeviceState* device) {
    const STMP3770LCDIFState* s = (const STMP3770LCDIFState*)device;
    return s->panel_param_len <= sizeof(s->panel_param) &&
           s->panel_x_start < STMP3770_LCDIF_PANEL_WIDTH &&
           s->panel_x_end < STMP3770_LCDIF_PANEL_WIDTH && s->panel_x < STMP3770_LCDIF_PANEL_WIDTH &&
           s->panel_y_start < STMP3770_LCDIF_PANEL_HEIGHT &&
           s->panel_y_end < STMP3770_LCDIF_PANEL_HEIGHT && s->panel_y < STMP3770_LCDIF_PANEL_HEIGHT;
}

const NativeDeviceType native_type_stmp3770_lcdif = {
    .name = TYPE_STMP3770_LCDIF,
    .bytes = sizeof(STMP3770LCDIFState),
    .init = lcdif_init,
    .defaults = NULL,
    .realize = lcdif_realize,
    .reset = lcdif_reset,
    .finalize = NULL,
    .unrealize = NULL,
    .copy_state = native_device_copy_fields,
    .state_fields = lcdif_state_fields,
    .state_field_count = ARRAY_SIZE(lcdif_state_fields),
    .state_version = 1,
    .validate_state = validate_lcdif_state,
};
