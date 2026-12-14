/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "device_state.h"
#include "aspem_platform.h"
/*
 * STMP3770 USB OTG controller emulation
 *
 * Based on STMP3770 Reference Manual Chapter 18
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "hw/usb/stmp3770_usb.h"
#include "hw/usb/stmp3770_usbphy.h"
#include "hw/misc/stmp3770_power.h"
#include "hw/stmp3770_profile.h"

/* Register offsets */
#define REG_ID 0x000
#define REG_HWGENERAL 0x004
#define REG_HWHOST 0x008
#define REG_HWDEVICE 0x00C
#define REG_HWTXBUF 0x010
#define REG_HWRXBUF 0x014
#define REG_GPTIMER0LD 0x080
#define REG_GPTIMER0CTRL 0x084
#define REG_GPTIMER1LD 0x088
#define REG_GPTIMER1CTRL 0x08C
#define REG_SBUSCFG 0x090
#define REG_CAPLENGTH 0x100
#define REG_HCIVERSION 0x102
#define REG_HCSPARAMS 0x104
#define REG_HCCPARAMS 0x108
#define REG_DCIVERSION 0x120
#define REG_DCCPARAMS 0x124
#define REG_USBCMD 0x140
#define REG_USBSTS 0x144
#define REG_USBINTR 0x148
#define REG_FRINDEX 0x14C
#define REG_DEVICEADDR 0x154
#define REG_ENDPTLISTADDR 0x158
#define REG_ASYNCLISTADDR 0x158
#define REG_TTCTRL 0x15C
#define REG_BURSTSIZE 0x160
#define REG_TXFILLTUNING 0x164
#define REG_ULPIVIEWPORT 0x170
#define REG_ENDPTNAK 0x178
#define REG_ENDPTNAKEN 0x17C
#define REG_CONFIGFLAG 0x180
#define REG_PORTSC1 0x184
#define REG_OTGSC 0x1A4
#define REG_USBMODE 0x1A8
#define REG_ENDPTSETUPSTAT 0x1AC
#define REG_ENDPTPRIME 0x1B0
#define REG_ENDPTFLUSH 0x1B4
#define REG_ENDPTSTAT 0x1B8
#define REG_ENDPTCOMPLETE 0x1BC
#define REG_ENDPTCTRL0 0x1C0
#define REG_ENDPTCTRL1 0x1C4
#define REG_ENDPTCTRL2 0x1C8
#define REG_ENDPTCTRL3 0x1CC
#define REG_ENDPTCTRL4 0x1D0

#define USBCMD_RST (1U << 1)
#define USBCMD_RUN (1U << 0)
#define USBCMD_PSE (1U << 4)
#define USBCMD_ASE (1U << 5)
#define USBCMD_IAA (1U << 6)
#define USBCMD_WRITABLE_MASK 0x00FFEB7FU

/*
 * USBSTS W1C bits per Table 276:
 *   bits 0-8: UI/UEI/PCI/FRI/SEI/AAI/URI/SRI/SLI
 *   bit 10 (ULPII) is RW but "not present in this implementation" -> treat as RO 0
 *   bit 16 (NAKI) is RO (set/cleared by hardware from ENDPTNAK/ENDPTNAKEN state)
 *   bits 18-19: UAI/UPI
 *   bits 24-25: TI0/TI1
 */
#define USBSTS_W1C_MASK 0x030C01FF
/*
 * USBINTR writable bits per Table 278:
 *   Same layout as USBSTS W1C, plus bit 16 (NAKE) which enables the RO NAKI
 *   status.  Bit 10 (ULPIE) is "not used" and kept RO 0.
 */
#define USBINTR_WRITABLE_MASK 0x030D01FF
#define USBINTR_NAKE_BIT (1U << 16)
#define USBSTS_AAI (1U << 5)
#define USBSTS_URI (1U << 6)
#define USBSTS_SRI (1U << 7)
#define USBSTS_SLI (1U << 8)
#define USB_SUSPEND_US 3000
#define USB_RESUME_US 20000
#define USBSTS_FRI (1U << 3)
#define USBSTS_HCH (1U << 12)
#define USBSTS_NAKI (1U << 16)
#define USBSTS_RCL (1U << 13)
#define USBSTS_PS (1U << 14)
#define USBSTS_AS (1U << 15)
#define FRINDEX_MASK 0x3FFFU
#define FRINDEX_PERIOD_US 125

#define GPTIMER_RUN (1U << 31)
#define GPTIMER_RESET (1U << 30)
#define GPTIMER_REPEAT (1U << 24)
#define GPTIMER_CONTROL_WRITABLE_MASK (GPTIMER_RUN | GPTIMER_RESET | GPTIMER_REPEAT)
#define GPTIMER_COUNT_MASK 0x00FFFFFF
#define USBSTS_GPTIMER0 (1U << 24)
#define USBSTS_GPTIMER1 (1U << 25)
#define USBSTS_PCI (1U << 2)

#define OTGSC_ID (1U << 8)
#define OTGSC_AVV (1U << 9)
#define OTGSC_ASV (1U << 10)
#define OTGSC_BSV (1U << 11)
#define OTGSC_BSE (1U << 12)
#define OTGSC_CABLE_MASK (OTGSC_ID | OTGSC_AVV | OTGSC_ASV | OTGSC_BSV | OTGSC_BSE)
#define OTGSC_ONEMST (1U << 13)
#define OTGSC_ONEMSS (1U << 21)

#define PORTSC1_PSPD_HIGH (1U << 26)

#define USBCTRL_USBCMD_DEVICE_RESET 0x00080000
#define USBCTRL_BURSTSIZE_RESET 0x00001010
#define USBCTRL_OTGSC_DEVICE_RESET 0x00000020
#define USBCTRL_USBINTR_WRITABLE_MASK USBINTR_WRITABLE_MASK
/*
 * DEVICEADDR (device mode) / PERIODICLISTBASE (host mode) share offset 0x154.
 * Device: USBADR[31:25] + USBADRA[24], bits 23:0 RO.
 * Host:   PERBASE[31:12], bits 11:0 RO.
 */
#define USBCTRL_DEVICEADDR_WRITABLE_MASK 0xFF000000
#define USBCTRL_PERIODICLISTBASE_WRITABLE_MASK 0xFFFFF000
#define DEVICEADDR_USBADRA (1U << 24)
/*
 * ENDPTLISTADDR (device mode) / ASYNCLISTADDR (host mode) share offset 0x158.
 * Device: EPBASE[31:11], bits 10:0 RO.
 * Host:   ASYBASE[31:5], bits 4:0 RO.
 */
#define USBCTRL_ENDPTLISTADDR_WRITABLE_MASK 0xFFFFF800
#define USBCTRL_ASYNCLISTADDR_WRITABLE_MASK 0xFFFFFFE0
#define USBCTRL_TTCTRL_WRITABLE_MASK 0x7F000000
#define USBCTRL_BURSTSIZE_WRITABLE_MASK 0x0000FFFF
#define USBCTRL_TXFILLTUNING_WRITABLE_MASK 0x003F007F
#define USBCTRL_USBMODE_WRITABLE_MASK 0x0000003F
#define USBCTRL_ENDPOINT_BITMAP_MASK 0x001F001F
#define USBCTRL_ENDPTSETUP_MASK 0x0000001F
#define USBCTRL_ENDPTCTRL0_WRITABLE_MASK 0x000D000D
#define USBCTRL_ENDPTCTRL0_RESET 0x00800080
#define USBCTRL_ENDPTCTRLN_ACTION_MASK 0x00400040
#define USBCTRL_ENDPTCTRLN_WRITABLE_MASK 0x00EF00EF
#define ENDPTCTRLN_TXR (1U << 22)
#define ENDPTCTRLN_RXR (1U << 6)
#define ENDPTCTRLN_TXD (1U << 17)
#define ENDPTCTRLN_RXD (1U << 1)

#define USBCTRL_ID_RESET 0x0042FA05
#define USBCTRL_ARC_GENERAL_RESET 0x00000015
#define USBCTRL_HWHOST_RESET 0x10020001
#define USBCTRL_HWDEVICE_RESET 0x0000000B
#define USBCTRL_HWTXBUF_RESET 0x00050810
#define USBCTRL_HWRXBUF_RESET 0x00000610
#define USBCTRL_HCSPARAMS_RESET 0x00010011
#define USBCTRL_HCCPARAMS_RESET 0x00000006
#define USBCTRL_DCCPARAMS_RESET 0x00000185

#define PORTSC1_PP (1U << 12)
#define PORTSC1_PR (1U << 8)
#define PORTSC1_PE (1U << 2)
#define PORTSC1_CCS (1U << 0)

#define PORTSC1_CSC (1U << 1)
#define PORTSC1_PEC (1U << 3)
#define PORTSC1_OCC (1U << 5)
#define PORTSC1_OCA (1U << 4)
#define PORTSC1_FPR (1U << 6)
#define PORTSC1_SUSP (1U << 7)
#define PORTSC1_PHCD (1U << 23)
#define PORTSC1_WKOC (1U << 22)
#define PORTSC1_WKDC (1U << 21)
#define PORTSC1_WKCN (1U << 20)
#define PORTSC1_PFSC (1U << 24)
#define PORTSC1_PTC (0xFU << 16)
#define PORTSC1_PIC (0x3U << 14)
#define PORTSC1_PO (1U << 13)
#define PORTSC1_LS (0x3U << 10)
#define PORTSC1_HSP (1U << 9)
#define PORTSC1_PTW (1U << 28)
#define PORTSC1_PSPD (0x3U << 26)
#define PORTSC1_PTS (0x3U << 30)
#define PORTSC1_STS (1U << 29)

#define PORTSC1_W1C_MASK (PORTSC1_CSC | PORTSC1_PEC | PORTSC1_OCC)
#define PORTSC1_ALWAYS_RW                                                                          \
    (PORTSC1_PTS | PORTSC1_STS | PORTSC1_PFSC | PORTSC1_PHCD | PORTSC1_WKOC | PORTSC1_WKDC |       \
     PORTSC1_WKCN | PORTSC1_PTC | PORTSC1_PIC | PORTSC1_FPR)
#define PORTSC1_HOST_RW (PORTSC1_PP | PORTSC1_PR | PORTSC1_SUSP | PORTSC1_PE)
#define PORTSC1_KNOWN_MASK                                                                         \
    (PORTSC1_ALWAYS_RW | PORTSC1_HOST_RW | PORTSC1_W1C_MASK | PORTSC1_PTW | PORTSC1_PSPD |         \
     PORTSC1_PO | PORTSC1_LS | PORTSC1_HSP | PORTSC1_OCA | PORTSC1_CCS)

#define OTGSC_EN_MASK 0x7F000000U
#define OTGSC_STATUS_MASK 0x007F0000U
#define OTGSC_STATUS_INPUT_MASK 0x00007F00U
#define OTGSC_CTRL_MASK 0x000000FFU
#define OTGSC_KNOWN_MASK                                                                           \
    (OTGSC_EN_MASK | OTGSC_STATUS_MASK | OTGSC_STATUS_INPUT_MASK | OTGSC_CTRL_MASK)

/* dTD token field bits. */
#define DTD_STATUS_ACTIVE (1U << 7)
#define DTD_STATUS_HALTED (1U << 6)
#define DTD_STATUS_DATA_BUF_ERR (1U << 5)
#define DTD_STATUS_TX_ERR (1U << 3)
#define DTD_IOC (1U << 15)
#define DTD_TOTAL_BYTES_SHIFT 16
#define DTD_TOTAL_BYTES_MASK (0x7FFFU << DTD_TOTAL_BYTES_SHIFT)
#define DTD_NEXT_TERMINATE (1U << 0)

/* dQH capability field bits. */
#define QH_IOS (1U << 15)
#define QH_MAX_PKT_SHIFT 16
#define QH_MAX_PKT_MASK (0x07FFU << QH_MAX_PKT_SHIFT)
#define QH_ZLT (1U << 29)

/* USBSTS.UI - USB interrupt (transfer complete). */
#define USBSTS_UI (1U << 0)
#define USBSTS_UEI (1U << 1)

/* Forward declarations (used by device-mode transfer helpers below). */
static void usb_update_irq(STMP3770USBState* s);
static bool usb_host_mode(const STMP3770USBState* s);
static void usb_update_frindex_timer(STMP3770USBState* s);

typedef struct STMP3770USBGPTimerCBInfo {
    STMP3770USBState* s;
    unsigned int idx;
} STMP3770USBGPTimerCBInfo;

/* ---- Device-mode dQH/dTD memory access helpers ---- */

/*
 * Calculate the dQH address for a given endpoint and direction.
 * Layout: EPBASE + (ep * 2 + is_tx) * 64
 */
static hwaddr usb_dqh_addr(STMP3770USBState* s, unsigned int ep, bool is_tx) {
    return (s->endptlistaddr & USBCTRL_ENDPTLISTADDR_WRITABLE_MASK) +
           (hwaddr)(ep * 2 + (is_tx ? 1 : 0)) * USB_DQH_SIZE;
}

/* Write a 32-bit little-endian word to guest physical memory. */
static bool usb_mem_write32(hwaddr addr, uint32_t val) {
    uint32_t le = cpu_to_le32(val);
    return address_space_write(&address_space_memory, addr, MEMTXATTRS_UNSPECIFIED, &le, 4) ==
           MEMTX_OK;
}

/*
 * Read a dTD (32 bytes) from guest memory into a local buffer.
 * Returns true on success.
 */
static bool usb_dtd_read(hwaddr dtd_addr, uint32_t dtd[8]) {
    if (address_space_read(&address_space_memory, dtd_addr, MEMTXATTRS_UNSPECIFIED, dtd,
                           USB_DTD_SIZE) != MEMTX_OK) {
        return false;
    }
    for (int i = 0; i < 8; i++) {
        dtd[i] = ldl_le_p(&dtd[i]);
    }
    return true;
}

/* Fetch only the seven architectural dTD words into the dQH overlay.
 * The guest's reserved word and adjacent SETUP data are not DMA payload. */
static bool usb_overlay_write(hwaddr addr, const uint32_t dtd[8]) {
    uint32_t le[7];
    for (unsigned i = 0; i < ARRAY_SIZE(le); ++i)
        le[i] = cpu_to_le32(dtd[i]);
    return address_space_write(&address_space_memory, addr, MEMTXATTRS_UNSPECIFIED, le,
                               sizeof(le)) == MEMTX_OK;
}

static unsigned usb_ep_index(unsigned ep, bool tx) {
    return ep * 2 + tx;
}
static void usb_forget_endpoints(STMP3770USBState* s, uint32_t mask) {
    s->endptstat &= ~mask;
    for (unsigned ep = 0; ep < STMP3770_USB_NUM_ENDPOINTS; ++ep) {
        if (mask & (1u << ep))
            s->ep_progress[usb_ep_index(ep, false)] = 0;
        if (mask & (1u << (16 + ep)))
            s->ep_progress[usb_ep_index(ep, true)] = 0;
    }
}
static uint32_t usb_dtd_remaining(const uint32_t dtd[8]) {
    return (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
}
static bool usb_mem_read32(hwaddr addr, uint32_t* value) {
    uint32_t le;
    if (address_space_read(&address_space_memory, addr, MEMTXATTRS_UNSPECIFIED, &le, sizeof(le)) !=
        MEMTX_OK)
        return false;
    *value = le32_to_cpu(le);
    return true;
}

/* Read a contiguous buffer from guest memory using dTD page pointers. */
static bool usb_dtd_buffer_read(const uint32_t dtd[8], uint32_t offset, uint8_t* buf,
                                uint32_t max_len, uint32_t* transferred) {
    uint32_t total = (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
    uint32_t to_read = MIN(total, max_len);
    uint32_t page0_addr = dtd[2]; /* page[0] has full address */
    uint32_t done = 0;

    while (done < to_read) {
        uint32_t position = (page0_addr & 0xFFFU) + offset + done;
        unsigned int page_idx = position / USB_DTD_PAGE_SIZE;
        uint32_t page_offset = position % USB_DTD_PAGE_SIZE;
        uint32_t chunk;
        MemTxResult res;

        if (page_idx >= USB_DTD_MAX_PAGES) {
            break;
        }
        chunk = MIN(to_read - done, USB_DTD_PAGE_SIZE - page_offset);

        hwaddr src = (page_idx == 0) ? ((page0_addr & ~0xFFFU) + page_offset)
                                     : ((dtd[2 + page_idx] & ~0xFFFU) + page_offset);

        res = address_space_read(&address_space_memory, src, MEMTXATTRS_UNSPECIFIED, buf + done,
                                 chunk);
        if (res != MEMTX_OK) {
            *transferred = done;
            return false;
        }
        done += chunk;
    }
    *transferred = done;
    return done == to_read;
}

/* Write a contiguous buffer to guest memory using dTD page pointers. */
static bool usb_dtd_buffer_write(const uint32_t dtd[8], uint32_t offset, const uint8_t* buf,
                                 uint32_t len, uint32_t* transferred) {
    uint32_t total = (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
    uint32_t to_write = MIN(len, total);
    uint32_t page0_addr = dtd[2];
    uint32_t done = 0;

    while (done < to_write) {
        uint32_t position = (page0_addr & 0xFFFU) + offset + done;
        unsigned int page_idx = position / USB_DTD_PAGE_SIZE;
        uint32_t page_offset = position % USB_DTD_PAGE_SIZE;
        uint32_t chunk;
        MemTxResult res;

        if (page_idx >= USB_DTD_MAX_PAGES) {
            break;
        }
        chunk = MIN(to_write - done, USB_DTD_PAGE_SIZE - page_offset);

        hwaddr dst = (page_idx == 0) ? ((page0_addr & ~0xFFFU) + page_offset)
                                     : ((dtd[2 + page_idx] & ~0xFFFU) + page_offset);

        res = address_space_write(&address_space_memory, dst, MEMTXATTRS_UNSPECIFIED, buf + done,
                                  chunk);
        if (res != MEMTX_OK) {
            *transferred = done;
            return false;
        }
        done += chunk;
    }
    *transferred = done;
    return done == to_write;
}

/*
 * Execute a device-mode IN transfer (device sends data to host).
 * Reads data from the dTD buffer, marks the dTD complete, and sets
 * ENDPTCOMPLETE / USBSTS.UI.
 */
/*
 * The guest posts a pointer at dQH+8 and rings ENDPTPRIME. Hardware fetches
 * that original dTD into the overlay and records its address at dQH+4.
 * The updater later reads completion from the ORIGINAL dTD, not the overlay.
 */
/* A CPU PRIME cannot replace an already-owned active overlay. The
 * controller may advance to the next active dTD only after retirement. */
static bool usb_device_prime(STMP3770USBState* s, unsigned ep, bool is_tx) {
    hwaddr qh = usb_dqh_addr(s, ep, is_tx);
    uint32_t bit = 1u << (ep + (is_tx ? 16 : 0));
    uint32_t next, dtd[8];
    if (s->endptstat & bit)
        return true;
    if (!usb_mem_read32(qh + 8, &next))
        goto fault;
    if (next & DTD_NEXT_TERMINATE)
        return false;
    if (!usb_dtd_read(next & ~0x1fu, dtd))
        goto fault;
    if (!(dtd[1] & DTD_STATUS_ACTIVE) || (dtd[1] & DTD_STATUS_HALTED))
        return false;
    if (!usb_mem_write32(qh + 4, next & ~0x1fu) || !usb_overlay_write(qh + 8, dtd))
        goto fault;
    s->ep_progress[usb_ep_index(ep, is_tx)] = 0;
    s->endptstat |= bit;
    return true;

fault:
    s->usbsts |= USBSTS_UEI;
    usb_forget_endpoints(s, bit);
    usb_update_irq(s);
    return false;
}

/* Transfer offset belongs to the active controller overlay, not to the
 * guest's original dTD. The original token is retired only at completion
 * or error. Do not rewrite its next link or reserved/software words. */
static bool usb_device_advance(STMP3770USBState* s, unsigned ep, bool tx, uint32_t dtd[8],
                               uint32_t done, bool retire, uint32_t error) {
    hwaddr qh = usb_dqh_addr(s, ep, tx);
    unsigned index = usb_ep_index(ep, tx);
    uint32_t bit = 1u << (ep + (tx ? 16 : 0));
    uint32_t total = usb_dtd_remaining(dtd);
    bool status_ack = tx && total == 0 && s->ep_progress[index] == 0;
    if (done > total || s->ep_progress[index] > 0x7fffu - done)
        goto fault;
    uint32_t token = (dtd[1] & ~DTD_TOTAL_BYTES_MASK) | ((total - done) << DTD_TOTAL_BYTES_SHIFT);
    if (!retire && !error) {
        if (!usb_mem_write32(qh + 12, token))
            goto fault;
        s->ep_progress[index] += done;
        if (ep == 0 && !tx) {
            s->device_addr &= ~DEVICEADDR_USBADRA;
            s->device_addr_staged = 0;
        }
        return true;
    }
    uint32_t current, next;
    if (!usb_mem_read32(qh + 4, &current))
        goto fault;
    current &= ~0x1fu;
    token &= ~DTD_STATUS_ACTIVE;
    if (error)
        token |= DTD_STATUS_HALTED | error;
    /* Fetch the original link again: software can append a dTD while
     * this one is in progress. Preserve all other original words. */
    if (!usb_mem_read32(current, &next) || !usb_mem_write32(current + 4, token) ||
        !usb_mem_write32(qh + 12, token))
        goto fault;
    usb_forget_endpoints(s, bit);
    if (error) {
        s->usbsts |= USBSTS_UEI;
        usb_update_irq(s);
        return false;
    }
    if (!usb_mem_write32(qh + 8, next))
        goto fault;
    s->endptcomplete |= bit;
    if (ep == 0 && !tx) {
        s->device_addr &= ~DEVICEADDR_USBADRA;
        s->device_addr_staged = 0;
    }
    if (ep == 0 && status_ack && (s->device_addr & DEVICEADDR_USBADRA)) {
        s->device_addr = s->device_addr_staged;
        s->device_addr_staged = 0;
    }
    if (token & DTD_IOC)
        s->usbsts |= USBSTS_UI;
    if (!(next & DTD_NEXT_TERMINATE))
        usb_device_prime(s, ep, tx);
    usb_update_irq(s);
    return true;

fault:
    usb_forget_endpoints(s, bit);
    s->usbsts |= USBSTS_UEI;
    usb_update_irq(s);
    return false;
}

static bool usb_device_complete(STMP3770USBState* s, unsigned ep, bool tx, uint32_t dtd[8],
                                uint32_t done) {
    return usb_device_advance(s, ep, tx, dtd, done, true, 0);
}

static void usb_device_in_transfer(STMP3770USBState* s, unsigned int ep) {
    hwaddr qh_addr = usb_dqh_addr(s, ep, true);
    uint32_t dtd[8];
    uint32_t bytes_transferred = 0;
    uint8_t* buf;

    if (!(s->endptstat & (1U << (16 + ep))) || !usb_dtd_read(qh_addr + 8, dtd) ||
        !(dtd[1] & DTD_STATUS_ACTIVE)) {
        s->vh_in_status = VH_IN_STATUS_ERROR;
        return;
    }
    uint32_t total = (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
    buf = g_malloc(MAX(total, 1));
    s->vh_in_status = VH_IN_STATUS_ERROR;
    if (!usb_dtd_buffer_read(dtd, s->ep_progress[usb_ep_index(ep, true)], buf, total,
                             &bytes_transferred)) {
        usb_device_advance(s, ep, true, dtd, bytes_transferred, true, DTD_STATUS_DATA_BUF_ERR);
        goto out;
    }
    /* Optional, non-architectural virtual-host sink; zero preserves the old
     * inspection-only behavior. These are real bytes read by the DMA model. */
    if (s->vh_in_addr && bytes_transferred &&
        address_space_write(&address_space_memory, s->vh_in_addr, MEMTXATTRS_UNSPECIFIED, buf,
                            bytes_transferred) != MEMTX_OK) {
        goto out;
    }
    if (usb_device_complete(s, ep, true, dtd, bytes_transferred)) {
        s->vh_in_status = bytes_transferred & VH_IN_STATUS_BYTES;
    }

out:
    g_free(buf);
}

static void usb_device_out_transfer(STMP3770USBState* s, unsigned int ep) {
    hwaddr qh_addr = usb_dqh_addr(s, ep, false);
    uint32_t dtd[8];
    uint32_t bytes_transferred = 0;
    g_autofree uint8_t* buf = NULL;

    if (!(s->endptstat & (1U << ep)) || !usb_dtd_read(qh_addr + 8, dtd) ||
        !(dtd[1] & DTD_STATUS_ACTIVE)) {
        return;
    }
    uint32_t total = (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
    uint32_t len = MIN(s->vh_out_len, total);
    if (len) {
        buf = g_malloc(len);
        if (address_space_read(&address_space_memory, s->vh_out_addr, MEMTXATTRS_UNSPECIFIED, buf,
                               len) != MEMTX_OK ||
            !usb_dtd_buffer_write(dtd, s->ep_progress[usb_ep_index(ep, false)], buf, len,
                                  &bytes_transferred)) {
            usb_device_advance(s, ep, false, dtd, bytes_transferred, true, DTD_STATUS_DATA_BUF_ERR);
            return;
        }
    }
    usb_device_complete(s, ep, false, dtd, bytes_transferred);
}

/*
 * Control endpoint stalls clear on SETUP and remain clear until software
 * acknowledges ENDPTSETUPSTAT. See IMX23RM Rev. 1, Table 8-80 and 8-82.
 * Each direction is considered separately; bulk/interrupt stalls survive.
 */
static void usb_abort_control_transfer(STMP3770USBState* s) {
    s->device_addr &= ~DEVICEADDR_USBADRA;
    s->device_addr_staged = 0;
    usb_forget_endpoints(s, 0x00010001U);
}

static void usb_setup_clear_control_stalls(STMP3770USBState* s, unsigned int ep) {
    if (ep == 0 || !(s->endptctrl[ep] & (3U << 2))) {
        s->endptctrl[ep] &= ~(1U << 0);
    }
    if (ep == 0 || !(s->endptctrl[ep] & (3U << 18))) {
        s->endptctrl[ep] &= ~(1U << 16);
    }
}

/*
 * Inject a SETUP packet on the given endpoint.
 * Writes 8 bytes to the dQH setup buffer and sets ENDPTSETUPSTAT.
 */
static void usb_device_setup_inject(STMP3770USBState* s, unsigned int ep) {
    hwaddr qh_addr = usb_dqh_addr(s, ep, false);
    uint32_t setup[2];

    setup[0] = s->vh_setup_lo;
    setup[1] = s->vh_setup_hi;

    /* Hardware SETUP buffer begins at dQH+0x28. The original
     * updater uses dQH+0x30 as software bookkeeping; do not overwrite it. */
    if (!usb_mem_write32(qh_addr + 0x28, setup[0]) || !usb_mem_write32(qh_addr + 0x2C, setup[1]))
        return;

    if (ep == 0)
        usb_abort_control_transfer(s);
    usb_setup_clear_control_stalls(s, ep);

    /* Set ENDPTSETUPSTAT for this endpoint. */
    s->endptsetupstat |= (1U << ep);
    s->usbsts |= USBSTS_UI;
    usb_update_irq(s);
}

static AspemUSBResult usb_host_ready(const STMP3770USBState* s) {
    if (!s->host_connected)
        return ASPEM_USB_DISCONNECTED;
    if ((s->usbmode & 3U) != 2U || !(s->usbcmd & USBCMD_RUN))
        return ASPEM_USB_NAK;
    return ASPEM_USB_OK;
}

/* Upstream idle and resume are timed logical bus events, not wire packets. */
static void usb_cancel_idle(STMP3770USBState* s) {
    s->host_idle = s->host_resuming = false;
    s->bus_transition_due = false;
    s->portsc1 &= ~(PORTSC1_SUSP | PORTSC1_FPR);
    ptimer_transaction_begin(s->bus_transition_ptimer);
    ptimer_stop(s->bus_transition_ptimer);
    ptimer_transaction_commit(s->bus_transition_ptimer);
}

static void usb_schedule_bus_transition(STMP3770USBState* s, unsigned delay_us) {
    s->bus_transition_due = false;
    ptimer_transaction_begin(s->bus_transition_ptimer);
    ptimer_set_limit(s->bus_transition_ptimer, delay_us, 1);
    ptimer_run(s->bus_transition_ptimer, 1);
    ptimer_transaction_commit(s->bus_transition_ptimer);
}

static void usb_bus_transition(void* opaque) {
    STMP3770USBState* s = opaque;
    /* The upstream bus interval elapses independently of the controller clock.
     * Only the clocked controller may consume the resulting status event. */
    if (s->clock_gated) {
        s->bus_transition_due = true;
        return;
    }
    s->bus_transition_due = false;
    if (usb_host_ready(s) != ASPEM_USB_OK || s->host_reset_active || !(s->portsc1 & PORTSC1_PE)) {
        usb_cancel_idle(s);
    } else if (s->host_resuming) {
        s->host_resuming = false;
        s->portsc1 &= ~(PORTSC1_SUSP | PORTSC1_FPR);
        s->usbsts |= USBSTS_PCI;
    } else if (s->host_idle) {
        s->portsc1 |= PORTSC1_SUSP;
        s->usbsts |= USBSTS_SLI;
    }
    usb_update_frindex_timer(s);
    usb_update_irq(s);
}

AspemUSBResult stmp3770_usb_host_idle(STMP3770USBState* s, bool idle) {
    AspemUSBResult result = usb_host_ready(s);
    if (result != ASPEM_USB_OK)
        return result;
    if (s->host_reset_active || !(s->portsc1 & PORTSC1_PE))
        return ASPEM_USB_NAK;
    if (s->host_resuming)
        return idle ? ASPEM_USB_NAK : ASPEM_USB_OK;
    if (idle == s->host_idle)
        return ASPEM_USB_OK;
    if (idle) {
        s->host_idle = true;
        usb_schedule_bus_transition(s, USB_SUSPEND_US);
    } else if ((s->portsc1 & PORTSC1_SUSP) || s->bus_transition_due) {
        s->host_idle = false;
        s->host_resuming = true;
        if (!s->clock_gated) {
            s->portsc1 |= PORTSC1_FPR;
            s->usbsts |= USBSTS_PCI;
        }
        stmp3770_usbphy_signal_resume(s->phy);
        usb_schedule_bus_transition(s, USB_RESUME_US);
    } else {
        usb_cancel_idle(s);
    }
    usb_update_frindex_timer(s);
    usb_update_irq(s);
    return ASPEM_USB_OK;
}

AspemUSBResult stmp3770_usb_host_reset(STMP3770USBState* s, bool asserted, bool high_speed) {
    if (!s->host_connected)
        return ASPEM_USB_DISCONNECTED;
    if (asserted && usb_host_ready(s) != ASPEM_USB_OK)
        return ASPEM_USB_NAK;
    /* The PHY can detect reset during suspend even if USBCTRL cannot.
     * Record the external level without fabricating a clocked URI event. */
    if (s->clock_gated && asserted && !s->host_reset_level)
        stmp3770_usbphy_signal_resume(s->phy);
    s->host_reset_level = asserted;
    if (!asserted)
        s->host_reset_high_speed = high_speed;
    if (s->clock_gated)
        return ASPEM_USB_OK;
    if (asserted && !s->host_reset_active) {
        if (s->portsc1 & PORTSC1_SUSP)
            stmp3770_usbphy_signal_resume(s->phy);
        usb_cancel_idle(s);
        s->host_reset_active = true;
        s->frindex = 0;
        usb_update_frindex_timer(s);
        s->portsc1 =
            (s->portsc1 & ~(PORTSC1_PE | PORTSC1_PSPD | PORTSC1_HSP)) | PORTSC1_PR | PORTSC1_CCS;
        s->device_addr = s->device_addr_staged = 0;
        usb_forget_endpoints(s, USBCTRL_ENDPOINT_BITMAP_MASK);
        s->endptprime = 0;
        s->endptsetupstat = s->endptcomplete = s->endptnak = 0;
        s->usbsts |= USBSTS_URI;
        usb_update_irq(s);
    } else if (!asserted && s->host_reset_active) {
        s->host_reset_active = false;
        s->portsc1 = (s->portsc1 & ~(PORTSC1_PR | PORTSC1_PSPD | PORTSC1_HSP)) | PORTSC1_PE;
        if (high_speed && !(s->portsc1 & PORTSC1_PFSC))
            s->portsc1 |= PORTSC1_PSPD_HIGH | PORTSC1_HSP;
        s->usbsts |= USBSTS_PCI;
        usb_update_frindex_timer(s);
        usb_update_irq(s);
    }
    return ASPEM_USB_OK;
}

static AspemUSBResult usb_host_address(const STMP3770USBState* s, unsigned address) {
    AspemUSBResult result = usb_host_ready(s);
    if (result != ASPEM_USB_OK)
        return result;
    if (address > 127)
        return ASPEM_USB_ERROR;
    if (s->clock_gated || !stmp3770_usbphy_data_ready(s->phy, (s->portsc1 & PORTSC1_HSP) != 0) ||
        s->host_reset_active || s->host_idle || s->host_resuming || !(s->portsc1 & PORTSC1_PE) ||
        (s->portsc1 & PORTSC1_PHCD) || address != (s->device_addr >> 25))
        return ASPEM_USB_NAK;
    return ASPEM_USB_OK;
}

AspemUSBResult stmp3770_usb_host_setup(STMP3770USBState* s, unsigned address,
                                       const uint8_t setup[8]) {
    AspemUSBResult result = usb_host_address(s, address);
    if (result != ASPEM_USB_OK)
        return result;
    if (!setup)
        return ASPEM_USB_ERROR;
    if (s->endptsetupstat & 1U)
        return ASPEM_USB_NAK;
    if (address_space_write(&address_space_memory, usb_dqh_addr(s, 0, false) + 0x28,
                            MEMTXATTRS_UNSPECIFIED, setup, 8) != MEMTX_OK)
        return ASPEM_USB_ERROR;
    /* A new control request aborts any previous pending address/transfer. */
    usb_abort_control_transfer(s);
    usb_setup_clear_control_stalls(s, 0);
    s->endptsetupstat |= 1U;
    s->usbsts |= USBSTS_UI;
    usb_update_irq(s);
    return ASPEM_USB_OK;
}

static AspemUSBResult usb_host_dtd(STMP3770USBState* s, unsigned address, unsigned ep, bool tx,
                                   uint32_t dtd[8]) {
    AspemUSBResult result = usb_host_address(s, address);
    if (result != ASPEM_USB_OK)
        return result;
    if (ep >= STMP3770_USB_NUM_ENDPOINTS)
        return ASPEM_USB_ERROR;
    unsigned shift = tx ? 16 : 0;
    if (!(s->endptctrl[ep] & (0x80U << shift)))
        return ASPEM_USB_NAK;
    if (s->endptctrl[ep] & (1U << shift))
        return ASPEM_USB_STALL;
    uint32_t bit = 1U << (ep + shift);
    if (s->endptstat & bit) {
        if (!usb_dtd_read(usb_dqh_addr(s, ep, tx) + 8, dtd)) {
            usb_forget_endpoints(s, bit);
            s->usbsts |= USBSTS_UEI;
            usb_update_irq(s);
            return ASPEM_USB_ERROR;
        }
        if (dtd[1] & DTD_STATUS_ACTIVE)
            return ASPEM_USB_OK;
    }
    /* A matching IN/OUT token reaching an enabled but unready endpoint
     * generates a NAK handshake. Wrong-address tokens, disabled endpoints,
     * STALL and disconnection never latch this status. */
    s->endptnak |= bit;
    usb_update_irq(s);
    return ASPEM_USB_NAK;
}

AspemUSBResult stmp3770_usb_host_in(STMP3770USBState* s, unsigned address, unsigned ep,
                                    uint8_t* data, size_t capacity, size_t* actual) {
    uint32_t dtd[8], done = 0;
    if (!actual || (!data && capacity))
        return ASPEM_USB_ERROR;
    *actual = 0;
    AspemUSBResult result = usb_host_dtd(s, address, ep, true, dtd);
    if (result != ASPEM_USB_OK)
        return result;
    uint32_t total = (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
    if (capacity < total)
        return ASPEM_USB_BUFFER_SIZE;
    if (!usb_dtd_buffer_read(dtd, s->ep_progress[usb_ep_index(ep, true)], data, total, &done)) {
        usb_device_advance(s, ep, true, dtd, done, true, DTD_STATUS_DATA_BUF_ERR);
        return ASPEM_USB_ERROR;
    }
    if (!usb_device_complete(s, ep, true, dtd, done))
        return ASPEM_USB_ERROR;
    *actual = done;
    return ASPEM_USB_OK;
}

AspemUSBResult stmp3770_usb_host_out(STMP3770USBState* s, unsigned address, unsigned ep,
                                     const uint8_t* data, size_t length, size_t* actual) {
    uint32_t dtd[8], done = 0;
    if (!actual || (!data && length))
        return ASPEM_USB_ERROR;
    *actual = 0;
    AspemUSBResult result = usb_host_dtd(s, address, ep, false, dtd);
    if (result != ASPEM_USB_OK)
        return result;
    uint32_t total = (dtd[1] & DTD_TOTAL_BYTES_MASK) >> DTD_TOTAL_BYTES_SHIFT;
    if (length > total)
        return ASPEM_USB_BUFFER_SIZE;
    if (!usb_dtd_buffer_write(dtd, s->ep_progress[usb_ep_index(ep, false)], data, (uint32_t)length,
                              &done)) {
        usb_device_advance(s, ep, false, dtd, done, true, DTD_STATUS_DATA_BUF_ERR);
        return ASPEM_USB_ERROR;
    }
    if (!usb_device_complete(s, ep, false, dtd, done))
        return ASPEM_USB_ERROR;
    *actual = done;
    return ASPEM_USB_OK;
}

/* Explicit one-packet API for exercising dTD progress. Existing
 * descriptor-level host clients retain their at-most-one-dTD API. */
AspemUSBResult stmp3770_usb_host_packet_in(STMP3770USBState* s, unsigned address, unsigned ep,
                                           uint8_t* data, size_t capacity, size_t* actual) {
    if (!actual || (!data && capacity))
        return ASPEM_USB_ERROR;
    *actual = 0;
    uint32_t dtd[8], cap, done = 0;
    AspemUSBResult result = usb_host_dtd(s, address, ep, true, dtd);
    if (result != ASPEM_USB_OK)
        return result;
    if (((s->endptctrl[ep] >> 18) & 3u) == 1u)
        return ASPEM_USB_ERROR; /* Isochronous scheduling is not modeled. */
    if (!usb_mem_read32(usb_dqh_addr(s, ep, true), &cap))
        return ASPEM_USB_ERROR;
    uint32_t mps = (cap & QH_MAX_PKT_MASK) >> QH_MAX_PKT_SHIFT;
    if (!mps || mps > 1024)
        return ASPEM_USB_ERROR;
    uint32_t total = usb_dtd_remaining(dtd), count = MIN(total, mps);
    if (capacity < count)
        return ASPEM_USB_BUFFER_SIZE;
    if (!usb_dtd_buffer_read(dtd, s->ep_progress[usb_ep_index(ep, true)], data, count, &done)) {
        usb_device_advance(s, ep, true, dtd, done, true, DTD_STATUS_DATA_BUF_ERR);
        return ASPEM_USB_ERROR;
    }
    /* With ZLT clear a full final packet is followed by a zero-length
     * packet. Keep the zero-residue active overlay until its ACK. */
    bool retire = done == total && (done < mps || (cap & QH_ZLT));
    if (!usb_device_advance(s, ep, true, dtd, done, retire, 0))
        return ASPEM_USB_ERROR;
    *actual = done;
    return ASPEM_USB_OK;
}

AspemUSBResult stmp3770_usb_host_packet_out(STMP3770USBState* s, unsigned address, unsigned ep,
                                            const uint8_t* data, size_t length, size_t* actual) {
    if (!actual || (!data && length))
        return ASPEM_USB_ERROR;
    *actual = 0;
    uint32_t dtd[8], cap, done = 0;
    AspemUSBResult result = usb_host_dtd(s, address, ep, false, dtd);
    if (result != ASPEM_USB_OK)
        return result;
    if (((s->endptctrl[ep] >> 2) & 3u) == 1u)
        return ASPEM_USB_ERROR; /* Isochronous scheduling is not modeled. */
    if (!usb_mem_read32(usb_dqh_addr(s, ep, false), &cap))
        return ASPEM_USB_ERROR;
    uint32_t mps = (cap & QH_MAX_PKT_MASK) >> QH_MAX_PKT_SHIFT;
    if (!mps || mps > 1024)
        return ASPEM_USB_ERROR;
    uint32_t total = usb_dtd_remaining(dtd);
    uint32_t count = (uint32_t)MIN(MIN(length, (size_t)mps), (size_t)total);
    bool ok =
        usb_dtd_buffer_write(dtd, s->ep_progress[usb_ep_index(ep, false)], data, count, &done);
    if (!ok || length > mps || length > total) {
        usb_device_advance(s, ep, false, dtd, done, true, DTD_STATUS_DATA_BUF_ERR);
        return ASPEM_USB_ERROR;
    }
    bool retire = done < mps || (done == total && (cap & QH_ZLT));
    if (!usb_device_advance(s, ep, false, dtd, done, retire, 0))
        return ASPEM_USB_ERROR;
    *actual = done;
    return ASPEM_USB_OK;
}

/*
 * Process a virtual host action (triggered by writing to REG_VH_ACTION).
 */
static void usb_vh_process_action(STMP3770USBState* s, uint32_t action) {
    unsigned int ep = action & 0x1F;
    unsigned int type = (action >> VH_ACTION_TYPE_SHIFT) & 0x7;

    if (ep >= STMP3770_USB_NUM_ENDPOINTS) {
        return;
    }

    /* Only valid in a clocked device controller. */
    if (s->clock_gated || usb_host_mode(s)) {
        return;
    }

    switch (type) {
    case VH_ACTION_SETUP:
        usb_device_setup_inject(s, ep);
        break;
    case VH_ACTION_IN:
        s->vh_in_status = 0;
        usb_device_in_transfer(s, ep);
        break;
    case VH_ACTION_OUT:
        usb_device_out_transfer(s, ep);
        break;
    default:
        break;
    }
}

static void usb_update_irq(STMP3770USBState* s) {
    /* NAKI is a read-only derived level, not a W1C event. Both the
     * per-endpoint mask and USBINTR.NAKE must enable interrupt delivery. */
    if (!usb_host_mode(s) && (s->endptnak & s->endptnaken))
        s->usbsts |= USBSTS_NAKI;
    else
        s->usbsts &= ~USBSTS_NAKI;
    uint32_t usb_irq = s->usbsts & s->usbintr & USBINTR_WRITABLE_MASK;
    uint32_t otgsc_status = (s->otgsc & OTGSC_STATUS_MASK) >> 16;
    uint32_t otgsc_en = (s->otgsc & OTGSC_EN_MASK) >> 24;
    uint32_t otgsc_irq = (otgsc_status & otgsc_en) & 0x7FU;

    qemu_set_irq(s->irq, (usb_irq | otgsc_irq) != 0);
}

/* The POWER block supplies the four digital VBUS comparator outputs.
 * Software PIOLOCK overrides are visible here, independently of whether
 * an upstream host is physically present. The explicit board cable is a
 * B-side connector (ID high). Sample the status inputs at the existing
 * 1 ms OTG clock; require at least 1 ms of stable sampled input. */
static void usb_sample_otg_inputs(STMP3770USBState* s) {
    if (s->clock_gated || !s->cable_configured)
        return;
    uint32_t old = s->otgsc & OTGSC_CABLE_MASK;
    uint32_t power = stmp3770_power_otg_status(s->power);
    uint32_t inputs = ((s->otgsc & (1U << 5)) ? OTGSC_ID : (old & OTGSC_ID)) |
                      ((power & 1U) ? OTGSC_BSE : 0) | ((power & 2U) ? OTGSC_AVV : 0) |
                      ((power & 4U) ? OTGSC_BSV : 0) | ((power & 8U) ? OTGSC_ASV : 0);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (inputs != s->otg_candidate) {
        s->otg_candidate = inputs;
        s->otg_candidate_since = now;
    }
    if (inputs == old || now - s->otg_candidate_since < INT64_C(1000000))
        return;
    s->otgsc = (s->otgsc & ~OTGSC_CABLE_MASK) | inputs;
    s->otgsc |= (old ^ inputs) << 8;
    usb_update_irq(s);
}

void stmp3770_usb_set_host_connected(STMP3770USBState* s, bool connected) {
    s->cable_configured = true;
    s->host_connected = connected;
    if (!connected) {
        if (!usb_host_mode(s))
            usb_cancel_idle(s);
        s->host_reset_active = s->host_reset_level = false;
        if (!usb_host_mode(s)) {
            s->portsc1 &= ~(PORTSC1_PR | PORTSC1_PE | PORTSC1_CCS | PORTSC1_PSPD | PORTSC1_HSP);
            usb_forget_endpoints(s, USBCTRL_ENDPOINT_BITMAP_MASK);
            s->device_addr = s->device_addr_staged = 0;
        }
    }
    usb_sample_otg_inputs(s);
    usb_update_frindex_timer(s);
}

static bool usb_host_mode(const STMP3770USBState* s) {
    return (s->usbmode & 0x3) == 0x3;
}

/* An attached upstream host transmits SOF continuously after bus reset.
 * Unlike the downstream host schedule, device frames are received from
 * that bus; a cable alone is not a completed reset or an active session. */
static bool usb_device_frames(const STMP3770USBState* s) {
    return (s->usbmode & 3U) == 2U && s->host_connected && !s->host_reset_active && !s->host_idle &&
           !s->host_resuming && (s->portsc1 & PORTSC1_PE) &&
           !(s->portsc1 & (PORTSC1_PHCD | PORTSC1_SUSP)) &&
           stmp3770_usbphy_data_ready(s->phy, (s->portsc1 & PORTSC1_HSP) != 0);
}

static void usb_update_frindex_timer(STMP3770USBState* s) {
    bool host = usb_host_mode(s);
    bool device = usb_device_frames(s);
    bool active = (host || device) && (s->usbcmd & USBCMD_RUN);
    /* Full speed sends one frame per ms. FRINDEX is in microframes. */
    unsigned period_us =
        active ? (!host && !(s->portsc1 & PORTSC1_HSP) ? 1000 : FRINDEX_PERIOD_US) : 0;
    if (period_us == s->frindex_period_us)
        return;
    s->frindex_period_us = period_us;
    ptimer_transaction_begin(s->frindex_ptimer);
    if (period_us) {
        ptimer_set_limit(s->frindex_ptimer, period_us, 1);
        ptimer_run(s->frindex_ptimer, 0);
    } else {
        ptimer_stop(s->frindex_ptimer);
    }
    ptimer_transaction_commit(s->frindex_ptimer);
}

static void usb_frindex_tick(void* opaque) {
    STMP3770USBState* s = opaque;
    unsigned increment = !usb_host_mode(s) && !(s->portsc1 & PORTSC1_HSP) ? 8 : 1;
    uint32_t next = (s->frindex + increment) & FRINDEX_MASK;
    int64_t t0 = EMU_PROF_TIME_START();

    /* Frame List Rollover belongs to the host periodic schedule. A
     * device still wraps its received frame number, but has no frame list. */
    if (usb_host_mode(s) && next < s->frindex) {
        s->usbsts |= USBSTS_FRI;
    }
    s->frindex = next;
    s->usbsts |= USBSTS_SRI;
    usb_update_irq(s);

    EMU_PROF_INC(EMU_PROF_USB_FRINDEX);
    EMU_PROF_TIME_END(EMU_PROF_USB_FRINDEX, t0);
}

static void usb_port_reset_timeout(void* opaque) {
    STMP3770USBState* s = opaque;
    int64_t t0 = EMU_PROF_TIME_START();

    s->portsc1 &= ~PORTSC1_PR;
    s->portsc1 |= PORTSC1_PE | PORTSC1_PEC;

    if (s->portsc1 & PORTSC1_PFSC) {
        s->portsc1 &= ~(PORTSC1_PSPD | PORTSC1_HSP);
    } else {
        s->portsc1 = (s->portsc1 & ~PORTSC1_PSPD) | PORTSC1_PSPD_HIGH | PORTSC1_HSP;
    }

    s->usbsts |= USBSTS_PCI;
    usb_update_irq(s);

    EMU_PROF_INC(EMU_PROF_USB_PORTRESET);
    EMU_PROF_TIME_END(EMU_PROF_USB_PORTRESET, t0);
}

static void usb_otgsc_1ms_tick(void* opaque) {
    STMP3770USBState* s = opaque;
    int64_t t0 = EMU_PROF_TIME_START();

    usb_sample_otg_inputs(s);
    s->otgsc ^= OTGSC_ONEMST;
    s->otgsc |= OTGSC_ONEMSS;
    usb_update_irq(s);

    EMU_PROF_INC(EMU_PROF_USB_OTG1MS);
    EMU_PROF_TIME_END(EMU_PROF_USB_OTG1MS, t0);
}

static void usb_refresh_clock(STMP3770USBState* s) {
    const bool gated = s->digctl_gated || s->pll_gated || s->phy_gated;
    if (s->clock_gated == gated) {
        usb_update_frindex_timer(s);
        return;
    }
    s->clock_gated = gated;
    /* Controller-local counters retain both remaining ticks and fractional
     * phase. The upstream bus transition timer is an external interval. */
    const uint32_t rate = gated ? 0 : 1000000;
    for (unsigned i = 0; i < 2; ++i)
        ptimer_set_freq(s->gptimer_ptimer[i], rate);
    ptimer_set_freq(s->port_reset_ptimer, rate);
    ptimer_set_freq(s->otgsc_1ms_ptimer, rate);
    ptimer_set_freq(s->frindex_ptimer, rate);
    if (gated)
        return;

    /* No comparator sampling took place while gated. Restart debounce. */
    s->otg_candidate = s->otgsc & OTGSC_CABLE_MASK;
    s->otg_candidate_since = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    usb_sample_otg_inputs(s);
    if (s->host_reset_level != s->host_reset_active) {
        stmp3770_usb_host_reset(s, s->host_reset_level, s->host_reset_high_speed);
    } else if (s->bus_transition_due) {
        usb_bus_transition(s);
    } else if (s->host_resuming) {
        s->portsc1 |= PORTSC1_FPR;
        s->usbsts |= USBSTS_PCI;
    }
    usb_update_frindex_timer(s);
    usb_update_irq(s);
}

void stmp3770_usb_set_clock_gate(void* opaque, bool gated) {
    STMP3770USBState* s = opaque;
    s->digctl_gated = gated;
    usb_refresh_clock(s);
}
void stmp3770_usb_set_pll_gate(void* opaque, bool gated) {
    STMP3770USBState* s = opaque;
    s->pll_gated = gated;
    usb_refresh_clock(s);
}
void stmp3770_usb_set_phy_gate(void* opaque, bool gated) {
    STMP3770USBState* s = opaque;
    s->phy_gated = gated;
    usb_refresh_clock(s);
}
static void usb_gptimer_configure(STMP3770USBState* s, unsigned int idx, bool reload) {
    ptimer_state* ptimer = s->gptimer_ptimer[idx];
    uint32_t control = s->gptimer[idx];
    uint64_t count;

    ptimer_transaction_begin(ptimer);
    if (!(control & GPTIMER_RUN)) {
        ptimer_stop(ptimer);
    }
    if (reload) {
        ptimer_set_limit(ptimer, (uint64_t)s->gptimer_load[idx] + 1, 1);
        ptimer_set_count(ptimer, (uint64_t)s->gptimer_load[idx] + 1);
    }
    if (control & GPTIMER_RUN) {
        count = ptimer_get_count(ptimer);
        if (reload || count != 0) {
            ptimer_run(ptimer, (control & GPTIMER_REPEAT) == 0);
        } else {
            s->gptimer[idx] &= ~GPTIMER_RUN;
        }
    }
    ptimer_transaction_commit(ptimer);
}

static void usb_gptimer_tick(void* opaque) {
    STMP3770USBGPTimerCBInfo* info = opaque;
    STMP3770USBState* s = info->s;
    unsigned int idx = info->idx;
    int64_t t0 = EMU_PROF_TIME_START();

    s->usbsts |= USBSTS_GPTIMER0 << idx;
    if (!(s->gptimer[idx] & GPTIMER_REPEAT)) {
        s->gptimer[idx] &= ~GPTIMER_RUN;
    }
    usb_update_irq(s);

    EMU_PROF_INC(EMU_PROF_USB_GPTIMER);
    EMU_PROF_TIME_END(EMU_PROF_USB_GPTIMER, t0);
}

static void usb_controller_reset(STMP3770USBState* s) {
    s->usbcmd = USBCTRL_USBCMD_DEVICE_RESET;
    s->usbsts = 0;
    s->usbintr = 0;
    s->frindex = 0;
    s->frindex_period_us = 0;
    s->device_addr = 0;
    s->device_addr_staged = 0;
    s->endptlistaddr = 0;
    s->asynclistaddr = 0;
    s->ttctrl = 0;
    s->burstsize = USBCTRL_BURSTSIZE_RESET;
    s->txfilltuning = 0;
    s->endptnak = 0;
    s->endptnaken = 0;
    s->portsc1 = 0;
    s->otgsc = USBCTRL_OTGSC_DEVICE_RESET | (s->otgsc & OTGSC_CABLE_MASK);
    s->otg_candidate = s->otgsc & OTGSC_CABLE_MASK;
    s->otg_candidate_since = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->usbmode = 0;
    s->usbmode_written = false;
    s->host_reset_active = s->host_reset_level = s->host_reset_high_speed = false;
    usb_cancel_idle(s);
    s->endptsetupstat = 0;
    s->endptprime = 0;
    s->endptflush = 0;
    usb_forget_endpoints(s, USBCTRL_ENDPOINT_BITMAP_MASK);
    s->endptcomplete = 0;
    memset(s->endptctrl, 0, sizeof(s->endptctrl));
    s->endptctrl[0] = USBCTRL_ENDPTCTRL0_RESET;
    memset(s->gptimer_load, 0, sizeof(s->gptimer_load));
    memset(s->gptimer, 0, sizeof(s->gptimer));
    for (unsigned int i = 0; i < 2; i++) {
        ptimer_transaction_begin(s->gptimer_ptimer[i]);
        ptimer_stop(s->gptimer_ptimer[i]);
        ptimer_set_limit(s->gptimer_ptimer[i], 0, 1);
        ptimer_transaction_commit(s->gptimer_ptimer[i]);
    }

    ptimer_transaction_begin(s->port_reset_ptimer);
    ptimer_stop(s->port_reset_ptimer);
    ptimer_transaction_commit(s->port_reset_ptimer);

    ptimer_transaction_begin(s->otgsc_1ms_ptimer);
    ptimer_stop(s->otgsc_1ms_ptimer);
    ptimer_set_limit(s->otgsc_1ms_ptimer, 1000, 1);
    ptimer_run(s->otgsc_1ms_ptimer, 0);
    ptimer_transaction_commit(s->otgsc_1ms_ptimer);

    ptimer_transaction_begin(s->frindex_ptimer);
    ptimer_stop(s->frindex_ptimer);
    ptimer_transaction_commit(s->frindex_ptimer);

    s->vh_setup_lo = 0;
    s->vh_setup_hi = 0;
    s->vh_out_addr = 0;
    s->vh_out_len = 0;
    s->vh_in_status = 0;
    s->vh_in_addr = 0;
    usb_update_irq(s);
}

static uint64_t usb_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770USBState* s = opaque;

    if ((size == 1 || size == 2) && (offset & 3) + size <= 4) {
        hwaddr base = offset & ~3ULL;
        if (base == REG_ENDPTSETUPSTAT || base == REG_BURSTSIZE) {
            unsigned shift = (offset & 3) * 8;
            uint32_t mask = size == 1 ? 0xFFU : 0xFFFFU;
            uint32_t reg = base == REG_BURSTSIZE ? s->burstsize : s->endptsetupstat;
            return (reg >> shift) & mask;
        }
    }

    switch (offset) {
    case REG_CAPLENGTH:
        if (size == 1) {
            return 0x40;
        }
        break;
    case REG_HCIVERSION:
        if (size == 2) {
            return 0x0100;
        }
        break;
    case REG_DCIVERSION:
        if (size == 2) {
            return 0x0001;
        }
        break;
    default:
        if (size == 4) {
            break;
        }
        /* Fall through to the common invalid-access report below. */
        break;
    }

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usb: unsupported read size %u at offset " HWADDR_FMT_plx "\n", size,
                      offset);
        return 0;
    }

    switch (offset) {
    case REG_CAPLENGTH:
        return 0x01000040;
    case REG_DCIVERSION:
        return 0x00000001;
    case REG_ID:
        return USBCTRL_ID_RESET;
    case REG_HWGENERAL:
        return USBCTRL_ARC_GENERAL_RESET;
    case REG_HWHOST:
        return USBCTRL_HWHOST_RESET;
    case REG_HWDEVICE:
        return USBCTRL_HWDEVICE_RESET;
    case REG_HWTXBUF:
        return USBCTRL_HWTXBUF_RESET;
    case REG_HWRXBUF:
        return USBCTRL_HWRXBUF_RESET;
    case REG_GPTIMER0LD:
    case REG_GPTIMER1LD:
        return s->gptimer_load[(offset - REG_GPTIMER0LD) / 8];
    case REG_GPTIMER0CTRL:
    case REG_GPTIMER1CTRL: {
        unsigned int idx = (offset - REG_GPTIMER0CTRL) / 8;
        uint32_t count;

        count = native_ptimer_visible_count(s->gptimer_ptimer[idx]);
        return (s->gptimer[idx] & (GPTIMER_RUN | GPTIMER_REPEAT)) |
               ((count ? count - 1 : 0) & GPTIMER_COUNT_MASK);
    }
    case REG_SBUSCFG:
        return 0;
    case REG_HCSPARAMS:
        return USBCTRL_HCSPARAMS_RESET;
    case REG_HCCPARAMS:
        return USBCTRL_HCCPARAMS_RESET;
    case REG_DCCPARAMS:
        return USBCTRL_DCCPARAMS_RESET;
    case REG_USBCMD:
        return s->usbcmd;
    case REG_USBSTS: {
        uint32_t v = s->usbsts;
        if (usb_host_mode(s)) {
            if (s->usbcmd & USBCMD_RUN) {
                v &= ~USBSTS_HCH;
                if (s->usbcmd & USBCMD_PSE) {
                    v |= USBSTS_PS;
                } else {
                    v &= ~USBSTS_PS;
                }
                if (s->usbcmd & USBCMD_ASE) {
                    v |= USBSTS_AS;
                } else {
                    v &= ~USBSTS_AS;
                }
            } else {
                v |= USBSTS_HCH;
                v &= ~(USBSTS_PS | USBSTS_AS);
            }
        } else {
            v &= ~(USBSTS_HCH | USBSTS_PS | USBSTS_AS | USBSTS_RCL);
        }
        return v;
    }
    case REG_USBINTR:
        return s->usbintr;
    case REG_FRINDEX:
        return s->frindex;
    case REG_DEVICEADDR:
        return s->device_addr;
    case REG_ENDPTLISTADDR:
        return s->endptlistaddr;
    case REG_TTCTRL:
        return s->ttctrl;
    case REG_BURSTSIZE:
        return s->burstsize;
    case REG_TXFILLTUNING:
        return s->txfilltuning;
    case REG_ULPIVIEWPORT:
        return 0;
    case REG_ENDPTNAK:
        return s->endptnak;
    case REG_ENDPTNAKEN:
        return s->endptnaken;
    case REG_CONFIGFLAG:
        return 0;
    case REG_PORTSC1: {
        uint32_t v = s->portsc1 & PORTSC1_KNOWN_MASK;
        if (usb_host_mode(s) && !(v & PORTSC1_PP))
            v &= ~PORTSC1_PR;
        if (!usb_host_mode(s) && s->phy) {
            bool detect = false;
            unsigned lines = stmp3770_usbphy_detect_lines(s->phy, &detect);
            if (detect || s->host_reset_active || s->cable_configured) {
                v &= ~PORTSC1_LS;
                if (s->host_reset_active)
                    lines = 0;
                else if (s->host_resuming)
                    lines = 1; /* upstream resume drives full-speed K */
                else if (v & PORTSC1_SUSP)
                    lines = 2; /* suspended bus returns to full-speed J */
                else if (!detect && s->host_connected && (s->usbmode & 3U) == 2U &&
                         (s->usbcmd & USBCMD_RUN))
                    lines = (v & PORTSC1_HSP) ? 0 : 2;
                v |= (lines & 3U) << 10;
            }
        }
        return v;
    }
    case REG_OTGSC:
        return s->otgsc & OTGSC_KNOWN_MASK;
    case REG_USBMODE:
        return s->usbmode;
    case REG_ENDPTSETUPSTAT:
        return s->endptsetupstat;
    case REG_ENDPTPRIME:
        return s->endptprime;
    case REG_ENDPTFLUSH:
        return s->endptflush;
    case REG_ENDPTSTAT:
        return s->endptstat;
    case REG_ENDPTCOMPLETE:
        return s->endptcomplete;
    case REG_ENDPTCTRL0 ... REG_ENDPTCTRL4:
        return s->endptctrl[(offset - REG_ENDPTCTRL0) / 4];
    case REG_VH_SETUP_LO:
        return s->vh_setup_lo;
    case REG_VH_SETUP_HI:
        return s->vh_setup_hi;
    case REG_VH_OUT_ADDR:
        return s->vh_out_addr;
    case REG_VH_OUT_LEN:
        return s->vh_out_len;
    case REG_VH_IN_STATUS:
        return s->vh_in_status;
    case REG_VH_IN_ADDR:
        return s->vh_in_addr;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usb: read from unimplemented offset " HWADDR_FMT_plx "\n", offset);
        return 0;
    }
}

static void usb_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770USBState* s = opaque;

    if ((size == 1 || size == 2) && (offset & ~3ULL) == REG_ENDPTSETUPSTAT &&
        (offset & 3) + size <= 4) {
        unsigned shift = (offset & 3) * 8;
        uint32_t mask = size == 1 ? 0xFFU : 0xFFFFU;
        uint32_t clear = ((uint32_t)value & mask) << shift;
        s->endptsetupstat &= ~(clear & USBCTRL_ENDPTSETUP_MASK);
        return;
    }

    if ((size == 1 || size == 2) && (offset & ~3ULL) == REG_BURSTSIZE && (offset & 3) + size <= 4) {
        unsigned shift = (offset & 3) * 8;
        uint32_t mask = (size == 1 ? 0xFFU : 0xFFFFU) << shift;
        s->burstsize = ((s->burstsize & ~mask) | (((uint32_t)value << shift) & mask)) &
                       USBCTRL_BURSTSIZE_WRITABLE_MASK;
        return;
    }
    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usb: unsupported write size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return;
    }

    switch (offset) {
    case REG_USBCMD:
        s->usbcmd = (uint32_t)value & USBCMD_WRITABLE_MASK;
        if (s->usbcmd & USBCMD_RST) {
            usb_controller_reset(s);
        }
        /*
         * IAA doorbell (host only): software writes 1 to USBCMD.IAA to
         * request an interrupt on the next async schedule advance.  Since
         * the async schedule is not modelled, immediately set USBSTS.AAI
         * and self-clear USBCMD.IAA.
         */
        if (s->usbcmd & USBCMD_IAA) {
            s->usbcmd &= ~USBCMD_IAA;
            if (usb_host_mode(s)) {
                s->usbsts |= USBSTS_AAI;
            }
        }
        if (!(s->usbcmd & USBCMD_RUN) && (s->host_idle || s->host_resuming))
            usb_cancel_idle(s);
        usb_update_frindex_timer(s);
        usb_update_irq(s);
        break;
    case REG_USBSTS:
        /* Write-1-to-clear */
        s->usbsts &= ~((uint32_t)value & USBSTS_W1C_MASK);
        usb_update_irq(s);
        break;
    case REG_USBINTR:
        s->usbintr = (uint32_t)value & USBCTRL_USBINTR_WRITABLE_MASK;
        usb_update_irq(s);
        break;
    case REG_FRINDEX:
        if (usb_host_mode(s)) {
            s->frindex = (uint32_t)value & FRINDEX_MASK;
        }
        break;
    case REG_DEVICEADDR:
        if (usb_host_mode(s)) {
            /* Host mode: PERIODICLISTBASE - bits 31:12 writable */
            s->device_addr = (uint32_t)value & USBCTRL_PERIODICLISTBASE_WRITABLE_MASK;
        } else {
            /*
             * Device mode: DEVICEADDR - USBADR[31:25] + USBADRA[24].
             * USBADRA staged-address mechanism:
             *   USBADRA=0: USBADR updates immediately.
             *   USBADRA=1: USBADR staged in hidden register, loaded on
             *              next IN ACK on EP0; cleared on OUT/SETUP or reset.
             */
            uint32_t val = (uint32_t)value & USBCTRL_DEVICEADDR_WRITABLE_MASK;
            if (val & DEVICEADDR_USBADRA) {
                /* Stage the new USBADR, keep old device_addr visible */
                s->device_addr_staged = val & ~DEVICEADDR_USBADRA;
                s->device_addr = (s->device_addr & ~DEVICEADDR_USBADRA) | DEVICEADDR_USBADRA;
            } else {
                s->device_addr_staged = 0;
                s->device_addr = val;
            }
        }
        break;
    case REG_ENDPTLISTADDR:
        if (usb_host_mode(s)) {
            /* Host mode: ASYNCLISTADDR - bits 31:5 writable */
            s->endptlistaddr = (uint32_t)value & USBCTRL_ASYNCLISTADDR_WRITABLE_MASK;
        } else {
            /* Device mode: ENDPTLISTADDR - bits 31:11 writable */
            s->endptlistaddr = (uint32_t)value & USBCTRL_ENDPTLISTADDR_WRITABLE_MASK;
        }
        break;
    case REG_TTCTRL:
        s->ttctrl = (uint32_t)value & USBCTRL_TTCTRL_WRITABLE_MASK;
        break;
    case REG_BURSTSIZE:
        s->burstsize = (uint32_t)value & USBCTRL_BURSTSIZE_WRITABLE_MASK;
        break;
    case REG_TXFILLTUNING:
        s->txfilltuning = (uint32_t)value & USBCTRL_TXFILLTUNING_WRITABLE_MASK;
        break;
    case REG_ENDPTNAK:
        /* Write-1-to-clear */
        s->endptnak &= ~((uint32_t)value & USBCTRL_ENDPOINT_BITMAP_MASK);
        usb_update_irq(s);
        break;
    case REG_ENDPTNAKEN:
        s->endptnaken = (uint32_t)value & USBCTRL_ENDPOINT_BITMAP_MASK;
        usb_update_irq(s);
        break;
    case REG_PORTSC1: {
        uint32_t val = (uint32_t)value;
        uint32_t writable = PORTSC1_ALWAYS_RW;
        uint32_t old_portsc1 = s->portsc1;
        bool old_pe = (old_portsc1 & PORTSC1_PE) != 0;
        bool old_pr = (old_portsc1 & PORTSC1_PR) != 0;

        if ((s->usbmode & 0x3) == 0x3) {
            /* Host mode: PP/PR/SUSP/PE are writable. */
            writable |= PORTSC1_HOST_RW;
        }

        /* The upstream resume sequence cannot be ended by a guest write. */
        if (s->host_resuming)
            writable &= ~PORTSC1_FPR;

        /* Update all writable, non-W1C fields. */
        s->portsc1 &= ~writable;
        s->portsc1 |= val & writable;

        /* PEC is set on a PE transition (0->1 or 1->0). */
        bool new_pe = (s->portsc1 & PORTSC1_PE) != 0;
        if (old_pe != new_pe) {
            s->portsc1 |= PORTSC1_PEC;
        }

        /* W1C: writing 1 clears CSC/PEC/OCC. */
        s->portsc1 &= ~(val & PORTSC1_W1C_MASK);

        s->portsc1 &= PORTSC1_KNOWN_MASK;

        /* PR is only meaningful when port power is on. */
        if (usb_host_mode(s) && !(s->portsc1 & PORTSC1_PP))
            s->portsc1 &= ~PORTSC1_PR;

        bool new_pr = (s->portsc1 & PORTSC1_PR) != 0;
        if (usb_host_mode(s) && !old_pr && new_pr) {
            ptimer_transaction_begin(s->port_reset_ptimer);
            ptimer_set_limit(s->port_reset_ptimer, 10000, 1);
            ptimer_run(s->port_reset_ptimer, 1);
            ptimer_transaction_commit(s->port_reset_ptimer);
        } else if (usb_host_mode(s) && old_pr && !new_pr) {
            ptimer_transaction_begin(s->port_reset_ptimer);
            ptimer_stop(s->port_reset_ptimer);
            ptimer_transaction_commit(s->port_reset_ptimer);
        }
        usb_update_frindex_timer(s);
        break;
    }
    case REG_OTGSC: {
        uint32_t val = (uint32_t)value;

        /* Status bits (22:16) are write-1-to-clear. */
        s->otgsc &= ~(val & OTGSC_STATUS_MASK);

        /* Enable (30:24) and control (7:0) fields are fully writable. */
        s->otgsc &= ~(OTGSC_EN_MASK | OTGSC_CTRL_MASK);
        s->otgsc |= val & (OTGSC_EN_MASK | OTGSC_CTRL_MASK);

        s->otgsc &= OTGSC_KNOWN_MASK;
        usb_update_irq(s);
        break;
    }
    case REG_USBMODE:
        if (!s->usbmode_written) {
            s->usbmode = (uint32_t)value & USBCTRL_USBMODE_WRITABLE_MASK;
            s->usbmode_written = true;
            usb_update_frindex_timer(s);
        }
        break;
    case REG_ENDPTSETUPSTAT:
        s->endptsetupstat &= ~((uint32_t)value & USBCTRL_ENDPTSETUP_MASK);
        break;
    case REG_ENDPTPRIME:
        s->endptprime = 0;
        if (s->clock_gated)
            break;
        for (unsigned ep = 0; ep < STMP3770_USB_NUM_ENDPOINTS; ep++) {
            if (value & (1U << ep)) {
                usb_device_prime(s, ep, false);
            }
            if (value & (1U << (16 + ep))) {
                usb_device_prime(s, ep, true);
            }
        }
        break;
    case REG_ENDPTFLUSH:
        s->endptflush = 0;
        usb_forget_endpoints(s, (uint32_t)value & USBCTRL_ENDPOINT_BITMAP_MASK);
        break;
    case REG_ENDPTCOMPLETE:
        s->endptcomplete &= ~((uint32_t)value & USBCTRL_ENDPOINT_BITMAP_MASK);
        break;
    case REG_ENDPTCTRL0:
        s->endptctrl[0] =
            USBCTRL_ENDPTCTRL0_RESET | ((uint32_t)value & USBCTRL_ENDPTCTRL0_WRITABLE_MASK);
        if (s->endptsetupstat & 1U) {
            usb_setup_clear_control_stalls(s, 0);
        }
        break;
    case REG_ENDPTCTRL1 ... REG_ENDPTCTRL4: {
        uint32_t idx = (offset - REG_ENDPTCTRL0) / 4;
        uint32_t val = (uint32_t)value & USBCTRL_ENDPTCTRLN_WRITABLE_MASK;

        /* TXR/RXR are self-clearing and reset the TXD/RXD data toggle. */
        if (val & ENDPTCTRLN_TXR) {
            val &= ~(ENDPTCTRLN_TXR | ENDPTCTRLN_TXD);
        }
        if (val & ENDPTCTRLN_RXR) {
            val &= ~(ENDPTCTRLN_RXR | ENDPTCTRLN_RXD);
        }

        s->endptctrl[idx] = val;
        if (s->endptsetupstat & (1U << idx)) {
            usb_setup_clear_control_stalls(s, idx);
        }
        break;
    }
    case REG_GPTIMER0LD:
    case REG_GPTIMER1LD:
        s->gptimer_load[(offset - REG_GPTIMER0LD) / 8] = (uint32_t)value & GPTIMER_COUNT_MASK;
        break;
    case REG_GPTIMER0CTRL:
    case REG_GPTIMER1CTRL: {
        unsigned int idx = (offset - REG_GPTIMER0CTRL) / 8;
        uint32_t control = (uint32_t)value;
        bool reload = (control & GPTIMER_RESET) != 0;

        s->gptimer[idx] = control & (GPTIMER_CONTROL_WRITABLE_MASK & ~GPTIMER_RESET);
        usb_gptimer_configure(s, idx, reload);
        break;
    }
    case REG_VH_SETUP_LO:
        s->vh_setup_lo = (uint32_t)value;
        break;
    case REG_VH_SETUP_HI:
        s->vh_setup_hi = (uint32_t)value;
        break;
    case REG_VH_OUT_ADDR:
        s->vh_out_addr = (uint32_t)value;
        break;
    case REG_VH_OUT_LEN:
        s->vh_out_len = (uint32_t)value;
        break;
    case REG_VH_IN_ADDR:
        s->vh_in_addr = (uint32_t)value;
        break;
    case REG_VH_ACTION:
        usb_vh_process_action(s, (uint32_t)value);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usb: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
        break;
    }
}

static const MemoryRegionOps usb_ops = {
    .read = usb_read,
    .write = usb_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void usb_reset(DeviceState* dev) {
    STMP3770USBState* s = STMP3770_USB(dev);

    usb_controller_reset(s);

    usb_update_irq(s);
}

static void usb_realize(DeviceState* dev, Error** errp) {
    STMP3770USBState* s = STMP3770_USB(dev);
    SysBusDevice* sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &usb_ops, s, TYPE_STMP3770_USB, 0x1000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
}

static void usb_finalize(Object* obj) {
    STMP3770USBState* s = STMP3770_USB(obj);

    for (unsigned int i = 0; i < 2; i++) {
        ptimer_free(s->gptimer_ptimer[i]);
    }
    g_free(s->gptimer_cb_info);
    ptimer_free(s->port_reset_ptimer);
    ptimer_free(s->otgsc_1ms_ptimer);
    ptimer_free(s->frindex_ptimer);
    ptimer_free(s->bus_transition_ptimer);
}

static void usb_init(Object* obj) {
    STMP3770USBState* s = STMP3770_USB(obj);

    s->gptimer_cb_info = g_new0(STMP3770USBGPTimerCBInfo, 2);
    for (unsigned int i = 0; i < 2; i++) {
        s->gptimer_cb_info[i].s = s;
        s->gptimer_cb_info[i].idx = i;
        s->gptimer_ptimer[i] = ptimer_init(usb_gptimer_tick, &s->gptimer_cb_info[i],
                                           PTIMER_POLICY_NO_COUNTER_ROUND_DOWN |
                                               PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT);
        ptimer_transaction_begin(s->gptimer_ptimer[i]);
        ptimer_set_freq(s->gptimer_ptimer[i], 1000000);
        ptimer_set_limit(s->gptimer_ptimer[i], 0, 1);
        ptimer_transaction_commit(s->gptimer_ptimer[i]);
    }

    s->port_reset_ptimer =
        ptimer_init(usb_port_reset_timeout, s,
                    PTIMER_POLICY_NO_COUNTER_ROUND_DOWN | PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT);
    ptimer_transaction_begin(s->port_reset_ptimer);
    ptimer_set_freq(s->port_reset_ptimer, 1000000);
    ptimer_set_limit(s->port_reset_ptimer, 0, 1);
    ptimer_transaction_commit(s->port_reset_ptimer);

    s->otgsc_1ms_ptimer =
        ptimer_init(usb_otgsc_1ms_tick, s,
                    PTIMER_POLICY_NO_COUNTER_ROUND_DOWN | PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT);
    ptimer_transaction_begin(s->otgsc_1ms_ptimer);
    ptimer_set_freq(s->otgsc_1ms_ptimer, 1000000);
    ptimer_set_limit(s->otgsc_1ms_ptimer, 0, 1);
    ptimer_transaction_commit(s->otgsc_1ms_ptimer);

    s->frindex_ptimer =
        ptimer_init(usb_frindex_tick, s,
                    PTIMER_POLICY_NO_COUNTER_ROUND_DOWN | PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT);
    ptimer_transaction_begin(s->frindex_ptimer);
    ptimer_set_freq(s->frindex_ptimer, 1000000);
    ptimer_set_limit(s->frindex_ptimer, FRINDEX_PERIOD_US, 1);
    ptimer_transaction_commit(s->frindex_ptimer);

    s->bus_transition_ptimer =
        ptimer_init(usb_bus_transition, s,
                    PTIMER_POLICY_NO_COUNTER_ROUND_DOWN | PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT);
    ptimer_transaction_begin(s->bus_transition_ptimer);
    ptimer_set_freq(s->bus_transition_ptimer, 1000000);
    ptimer_transaction_commit(s->bus_transition_ptimer);

    usb_controller_reset(s);
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static const NativeStateField usb_state_fields[] = {
    NS_WORD(STMP3770USBState, usbcmd),
    NS_WORD(STMP3770USBState, usbsts),
    NS_WORD(STMP3770USBState, usbintr),
    NS_WORD(STMP3770USBState, frindex),
    NS_WORD(STMP3770USBState, frindex_period_us),
    NS_WORD(STMP3770USBState, device_addr),
    NS_WORD(STMP3770USBState, device_addr_staged),
    NS_WORD(STMP3770USBState, endptlistaddr),
    NS_WORD(STMP3770USBState, asynclistaddr),
    NS_WORD(STMP3770USBState, ttctrl),
    NS_WORD(STMP3770USBState, burstsize),
    NS_WORD(STMP3770USBState, txfilltuning),
    NS_WORD(STMP3770USBState, endptnak),
    NS_WORD(STMP3770USBState, endptnaken),
    NS_WORD(STMP3770USBState, portsc1),
    NS_WORD(STMP3770USBState, otgsc),
    NS_WORD(STMP3770USBState, usbmode),
    NS_WORD(STMP3770USBState, otg_candidate),
    NS_WORD(STMP3770USBState, endptsetupstat),
    NS_WORD(STMP3770USBState, endptprime),
    NS_WORD(STMP3770USBState, endptflush),
    NS_WORD(STMP3770USBState, endptstat),
    NS_WORD(STMP3770USBState, endptcomplete),
    NS_WORD(STMP3770USBState, ep_progress),
    NS_WORD(STMP3770USBState, endptctrl),
    NS_WORD(STMP3770USBState, gptimer_load),
    NS_WORD(STMP3770USBState, gptimer),
    NS_WORD(STMP3770USBState, vh_setup_lo),
    NS_WORD(STMP3770USBState, vh_setup_hi),
    NS_WORD(STMP3770USBState, vh_out_addr),
    NS_WORD(STMP3770USBState, vh_out_len),
    NS_WORD(STMP3770USBState, vh_in_status),
    NS_WORD(STMP3770USBState, vh_in_addr),
    NS_FLAG(STMP3770USBState, usbmode_written),
    NS_FLAG(STMP3770USBState, host_connected),
    NS_FLAG(STMP3770USBState, cable_configured),
    NS_FLAG(STMP3770USBState, host_reset_active),
    NS_FLAG(STMP3770USBState, host_idle),
    NS_FLAG(STMP3770USBState, host_resuming),
    NS_FLAG(STMP3770USBState, clock_gated),
    NS_FLAG(STMP3770USBState, digctl_gated),
    NS_FLAG(STMP3770USBState, pll_gated),
    NS_FLAG(STMP3770USBState, phy_gated),
    NS_FLAG(STMP3770USBState, bus_transition_due),
    NS_FLAG(STMP3770USBState, host_reset_level),
    NS_FLAG(STMP3770USBState, host_reset_high_speed),
    NS_LONG(STMP3770USBState, otg_candidate_since),
};
static bool validate_usb_state(const DeviceState* device) {
    const STMP3770USBState* s = (const STMP3770USBState*)device;
    for (unsigned ep = 0; ep < STMP3770_USB_NUM_ENDPOINTS; ++ep) {
        for (unsigned tx = 0; tx < 2; ++tx) {
            uint32_t progress = s->ep_progress[usb_ep_index(ep, tx)];
            if (progress > 0x7fffu || (progress && !(s->endptstat & (1u << (ep + 16 * tx)))))
                return false;
        }
    }
    return s->clock_gated == (s->digctl_gated || s->pll_gated || s->phy_gated) &&
           s->otg_candidate_since >= 0 &&
           (s->frindex_period_us == 0 || s->frindex_period_us == 125 ||
            s->frindex_period_us == 1000);
}

const NativeDeviceType native_type_stmp3770_usb = {
    .name = TYPE_STMP3770_USB,
    .bytes = sizeof(STMP3770USBState),
    .init = usb_init,
    .defaults = NULL,
    .realize = usb_realize,
    .reset = usb_reset,
    .finalize = usb_finalize,
    .unrealize = NULL,
    .copy_state = native_device_copy_fields,
    .state_fields = usb_state_fields,
    .state_field_count = ARRAY_SIZE(usb_state_fields),
    .state_version = 4,
    .validate_state = validate_usb_state,
};
