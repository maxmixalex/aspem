/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
#include "device_state.h"
#include "aspem_platform.h"
/*
 * STMP3770 USB PHY emulation
 *
 * Based on STMP3770 Reference Manual Chapter 10
 *
 * Copyright (C) 2024
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "hw/usb/stmp3770_usbphy.h"

#define REG_PWD 0x000
#define REG_TX 0x010
#define REG_RX 0x020
#define REG_CTRL 0x030
#define REG_STATUS 0x040
#define REG_DEBUG 0x050
#define REG_DEBUG0_STATUS 0x060
#define REG_DEBUG1 0x070
#define REG_VERSION 0x080

#define PWD_WRITABLE_MASK 0x001F7C00U
#define TX_WRITABLE_MASK 0x1FAF2F8FU
#define RX_WRITABLE_MASK 0x00400033U
#define CTRL_SFTRST (1U << 31)
#define CTRL_CLKGATE (1U << 30)
#define CTRL_UTMI_SUSPENDM (1U << 29)
#define CTRL_RESUME_IRQ (1U << 10)
#define CTRL_RESUME_ENABLE (1U << 9)
#define CTRL_IRQ_FLAGS ((1U << 12) | CTRL_RESUME_IRQ | (1U << 3))
#define CTRL_WRITABLE_MASK 0xD0003EBFU
#define DEBUG_WRITABLE_MASK 0x7F1F1F3FU
#define DEBUG1_WRITABLE_MASK 0x0000700FU
#define STATUS_OTGID_STATUS (1U << 8)

#define PWD_RESET_VALUE 0x001F7C00U
#define TX_RESET_VALUE 0x10060607U
#define RX_RESET_VALUE 0x00000000U
#define CTRL_RESET_VALUE 0xC0000001U
#define DEBUG_RESET_VALUE 0x7F180000U
#define DEBUG0_STATUS_RESET_VALUE 0x0000900DU
#define DEBUG1_RESET_VALUE 0x00001000U

static void usbphy_apply_sct(uint32_t* reg, uint32_t value, int sct) {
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

static bool usbphy_plugin_condition(STMP3770USBPHYState* s) {
    bool enabled = !(s->ctrl & (CTRL_SFTRST | CTRL_CLKGATE)) && (s->ctrl & (1U << 4));
    bool polarity = (s->ctrl & (1U << 5)) != 0;

    return enabled && (s->host_connected != polarity);
}

static void usbphy_update_plugin(STMP3770USBPHYState* s) {
    bool condition = usbphy_plugin_condition(s);

    if (condition && !s->plugin_condition) {
        s->ctrl |= 1U << 12;
    }
    s->plugin_condition = condition;
    qemu_set_irq(s->irq, (s->ctrl & (s->ctrl << 1) & CTRL_IRQ_FLAGS) != 0);
}

void stmp3770_usbphy_signal_resume(STMP3770USBPHYState* s) {
    if (s && !(s->ctrl & CTRL_SFTRST) && (s->ctrl & CTRL_RESUME_ENABLE)) {
        s->ctrl |= CTRL_RESUME_IRQ;
        usbphy_update_plugin(s);
    }
}

static void usbphy_host_input(void* opaque, int n, int level) {
    STMP3770USBPHYState* s = opaque;

    s->host_connected = !!level;
    s->cable_configured = true;
    usbphy_update_plugin(s);
}

static void usbphy_notify_clock(STMP3770USBPHYState* s) {
    if (s->clock_cb)
        s->clock_cb(s->clock_opaque, (s->ctrl & (CTRL_SFTRST | CTRL_CLKGATE)) != 0);
}
void stmp3770_usbphy_set_clock_callback(STMP3770USBPHYState* s, void (*cb)(void*, bool),
                                        void* opaque) {
    s->clock_cb = cb;
    s->clock_opaque = opaque;
    usbphy_notify_clock(s);
}
bool stmp3770_usbphy_data_ready(const STMP3770USBPHYState* s, bool high_speed) {
    /* Only independent receive/FS-driver power controls are enforced.
     * Shared charger bias and unused TXPWDCOMP/TXPWDVBG are not inferred. */
    const uint32_t mask = high_speed ? 0x001a0000u : 0x00040400u;
    return s && !(s->ctrl & (CTRL_SFTRST | CTRL_CLKGATE)) && !(s->pwd & mask);
}
static void usbphy_reset_registers(STMP3770USBPHYState* s) {
    s->pwd = PWD_RESET_VALUE;
    s->tx = TX_RESET_VALUE;
    s->rx = RX_RESET_VALUE;
    s->ctrl = CTRL_RESET_VALUE;
    s->plugin_condition = false;
    usbphy_update_plugin(s);
    usbphy_notify_clock(s);
}

static void usbphy_cold_reset(STMP3770USBPHYState* s) {
    usbphy_reset_registers(s);
    s->status = 0;
    s->debug = DEBUG_RESET_VALUE;
    s->debug1 = DEBUG1_RESET_VALUE;
}

static uint32_t usbphy_ctrl_read(STMP3770USBPHYState* s) {
    uint32_t ctrl = s->ctrl & ~CTRL_UTMI_SUSPENDM;

    if ((s->pwd & PWD_WRITABLE_MASK) != PWD_WRITABLE_MASK) {
        ctrl |= CTRL_UTMI_SUSPENDM;
    }
    return ctrl;
}

unsigned stmp3770_usbphy_detect_lines(const STMP3770USBPHYState* s, bool* active) {
    /* ENDEVPLUGINDETECT connects weak pullups to both data wires. A PC's
     * stronger 15 kOhm terminations win; with no host, the locally enabled
     * pulldowns (DEBUG.HSTPULLDOWN/ENHSTPULLDOWN) determine the sample. */
    *active = !(s->ctrl & (CTRL_SFTRST | CTRL_CLKGATE)) && (s->ctrl & (1U << 4));
    if (!*active || s->host_connected)
        return 0;
    unsigned override = (s->debug >> 4) & 3U;
    unsigned pulldown = (s->debug >> 2) & 3U;
    return override & ~pulldown;
}

static uint64_t usbphy_read(void* opaque, hwaddr offset, unsigned size) {
    STMP3770USBPHYState* s = opaque;

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usbphy: unsupported read size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return 0;
    }

    switch (offset) {
    case REG_PWD:
        return s->pwd;
    case REG_TX:
        return s->tx;
    case REG_RX:
        return s->rx;
    case REG_CTRL:
        return usbphy_ctrl_read(s);
    case REG_STATUS:
        /* Physical cable detection is separate from guest-programmed
         * polarity. The guest handles the event and flips polarity itself. */
        return (s->status & ~((1U << 6) | STATUS_OTGID_STATUS | CTRL_RESUME_IRQ)) |
               (s->ctrl & CTRL_RESUME_IRQ) | (s->cable_configured ? STATUS_OTGID_STATUS : 0) |
               ((s->host_connected && (s->ctrl & (1U << 4))) ? (1U << 6) : 0);
    case REG_DEBUG:
        return s->debug;
    case REG_DEBUG0_STATUS:
        return DEBUG0_STATUS_RESET_VALUE;
    case REG_DEBUG1:
        return s->debug1;
    case REG_VERSION:
        return 0x03000000;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usbphy: read from unimplemented offset " HWADDR_FMT_plx "\n",
                      offset);
        return 0;
    }
}

static void usbphy_write(void* opaque, hwaddr offset, uint64_t value, unsigned size) {
    STMP3770USBPHYState* s = opaque;
    int sct = (offset >> 2) & 3;

    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "stmp3770-usbphy: unsupported write size %u at offset " HWADDR_FMT_plx "\n",
                      size, offset);
        return;
    }

    if ((offset & ~0xC) == REG_PWD) {
        usbphy_apply_sct(&s->pwd, (uint32_t)value & PWD_WRITABLE_MASK, sct);
        usbphy_notify_clock(s);
        return;
    }

    if ((offset & ~0xC) == REG_TX) {
        if (sct != 3) {
            usbphy_apply_sct(&s->tx, (uint32_t)value & TX_WRITABLE_MASK, sct);
        }
        return;
    }

    if ((offset & ~0xC) == REG_RX) {
        if (sct != 3) {
            usbphy_apply_sct(&s->rx, (uint32_t)value & RX_WRITABLE_MASK, sct);
        }
        return;
    }

    if ((offset & ~0xC) == REG_CTRL) {
        uint32_t pending = s->ctrl & CTRL_IRQ_FLAGS;
        usbphy_apply_sct(&s->ctrl, (uint32_t)value & CTRL_WRITABLE_MASK, sct);
        /* A general write or TOG must not acknowledge latched PHY IRQs. */
        if (sct != 2)
            s->ctrl |= pending;
        if (s->ctrl & CTRL_SFTRST) {
            usbphy_reset_registers(s);
        }
        usbphy_update_plugin(s);
        usbphy_notify_clock(s);
        return;
    }

    if ((offset & ~0xC) == REG_DEBUG) {
        usbphy_apply_sct(&s->debug, (uint32_t)value & DEBUG_WRITABLE_MASK, sct);
        return;
    }

    if ((offset & ~0xC) == REG_DEBUG1) {
        usbphy_apply_sct(&s->debug1, (uint32_t)value & DEBUG1_WRITABLE_MASK, sct);
        return;
    }

    if (offset == REG_STATUS) {
        /* STATUS is read-only; writes are ignored. */
        return;
    }

    qemu_log_mask(LOG_GUEST_ERROR,
                  "stmp3770-usbphy: write to unimplemented offset " HWADDR_FMT_plx "\n", offset);
}

static const MemoryRegionOps usbphy_ops = {
    .read = usbphy_read,
    .write = usbphy_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid =
        {
            .min_access_size = 1,
            .max_access_size = 4,
        },
};

static void usbphy_reset(DeviceState* dev) {
    STMP3770USBPHYState* s = STMP3770_USBPHY(dev);

    usbphy_cold_reset(s);
}

static void usbphy_realize(DeviceState* dev, Error** errp) {
    STMP3770USBPHYState* s = STMP3770_USBPHY(dev);
    SysBusDevice* sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &usbphy_ops, s, TYPE_STMP3770_USBPHY, 0x2000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    qdev_init_gpio_in_named(dev, usbphy_host_input, "host-connected", 1);
}

static void usbphy_init(Object* obj) {
    STMP3770USBPHYState* s = STMP3770_USBPHY(obj);

    usbphy_cold_reset(s);
}

static void native_type_stmp3770_usbphy_defaults(DeviceState* dev) {
    ((STMP3770USBPHYState*)dev)->host_connected = false;
}

/* In-memory fork: preserve the destination's host connections and callbacks. */
static const NativeStateField usbphy_state_fields[] = {
    NS_WORD(STMP3770USBPHYState, pwd),
    NS_WORD(STMP3770USBPHYState, tx),
    NS_WORD(STMP3770USBPHYState, rx),
    NS_WORD(STMP3770USBPHYState, ctrl),
    NS_WORD(STMP3770USBPHYState, status),
    NS_WORD(STMP3770USBPHYState, debug),
    NS_WORD(STMP3770USBPHYState, debug1),
    NS_FLAG(STMP3770USBPHYState, host_connected),
    NS_FLAG(STMP3770USBPHYState, cable_configured),
    NS_FLAG(STMP3770USBPHYState, plugin_condition),
};

const NativeDeviceType native_type_stmp3770_usbphy = {
    .name = TYPE_STMP3770_USBPHY,
    .bytes = sizeof(STMP3770USBPHYState),
    .init = usbphy_init,
    .defaults = native_type_stmp3770_usbphy_defaults,
    .realize = usbphy_realize,
    .reset = usbphy_reset,
    .finalize = NULL,
    .unrealize = NULL,
    .copy_state = native_device_copy_fields,
    .state_fields = usbphy_state_fields,
    .state_field_count = ARRAY_SIZE(usbphy_state_fields),
    .state_version = 1,
};
