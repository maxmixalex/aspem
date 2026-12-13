/*
 * STMP3770 Power Supply (POWER)
 *
 * Based on STMP3770 Reference Manual Chapter 29
 *
 * Features:
 * - Power control / 5V control / minimum power registers
 * - Charge control / regulator controls (VDDD/VDDA/VDDIO)
 * - DC-DC function, limits, loop control
 * - Status register (VBUSVALID, LINREG_OK, DC_OK, etc.)
 * - Speed, battery monitor, reset, debug, special, version
 * - SET/CLR/TOG register variants on applicable registers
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

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/misc/stmp3770_power.h"

/* Register offsets (from Chapter 29.3 Register Map) */
#define REG_CTRL                0x000
#define REG_5VCTRL              0x010
#define REG_MINPWR              0x020
#define REG_CHARGE              0x030
#define REG_VDDDCTRL            0x040
#define REG_VDDACTRL            0x050
#define REG_VDDIOCTRL           0x060
#define REG_DCFUNCV             0x070
#define REG_MISC                0x080
#define REG_DCLIMITS            0x090
#define REG_LOOPCTRL            0x0A0
#define REG_STS                 0x0B0
#define REG_SPEED               0x0C0
#define REG_BATTMONITOR         0x0D0
#define REG_RESET               0x0E0
#define REG_DEBUG               0x0F0
#define REG_SPECIAL             0x100
#define REG_VERSION             0x110

#define REG_SPACING             0x10
#define REG_SET                 0x4
#define REG_CLR                 0x8
#define REG_TOG                 0xC

/* Number of 16-byte register slots we emulate (0x000..0x110 inclusive) */
#define NUM_SLOTS               18

/* CTRL bits */
#define CTRL_CLKGATE                (1U << 30)
#define CTRL_POLARITY_LINREG_OK     (1U << 18)
#define CTRL_POLARITY_VBUSVALID     (1U << 5)
#define CTRL_POLARITY_VDD5V_GT_VDDIO (1U << 2)
#define CTRL_VBUSVALID_IRQ           (1U << 4)
#define CTRL_ENIRQ_VBUSVALID         (1U << 3)
#define CTRL_VDD5V_GT_VDDIO_IRQ      (1U << 1)
#define CTRL_ENIRQ_VDD5V_GT_VDDIO    (1U << 0)
#define CTRL_VBUS_PENDING (CTRL_VBUSVALID_IRQ | CTRL_VDD5V_GT_VDDIO_IRQ)
#define STS_VBUSVALID               (1U << 1)
#define STS_VDD5V_GT_VDDIO          (1U << 4)

/* REG_RESET write-unlock protocol */
#define RESET_UNLOCK_MASK       0xFFFF0000U
#define RESET_UNLOCK_VALUE      0x3E770000U
#define RESET_WRITABLE_MASK     0x00000003U

/* Register reset values per Reference Chapter 29 */
#define CTRL_RESET              (CTRL_CLKGATE | CTRL_POLARITY_LINREG_OK | \
                                 CTRL_POLARITY_VBUSVALID | \
                                 CTRL_POLARITY_VDD5V_GT_VDDIO)
#define V5CTRL_RESET            (1U << 8)
#define CHARGE_RESET            (1U << 16)
#define VDDDCTRL_RESET          0x00310710U
#define VDDACTRL_RESET          0x0000170AU
#define VDDIOCTRL_RESET         0x0000170CU
#define DCLIMITS_RESET          0x00040C5FU
#define LOOPCTRL_RESET          0x00000021U
#define BATTMONITOR_RESET       (1U << 5)
#define STS_RESET               (1U << 31)
#define SPEED_RESET             0x00000000U
#define VERSION_VALUE           0x02000000U

#define TYPE_STMP3770_POWER "stmp3770-power"

struct STMP3770PowerState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;

    uint32_t regs[NUM_SLOTS];
    bool vbus_present;
    qemu_irq irq;
    uint32_t previous_vbus_status;
};

static inline int slot_from_offset(hwaddr offset)
{
    return (int)(offset / REG_SPACING);
}

void stmp3770_power_battery_update(void *opaque, uint32_t scaled_value)
{
    STMP3770PowerState *s = opaque;
    uint32_t *monitor = &s->regs[slot_from_offset(REG_BATTMONITOR)];

    *monitor = (*monitor & ~0x03FF0000U) | ((scaled_value & 0x3FF) << 16);
}

static void stmp3770_power_refresh_vbus(STMP3770PowerState *s)
{
    uint32_t *sts = &s->regs[slot_from_offset(REG_STS)];
    uint32_t v5 = s->regs[slot_from_offset(REG_5VCTRL)];
    uint32_t locks = s->regs[slot_from_offset(REG_DEBUG)];
    bool comparators = (v5 & (1U << 1)) != 0;
    uint32_t analog = comparators ? (s->vbus_present ? 0xE : 1) : 0;
    static const unsigned lock_bit[4] = {0, 3, 1, 2};
    uint32_t low = analog;

    /* Functional fixed 0 V / valid 5 V input. Comparator thresholds and
     * supply ramps are not analog-simulated. MODE (battery type) is untouched. */
    *sts = (*sts & ~((0xFU << 14) | (1U << 4))) |
           (analog << 14) | (s->vbus_present ? (1U << 4) : 0);
    if (v5 & (1U << 4)) {
        low = (low & ~2U) | (s->vbus_present ? 2U : 0);
    }
    /* Low OTG states are software-writable when their DEBUG PIOLOCK is set;
     * their high STATUS counterparts remain comparator outputs. */
    for (unsigned bit = 0; bit < 4; bit++) {
        if (!(locks & (1U << lock_bit[bit]))) {
            *sts = (*sts & ~(1U << bit)) | (low & (1U << bit));
        }
    }
}

/* STMP3770 DS v1.04, Table 1103: insertion/removal polarities and sticky
 * VBUSVALID/VDD5V interrupt flags. Both sources feed ICOLL source 3. The
 * caller supplies an external voltage level, never a guest software state. */
static void stmp3770_power_sample_vbus(STMP3770PowerState *s)
{
    uint32_t *ctrl = &s->regs[slot_from_offset(REG_CTRL)];
    uint32_t now, changed;

    stmp3770_power_refresh_vbus(s);
    now = s->regs[slot_from_offset(REG_STS)];
    changed = now ^ s->previous_vbus_status;
    if ((changed & STS_VBUSVALID) &&
        (!!(now & STS_VBUSVALID) == !!(*ctrl & CTRL_POLARITY_VBUSVALID))) {
        *ctrl |= CTRL_VBUSVALID_IRQ;
    }
    if ((changed & STS_VDD5V_GT_VDDIO) &&
        (!!(now & STS_VDD5V_GT_VDDIO) ==
         !!(*ctrl & CTRL_POLARITY_VDD5V_GT_VDDIO))) {
        *ctrl |= CTRL_VDD5V_GT_VDDIO_IRQ;
    }
    s->previous_vbus_status = now;
    qemu_set_irq(s->irq, !(*ctrl & CTRL_CLKGATE) &&
                 (((*ctrl & CTRL_VBUSVALID_IRQ) &&
                   (*ctrl & CTRL_ENIRQ_VBUSVALID)) ||
                  ((*ctrl & CTRL_VDD5V_GT_VDDIO_IRQ) &&
                   (*ctrl & CTRL_ENIRQ_VDD5V_GT_VDDIO))));
}

static void stmp3770_power_vbus_input(void *opaque, int line, int level)
{
    STMP3770PowerState *s = STMP3770_POWER(opaque);

    s->vbus_present = level != 0;
    stmp3770_power_sample_vbus(s);
}

static uint64_t stmp3770_power_read(void *opaque, hwaddr offset, unsigned size)
{
    STMP3770PowerState *s = STMP3770_POWER(opaque);
    int slot;

    if (offset >= NUM_SLOTS * REG_SPACING) {
        qemu_log_mask(LOG_GUEST_ERROR,
                     "%s: bad offset 0x%" HWADDR_PRIx "\n", __func__, offset);
        return 0;
    }

    /* SET/CLR/TOG variants read as the base register */
    slot = slot_from_offset(offset & ~0xFULL);

    switch (offset & ~0xFULL) {
    case REG_STS:
        stmp3770_power_sample_vbus(s);
        return s->regs[slot];

    case REG_VERSION:
        return VERSION_VALUE;

    default:
        return s->regs[slot];
    }
}

static void stmp3770_power_write(void *opaque, hwaddr offset,
                                  uint64_t value, unsigned size)
{
    STMP3770PowerState *s = STMP3770_POWER(opaque);
    int slot;
    uint32_t val = value;
    uint32_t *target;
    uint32_t old_pending;
    bool is_set = (offset & 0xF) == REG_SET;
    bool is_clr = (offset & 0xF) == REG_CLR;
    bool is_tog = (offset & 0xF) == REG_TOG;

    if (offset >= NUM_SLOTS * REG_SPACING) {
        qemu_log_mask(LOG_GUEST_ERROR,
                     "%s: bad offset 0x%" HWADDR_PRIx "\n", __func__, offset);
        return;
    }

    slot = slot_from_offset(offset & ~0xFULL);
    target = &s->regs[slot];
    old_pending = *target & CTRL_VBUS_PENDING;

    switch (offset & ~0xFULL) {
    case REG_VERSION:
        /* Read-only */
        return;

    case REG_STS:
        /* Allow guest to clear sticky status bits */
        if (is_clr) {
            *target &= ~val;
        } else if (is_set) {
            *target |= val;
        } else if (is_tog) {
            *target ^= val;
        } else {
            *target = val;
        }
        stmp3770_power_sample_vbus(s);
        return;

    case REG_RESET:
        if (!is_set && !is_clr && !is_tog) {
            if ((val & RESET_UNLOCK_MASK) == RESET_UNLOCK_VALUE) {
                *target = val & RESET_WRITABLE_MASK;
            }
        } else if ((val & RESET_UNLOCK_MASK) == RESET_UNLOCK_VALUE) {
            uint32_t bits = val & RESET_WRITABLE_MASK;
            if (is_set) {
                *target |= bits;
            } else if (is_clr) {
                *target &= ~bits;
            }
        }
        return;

    default:
        break;
    }

    if (is_set) {
        *target |= val;
    } else if (is_clr) {
        *target &= ~val;
    } else if (is_tog) {
        *target ^= val;
    } else {
        *target = val;
    }
    if ((offset & ~0xFULL) == REG_CTRL && !is_clr) {
        /* These sticky IRQ flags are acknowledged at the SCT CLR alias. */
        *target |= old_pending;
    }
    if ((offset & ~0xFULL) == REG_CTRL ||
        (offset & ~0xFULL) == REG_5VCTRL ||
        (offset & ~0xFULL) == REG_DEBUG) {
        stmp3770_power_sample_vbus(s);
    }
}

static const MemoryRegionOps stmp3770_power_ops = {
    .read = stmp3770_power_read,
    .write = stmp3770_power_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

static void stmp3770_power_reset(DeviceState *dev)
{
    STMP3770PowerState *s = STMP3770_POWER(dev);

    memset(s->regs, 0, sizeof(s->regs));

    s->regs[slot_from_offset(REG_CTRL)] = CTRL_RESET;
    s->regs[slot_from_offset(REG_5VCTRL)] = V5CTRL_RESET;
    s->regs[slot_from_offset(REG_CHARGE)] = CHARGE_RESET;
    s->regs[slot_from_offset(REG_VDDDCTRL)] = VDDDCTRL_RESET;
    s->regs[slot_from_offset(REG_VDDACTRL)] = VDDACTRL_RESET;
    s->regs[slot_from_offset(REG_VDDIOCTRL)] = VDDIOCTRL_RESET;
    s->regs[slot_from_offset(REG_DCLIMITS)] = DCLIMITS_RESET;
    s->regs[slot_from_offset(REG_LOOPCTRL)] = LOOPCTRL_RESET;
    s->regs[slot_from_offset(REG_STS)] = STS_RESET;
    s->regs[slot_from_offset(REG_SPEED)] = SPEED_RESET;
    s->regs[slot_from_offset(REG_BATTMONITOR)] = BATTMONITOR_RESET;
    stmp3770_power_refresh_vbus(s);
    s->previous_vbus_status = s->regs[slot_from_offset(REG_STS)];
    qemu_set_irq(s->irq, 0);
}

static void stmp3770_power_init(Object *obj)
{
    STMP3770PowerState *s = STMP3770_POWER(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &stmp3770_power_ops, s,
                          TYPE_STMP3770_POWER, 0x200);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    qdev_init_gpio_in_named(DEVICE(obj), stmp3770_power_vbus_input,
                           "vbus-present", 1);
}

static const VMStateDescription vmstate_stmp3770_power = {
    .name = TYPE_STMP3770_POWER,
    .version_id = 2,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, STMP3770PowerState, NUM_SLOTS),
        VMSTATE_BOOL_V(vbus_present, STMP3770PowerState, 2),
        VMSTATE_UINT32_V(previous_vbus_status, STMP3770PowerState, 2),
        VMSTATE_END_OF_LIST()
    }
};

static const Property power_properties[] = {
    DEFINE_PROP_BOOL("vbus-present", STMP3770PowerState, vbus_present, false),
};

static void stmp3770_power_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_props(dc, power_properties);
    device_class_set_legacy_reset(dc, stmp3770_power_reset);
    dc->vmsd = &vmstate_stmp3770_power;
}

static const TypeInfo stmp3770_power_info = {
    .name          = TYPE_STMP3770_POWER,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(STMP3770PowerState),
    .instance_init = stmp3770_power_init,
    .class_init    = stmp3770_power_class_init,
};

static void stmp3770_power_register_types(void)
{
    type_register_static(&stmp3770_power_info);
}

type_init(stmp3770_power_register_types)
