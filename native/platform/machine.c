/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"
#include "../arm/internal.h"
#include "device_types.h"
#include "device_debug.h"
#include "soc_map.h"
#include "aspem/machine.h"
#include "aspem/arm_debug.h"
#include "hw/arm/stmp3770_uartapp.h"
#include "hw/arm/stmp3770_uartdbg.h"
#include "hw/audio/stmp3770_audio.h"
#include "hw/audio/stmp3770_spdif.h"
#include "hw/block/stmp3770_gpmi.h"
#include "hw/display/stmp3770_lcdif.h"
#include "hw/dma/stmp3770_dma.h"
#include "hw/gpio/stmp3770_pinctrl.h"
#include "hw/i2c/stmp3770_i2c.h"
#include "hw/intc/stmp3770_icoll.h"
#include "hw/misc/stmp3770_clkctrl.h"
#include "hw/misc/stmp3770_dcp.h"
#include "hw/misc/stmp3770_digctl.h"
#include "hw/misc/stmp3770_dri.h"
#include "hw/misc/stmp3770_lradc.h"
#include "hw/misc/stmp3770_ocotp.h"
#include "hw/misc/stmp3770_power.h"
#include "hw/rtc/stmp3770_rtc.h"
#include "hw/ssi/stmp3770_ssp.h"
#include "hw/timer/stmp3770_pwm.h"
#include "hw/timer/stmp3770_timer.h"
#include "hw/usb/stmp3770_usb.h"
#include "hw/usb/stmp3770_usbphy.h"
#define PTE_FIXED 0x80000012u
#define PTE_MASK 0x00000de4u
/* HP39gII external USB role-select pad (bank 1, pin 28). A normal
 * upstream PC connection and an unplugged B connector both leave it high. */
#define HP39GII_USB_ID_PIN 60U
static DeviceState* device_at(const NativeMachine* m, uint32_t base) {
    for (unsigned i = 0; i < m->device_count; i++)
        if (m->devices[i]->base == base)
            return m->devices[i];
    return NULL;
}
static DeviceState* device_region(NativeMachine* m, uint32_t a, unsigned w) {
    for (unsigned i = 0; i < m->device_count; i++) {
        DeviceState* d = m->devices[i];
        if (d->region && a >= d->base && (uint64_t)a - d->base + w <= d->region->size)
            return d;
    }
    return NULL;
}
static bool width_ok(unsigned w) {
    return w == 1 || w == 2 || w == 4;
}
static bool mmio_width(const MemoryRegionOps* ops, unsigned w, uint32_t offset) {
    unsigned min = ops->valid.min_access_size, max = ops->valid.max_access_size;
    return (!min || w >= min) && (!max || w <= max) &&
           (ops->valid.unaligned || !(offset & (w - 1)));
}
static bool dflpt_index(const NativeMachine* m, uint32_t a, unsigned* index) {
    for (unsigned i = 0; i < 8; i++)
        if (stmp3770_digctl_get_mpte_loc(STMP3770_DIGCTL(m->digctl), i) == a / 4) {
            *index = i;
            return true;
        }
    return false;
}
static uint32_t read_bytes(const uint8_t* p, unsigned w) {
    uint32_t v = 0;
    for (unsigned i = 0; i < w; i++)
        v |= (uint32_t)p[i] << (8 * i);
    return v;
}
static void write_bytes(uint8_t* p, unsigned w, uint32_t v) {
    for (unsigned i = 0; i < w; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
bool native_bus_read(void* opaque, uint32_t a, unsigned w, uint32_t* value) {
    NativeMachine* m = opaque;
    if (!width_ok(w) || !value || (uint64_t)a + w > UINT64_C(0x100000000))
        return false;
    if (a < STMP3770_SRAM_MIRROR_SIZE && (uint64_t)a + w <= STMP3770_SRAM_MIRROR_SIZE) {
        *value = 0;
        for (unsigned i = 0; i < w; i++)
            *value |= (uint32_t)m->sram[(a + i) & (sizeof(m->sram) - 1)] << (8 * i);
        return true;
    }
    if (a >= STMP3770_ROM_ADDR) {
        if (!m->rom_size) {
            if (!m->unbacked_rom_reads)
                m->first_unbacked_rom_address = a;
            if (m->unbacked_rom_reads != UINT64_MAX)
                ++m->unbacked_rom_reads;
        }
        *value = read_bytes(m->rom + (a - STMP3770_ROM_ADDR), w);
        return true;
    }
    if (a >= STMP3770_DRAM_ADDR && (uint64_t)a - STMP3770_DRAM_ADDR + w <= m->dram_size) {
        *value = read_bytes(m->dram + (a - STMP3770_DRAM_ADDR), w);
        return true;
    }
    if (a >= STMP3770_DFLPT_ADDR && a < STMP3770_DFLPT_ADDR + STMP3770_DFLPT_SIZE) {
        if (w != 4 || (a & 3))
            return false;
        unsigned off = a - STMP3770_DFLPT_ADDR, i;
        *value =
            off == 0x2000 ? m->dflpt_pte_2048 : (dflpt_index(m, off, &i) ? m->dflpt_mpte[i] : 0);
        return true;
    }
    DeviceState* d = device_region(m, a, w);
    if (!d) {
        ++m->unknown_mmio;
        return false;
    }
    const MemoryRegionOps* ops = d->region->ops;
    uint32_t off = a - d->base;
    uint64_t v = 0;
    if (!mmio_width(ops, w, off))
        return false;
    if (ops->read_with_attrs) {
        if (ops->read_with_attrs(d->region->opaque, off, &v, w, 0) != MEMTX_OK)
            return false;
    } else if (ops->read)
        v = ops->read(d->region->opaque, off, w);
    else
        return false;
    *value = (uint32_t)v;
    if (w < 4)
        *value &= (UINT32_C(1) << (8 * w)) - 1;
    return true;
}
bool native_bus_write(void* opaque, uint32_t a, unsigned w, uint32_t value) {
    NativeMachine* m = opaque;
    if (!width_ok(w) || (uint64_t)a + w > UINT64_C(0x100000000))
        return false;
    if (a < STMP3770_SRAM_MIRROR_SIZE && (uint64_t)a + w <= STMP3770_SRAM_MIRROR_SIZE) {
        for (unsigned i = 0; i < w; i++)
            m->sram[(a + i) & (sizeof(m->sram) - 1)] = (uint8_t)(value >> (8 * i));
        return true;
    }
    if (a >= STMP3770_ROM_ADDR)
        return false;
    if (a >= STMP3770_DRAM_ADDR && (uint64_t)a - STMP3770_DRAM_ADDR + w <= m->dram_size) {
        write_bytes(m->dram + (a - STMP3770_DRAM_ADDR), w, value);
        return true;
    }
    if (a >= STMP3770_DFLPT_ADDR && a < STMP3770_DFLPT_ADDR + STMP3770_DFLPT_SIZE) {
        if (w != 4 || (a & 3))
            return false;
        unsigned off = a - STMP3770_DFLPT_ADDR, i;
        if (off == 0x2000)
            m->dflpt_pte_2048 = PTE_FIXED | (value & PTE_MASK);
        else if (dflpt_index(m, off, &i))
            m->dflpt_mpte[i] = value;
        else
            return false;
        return true;
    }
    DeviceState* d = device_region(m, a, w);
    if (!d) {
        ++m->unknown_mmio;
        return false;
    }
    const MemoryRegionOps* ops = d->region->ops;
    uint32_t off = a - d->base;
    if (!mmio_width(ops, w, off))
        return false;
    if (ops->write_with_attrs)
        return ops->write_with_attrs(d->region->opaque, off, value, w, 0) == MEMTX_OK;
    if (!ops->write)
        return false;
    ops->write(d->region->opaque, off, value, w);
    return true;
}
static void cpu_line(void* opaque, int n, int level) {
    NativeMachine* m = opaque;
    if (n == 0)
        m->irq = !!level;
    else if (n == 1)
        m->fiq = !!level;
    else if (n == 2) {
        m->clock_permitted = !!level;
        return;
    } else {
        m->icoll_busy = !!level;
        qemu_set_irq(native_input(m->clkctrl, NULL, 0), level);
        if (level)
            aspem_arm_wake(m->cpu);
        return;
    }
    aspem_arm_set_irq(m->cpu, m->irq, m->fiq);
}
static void dma_or(void* opaque, int n, int level) {
    NativeMachine* m = opaque;
    m->or_levels[n] = !!level;
    bool pending = false;
    for (unsigned i = 0; i < 4; i++)
        pending |= m->or_levels[i];
    qemu_set_irq(m->or_output, pending);
}
static void reset_dflpt(NativeMachine* m) {
    memset(m->dflpt_mpte, 0, sizeof(m->dflpt_mpte));
    m->dflpt_pte_2048 = PTE_FIXED | (3u << 10);
}
static void digital_reset(void* opaque) {
    NativeMachine* m = opaque;
    for (unsigned i = 0; i < m->device_count; i++) {
        DeviceState* d = m->devices[i];
        if (d == m->power || d == m->rtc)
            continue;
        if (d == m->digctl)
            stmp3770_digctl_dig_reset(STMP3770_DIGCTL(d));
        else if (d == m->gpmi)
            stmp3770_gpmi_dig_reset(STMP3770_GPMI(d));
        else
            native_reset_device(d);
    }
    reset_dflpt(m);
}
static void reset_machine(NativeMachine* m) {
    m->powered_off = false;
    m->power_off_pending = false;
    m->power_on_pending = false;
    timer_del(m->vbus_wake_timer);
    m->irq = m->fiq = false;
    m->clock_permitted = true;
    m->icoll_busy = false;
    m->reset_pending = false;
    memset(m->or_levels, 0, sizeof(m->or_levels));
    aspem_arm_reset(m->cpu, m->boot_entry, m->boot_thumb, m->boot_high);
    for (unsigned i = 0; i < m->device_count; i++)
        native_reset_device(m->devices[i]);
    reset_dflpt(m);
    /* Functional reset side effects depend on the boot origin, not whether
     * the caller supplied ROM backing for subsequent guest accesses. */
    if (!m->boot_from_rom) {
        native_bus_write(m, STMP3770_RTC_ADDR + 8, 4, 0xc0000000);
        native_bus_write(m, STMP3770_PINCTRL_ADDR + 8, 4, 0xc0000000);
        native_bus_write(m, STMP3770_POWER_ADDR + 8, 4, 0x40000000);
        native_bus_write(m, STMP3770_OCOTP_ADDR + 4, 4, 0x1000);
        native_bus_write(m, STMP3770_OCOTP_ADDR + 8, 4, 0x1000);
        STMP3770UARTDebugState* uart = STMP3770_UARTDBG(device_at(m, STMP3770_DBGUART_ADDR));
        uart->ibrd = 13;
        uart->fbrd = 1;
        uart->lcr = 0x70;
        uart->cr = 0x301;
    }
    native_refresh_deadline(m);
}
static void vbus_poweron(void* opaque) {
    NativeMachine* m = opaque;
    if (m->usb_connected)
        native_request_poweron();
}
static void schedule_vbus_wake(NativeMachine* m) {
    /* Functional VDD5V valid qualification (STMP3770 RM 29.4.1).
     * Removal before 100 ms cancels the event. Regulator ramp is abstracted. */
    timer_del(m->vbus_wake_timer);
    if (m->powered_off && m->usb_connected && m->now <= INT64_MAX - 100000000)
        timer_mod(m->vbus_wake_timer, (int64_t)m->now + 100000000);
}
static void connect(NativeMachine* m, DeviceState* d, unsigned out, unsigned irq) {
    native_connect(d, out, native_input(m->icoll, NULL, irq));
}
static void gpmi_rate(void* opaque, uint32_t rate) {
    stmp3770_gpmi_set_gpmi_rate(STMP3770_GPMI(opaque), rate);
}
static void ssp_rate(void* opaque, uint32_t rate) {
    stmp3770_ssp_set_clk_rate(STMP3770_SSP(opaque), rate);
}
static void ssp_hclk(void* opaque, uint32_t rate) {
    NativeMachine* m = opaque;
    stmp3770_ssp_set_hclk_rate(STMP3770_SSP(device_at(m, STMP3770_SSP1_ADDR)), rate);
    stmp3770_ssp_set_hclk_rate(STMP3770_SSP(device_at(m, STMP3770_SSP2_ADDR)), rate);
}
static bool wire_machine(NativeMachine* m, const AspemMachineConfig* config) {
#define ADD(var, type, addr)                                                                       \
    DeviceState* var =                                                                             \
        native_device_create(m, &native_type_stmp3770_##type, STMP3770_##addr##_ADDR);             \
    if (!var)                                                                                      \
    return false
    ADD(icoll, icoll, ICOLL);
    ADD(clk, clkctrl, CLKCTRL);
    ADD(power, power, POWER);
    ADD(dcp, dcp, DCP);
    ADD(dig, digctl, DIGCTL);
    ADD(pin, pinctrl, PINCTRL);
    ADD(timer, timer, TIMERS);
    ADD(otp, ocotp, OCOTP);
    ADD(rtc, rtc, RTC);
    ADD(apbh, apbh_dma, APBH);
    ADD(apbx, apbx_dma, APBX);
    ADD(gpmi, gpmi, GPMI);
    ADD(bch, bch, BCH);
    ADD(i2c, i2c, I2C);
    ADD(lcd, lcdif, LCDIF);
    ADD(dac, audio_dac, AUDIODAC);
    ADD(adc, audio_adc, AUDIOADC);
    ADD(spdif, spdif, SPDIF);
    ADD(dri, dri, DRI);
    ADD(pwm, pwm, PWM);
    ADD(lradc, lradc, LRADC);
    ADD(phy, usbphy, USBPHY);
    ADD(usb, usb, USB);
    ADD(ssp1, ssp, SSP1);
    ADD(ssp2, ssp, SSP2);
    ADD(dbg, uartdbg, DBGUART);
    ADD(app, uartapp, APPUART);
#undef ADD
    m->icoll = icoll;
    m->clkctrl = clk;
    m->power = power;
    m->digctl = dig;
    m->pinctrl = pin;
    STMP3770_UARTDBG(dbg)->chr.capture = &m->serial[0];
    STMP3770_UARTAPP(app)->chr.capture = &m->serial[1];
    m->gpmi = gpmi;
    m->rtc = rtc;
    m->lcdif = lcd;
    m->usbphy = phy;
    STMP3770_USB(usb)->phy = STMP3770_USBPHY(phy);
    STMP3770_USB(usb)->power = STMP3770_POWER(power);
    stmp3770_digctl_set_usb_gate_callback(STMP3770_DIGCTL(dig), stmp3770_usb_set_clock_gate, usb);
    stmp3770_clkctrl_set_usb_clock_callback(STMP3770_CLKCTRL(clk), stmp3770_usb_set_pll_gate, usb);
    stmp3770_usbphy_set_clock_callback(STMP3770_USBPHY(phy), stmp3770_usb_set_phy_gate, usb);
    STMP3770GPMIState* nand = STMP3770_GPMI(gpmi);
    nand->nand_profile = m->nand_profile;
    nand->physical_ecc4 = m->physical_ecc4;
    if (config->chip_id)
        native_digctl_chip_id(STMP3770_DIGCTL(dig), config->chip_id);
    if (config->nand_size)
        nand->blk = &m->nand;
    for (unsigned i = 0; i < m->device_count; i++)
        if (!native_device_realize(m->devices[i]))
            return false;
    for (int i = 0; i < 4; i++)
        m->cpu_inputs[i] = (struct NativeIrq){cpu_line, m, i, 0};
    native_connect(icoll, 0, &m->cpu_inputs[0]);
    native_connect(icoll, 1, &m->cpu_inputs[1]);
    native_connect(icoll, 2, &m->cpu_inputs[3]);
    native_connect(clk, 0, &m->cpu_inputs[2]);
    STMP3770CLKCTRLState* c = STMP3770_CLKCTRL(clk);
    stmp3770_clkctrl_set_dig_reset_callback(c, digital_reset, m);
    stmp3770_clkctrl_set_hclk_rate_callback(c, stmp3770_icoll_set_hclk_rate, icoll);
    stmp3770_clkctrl_set_hclk_rate_callback(c, stmp3770_digctl_set_hclk_rate, dig);
    stmp3770_clkctrl_set_hclk_rate_callback(c, stmp3770_bch_set_hclk_rate, bch);
    stmp3770_clkctrl_set_hclk_rate_callback(c, ssp_hclk, m);
    stmp3770_clkctrl_set_gpmi_rate_callback(c, gpmi_rate, gpmi);
    stmp3770_clkctrl_set_ssp_rate_callback(c, ssp_rate, ssp1);
    stmp3770_clkctrl_set_ssp_rate_callback(c, ssp_rate, ssp2);
    connect(m, power, 0, 3);
    connect(m, dcp, 0, 53);
    connect(m, dcp, 1, 54);
    connect(m, dig, 0, 47);
    for (unsigned i = 0; i < 3; i++)
        connect(m, pin, i, 16 + i);
    for (unsigned i = 0; i < 4; i++)
        connect(m, timer, i, 28 + i);
    connect(m, rtc, 0, 22);
    connect(m, rtc, 1, 48);
    connect(m, apbh, 0, 45);
    connect(m, apbh, 1, 14);
    connect(m, apbh, 2, 20);
    m->or_output = native_input(icoll, NULL, 13);
    for (int i = 0; i < 4; i++) {
        m->or_inputs[i] = (struct NativeIrq){dma_or, m, i, 0};
        native_connect(apbh, 4 + i, &m->or_inputs[i]);
    }
    const unsigned apbx_irq[] = {7, 5, 9, 26, 19, 49, 25, 23};
    for (unsigned i = 0; i < ARRAY_SIZE(apbx_irq); i++)
        connect(m, apbx, i, apbx_irq[i]);
    connect(m, gpmi, 0, 51);
    connect(m, bch, 0, 21);
    connect(m, i2c, 0, 27);
    connect(m, lcd, 0, 46);
    connect(m, dac, 0, 6);
    connect(m, adc, 0, 8);
    connect(m, spdif, 0, 10);
    connect(m, dri, 0, 50);
    connect(m, lradc, 0, 36);
    for (unsigned i = 0; i < 8; i++)
        connect(m, lradc, i + 1, 37 + i);
    connect(m, phy, 0, 12);
    connect(m, usb, 0, 11);
    connect(m, ssp1, 0, 14);
    connect(m, ssp1, 1, 15);
    connect(m, ssp2, 0, 20);
    connect(m, ssp2, 1, 2);
    connect(m, dbg, 0, 0);
    connect(m, app, 0, 24);
    STMP3770DMAState* ahb = STMP3770_DMA(apbh);
    STMP3770DMAState* apb = STMP3770_DMA(apbx);
    stmp3770_dcp_set_ocotp(STMP3770_DCP(dcp), STMP3770_OCOTP(otp));
    stmp3770_gpmi_set_dma(nand, ahb, 4);
    stmp3770_gpmi_set_bch(nand, STMP3770_BCH(bch));
    stmp3770_i2c_set_dma(STMP3770_I2C(i2c), apb, 3);
    stmp3770_lcdif_set_dma(STMP3770_LCDIF(lcd), ahb, 0);
    stmp3770_lcdif_set_pinctrl(STMP3770_LCDIF(lcd), STMP3770_PINCTRL(pin));
    stmp3770_audio_dac_set_dma(STMP3770_AUDIO_DAC(dac), apb, 1);
    stmp3770_audio_adc_set_dma(STMP3770_AUDIO_ADC(adc), apb, 0);
    stmp3770_spdif_set_dma(STMP3770_SPDIF(spdif), apb, 2);
    stmp3770_dri_set_dma(STMP3770_DRI(dri), apb, 5);
    stmp3770_pwm_set_pinctrl(STMP3770_PWM(pwm), STMP3770_PINCTRL(pin));
    stmp3770_pwm_set_timer(STMP3770_PWM(pwm), STMP3770_TIMER(timer));
    stmp3770_clkctrl_set_pwm_gate_callback(c, stmp3770_pwm_set_xtal_gate, pwm);
    stmp3770_clkctrl_set_timrot_gate_callback(c, stmp3770_timer_set_xtal_gate, timer);
    stmp3770_clkctrl_set_xbus_div_callback(c, stmp3770_timer_set_xbus_div, timer);
    stmp3770_clkctrl_set_digctl_gate_callback(c, stmp3770_digctl_set_1m_gate, dig);
    stmp3770_lradc_set_pwm(STMP3770_LRADC(lradc), STMP3770_PWM(pwm));
    stmp3770_lradc_set_battery_sink(STMP3770_LRADC(lradc), stmp3770_power_battery_update, power);
    stmp3770_ssp_set_dma(STMP3770_SSP(ssp1), ahb, 1);
    stmp3770_ssp_set_dma(STMP3770_SSP(ssp2), ahb, 2);
    stmp3770_uartapp_set_dma(STMP3770_UARTAPP(app), apb, 7, 6);
    STMP3770RTCState* clock = STMP3770_RTC(m->rtc);
    clock->tick->timer->always_on = true;
    clock->seconds_tick->timer->always_on = true;
    clock->copy_timer->always_on = true;
    m->vbus_wake_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, vbus_poweron, m);
    m->vbus_wake_timer->always_on = true;
    reset_machine(m);
    qemu_set_irq(native_input(pin, "pin", HP39GII_USB_ID_PIN), 1);
    return true;
}
static AspemMachine* create_machine(const AspemMachineConfig* config, bool physical_ecc4) {
    const AspemMachineConfig def = {0};
    if (!config)
        config = &def;
    if (config->dram_bytes > 128 * MiB || config->nand_size > 256 * MiB ||
        (config->nand_size && !config->nand_image))
        return NULL;
    if (physical_ecc4 && config->nand_size != (size_t)65536 * 2112)
        return NULL;
    const char* profile = config->nand_profile;
    if (profile && strcmp(profile, "legacy") && strcmp(profile, "k9f1g08u0d-cs0") &&
        strcmp(profile, "h27u1g8f2b-cs0"))
        return NULL;
    NativeMachine* m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    m->physical_ecc4 = physical_ecc4;
    m->next_deadline = UINT64_MAX;
    m->boot_entry = STMP3770_ROM_ADDR;
    m->boot_high = true;
    memset(m->rom, 0, sizeof(m->rom));
    if (profile) {
        m->nand_profile = native_alloc(strlen(profile) + 1);
        memcpy(m->nand_profile, profile, strlen(profile) + 1);
    }
    m->dram_size = config->dram_bytes;
    if (m->dram_size)
        m->dram = native_calloc_bytes(m->dram_size);
    if (config->nand_size) {
        m->nand.data = native_alloc(config->nand_size);
        memcpy(m->nand.data, config->nand_image, config->nand_size);
        m->nand.length = m->nand.capacity = config->nand_size;
    }
    m->cpu = aspem_arm_create((AspemArmBus){m, native_bus_read, native_bus_write});
    if (!m->cpu) {
        aspem_machine_destroy(m);
        return NULL;
    }
    native_enter(m);
    bool ok = wire_machine(m, config);
    native_leave(m);
    if (!ok) {
        aspem_machine_destroy(m);
        return NULL;
    }
    return m;
}
AspemMachine* aspem_machine_create(const AspemMachineConfig* config) {
    return create_machine(config, false);
}
AspemMachine* aspem_machine_create_ecc4(const AspemMachineConfig* config) {
    return create_machine(config, true);
}
void aspem_machine_destroy(AspemMachine* m) {
    if (!m)
        return;
    native_enter(m);
    while (m->device_count)
        native_device_destroy(m->devices[--m->device_count]);
    while (m->ptimers)
        ptimer_free(m->ptimers);
    while (m->timers)
        timer_free(m->timers);
    native_leave(m);
    aspem_arm_destroy(m->cpu);
    free(m->dram);
    free(m->nand.data);
    free(m->nand_profile);
    free(m);
}
bool aspem_machine_load_sram(AspemMachine* m, const uint8_t* data, size_t length, uint32_t entry) {
    if (!m || !data || !length || length > sizeof(m->sram) || (entry & ~1u) >= length)
        return false;
    memset(m->sram, 0, sizeof(m->sram));
    memcpy(m->sram, data, length);
    m->boot_entry = entry & ~1u;
    m->boot_thumb = entry & 1u;
    m->boot_high = false;
    m->boot_loaded = true;
    m->boot_from_rom = false;
    m->boot_from_nand = false;
    native_enter(m);
    reset_machine(m);
    native_leave(m);
    return true;
}
bool aspem_machine_attach_ocrom(AspemMachine* m, const uint8_t* data, size_t length) {
    if (!m || !data || length != sizeof(m->rom) || m->boot_loaded || m->rom_size)
        return false;
    memcpy(m->rom, data, length);
    m->rom_size = length;
    return true;
}
void aspem_machine_ocrom_status(const AspemMachine* m, AspemOcromStatus* status) {
    if (m && status)
        *status = (AspemOcromStatus){m->unbacked_rom_reads, m->first_unbacked_rom_address,
                                     m->rom_size != 0};
}
bool aspem_machine_load_rom(AspemMachine* m, const uint8_t* data, size_t length) {
    if (!m || !data || length != sizeof(m->rom))
        return false;
    memcpy(m->rom, data, length);
    m->rom_size = length;
    m->boot_entry = STMP3770_ROM_ADDR;
    m->boot_high = true;
    m->boot_thumb = false;
    m->boot_loaded = true;
    m->boot_from_rom = true;
    m->boot_from_nand = false;
    native_enter(m);
    reset_machine(m);
    native_leave(m);
    return true;
}
static void finish_power_off(NativeMachine* m) {
    if (!m->power_off_pending)
        return;
    m->power_off_pending = false;
    m->powered_off = true;
    stmp3770_gpmi_power_off(STMP3770_GPMI(m->gpmi));
    stmp3770_rtc_power_off(STMP3770_RTC(m->rtc));
    m->irq = m->fiq = false;
    schedule_vbus_wake(m);
    native_refresh_deadline(m);
}
/* Same power-cycle path for the ON key and always-on hardware sources. */
static bool wake_from_poweroff(NativeMachine* m) {
    if (m->boot_from_nand)
        return aspem_machine_boot_nand(m, NULL);
    if (m->boot_from_rom) {
        native_enter(m);
        reset_machine(m);
        native_leave(m);
    }
    return true;
}
static bool complete(NativeMachine* m, bool ok) {
    finish_power_off(m);
    if (m->reset_pending)
        reset_machine(m);
    bool success = ok && !m->timer_fault;
    bool wake = m->power_on_pending;
    m->power_on_pending = false;
    native_leave(m);
    return success && (!wake || wake_from_poweroff(m));
}
bool aspem_machine_read(AspemMachine* m, uint32_t a, unsigned w, uint32_t* v) {
    if (!m)
        return false;
    native_enter(m);
    return complete(m, native_bus_read(m, a, w, v));
}
bool aspem_machine_write(AspemMachine* m, uint32_t a, unsigned w, uint32_t v) {
    if (!m)
        return false;
    native_enter(m);
    return complete(m, native_bus_write(m, a, w, v));
}
bool aspem_machine_advance(AspemMachine* m, uint64_t ns) {
    if (!m || ns > INT64_MAX - m->now)
        return false;
    uint64_t target = m->now + ns;
    do {
        native_enter(m);
        native_advance(m, target);
        if (!complete(m, true))
            return false;
    } while (m->now < target);
    return true;
}
bool aspem_machine_next_event(AspemMachine* m) {
    if (!m || m->next_deadline == UINT64_MAX)
        return false;
    native_enter(m);
    native_advance(m, MAX(m->now, m->next_deadline));
    return complete(m, true);
}
typedef struct {
    const AspemWatchpoint* watches;
    size_t count;
    AspemWatchHit* result;
    uint32_t pc;
    bool thumb;
    AspemDataTraceFn data;
    void* opaque;
    uint64_t slot, time_ns;
} WatchObservation;

static void observe_data_transfer(void* opaque, uint32_t va, uint32_t pa, unsigned width,
                                  uint32_t value, bool write) {
    WatchObservation* observer = opaque;
    uint32_t mask = width == 4 ? UINT32_MAX : (1u << (8 * width)) - 1u;
    if (observer->data) {
        AspemDataTraceEntry entry = {
            observer->slot, observer->time_ns, observer->pc, va, pa, value & mask, width,
            write,          observer->thumb};
        observer->data(observer->opaque, &entry);
    }
    if (!observer->result || observer->result->hit)
        return;
    for (size_t i = 0; i < observer->count; ++i) {
        const AspemWatchpoint* watch = &observer->watches[i];
        uint32_t address = watch->physical ? pa : va;
        if (!(watch->access & (write ? 2u : 1u)) || (uint64_t)address + width <= watch->address ||
            (uint64_t)watch->address + watch->length <= address)
            continue;
        *observer->result = (AspemWatchHit){
            .hit = true,
            .write = write,
            .index = (uint32_t)i,
            .pc = observer->pc,
            .virtual_address = va,
            .physical_address = pa,
            .width = width,
            .value = value & mask,
        };
        return;
    }
}

static void observe_instruction_fetch(void* opaque, uint32_t pc, uint32_t physical, unsigned width,
                                      uint32_t opcode, uint32_t cpsr) {
    AspemTraceEntry* entry = opaque;
    entry->pc = pc;
    entry->physical = physical;
    entry->width = width;
    entry->opcode = opcode;
    entry->cpsr = cpsr;
}

bool aspem_machine_run_event_trace(AspemMachine* m, uint64_t steps,
                                   const AspemBreakpoint* breakpoints, size_t count, bool* hit,
                                   const AspemWatchpoint* watches, size_t watch_count,
                                   AspemWatchHit* watch_hit, AspemTraceFn trace,
                                   AspemExceptionTraceFn exception, void* opaque) {
    return aspem_machine_run_observed(m, steps, breakpoints, count, hit, watches, watch_count,
                                      watch_hit, trace, exception, NULL, opaque);
}

bool aspem_machine_run_observed(AspemMachine* m, uint64_t steps, const AspemBreakpoint* breakpoints,
                                size_t count, bool* hit, const AspemWatchpoint* watches,
                                size_t watch_count, AspemWatchHit* watch_hit, AspemTraceFn trace,
                                AspemExceptionTraceFn exception, AspemDataTraceFn data,
                                void* opaque) {
    return aspem_machine_run_frozen(m, steps, breakpoints, count, hit, watches, watch_count,
                                    watch_hit, trace, exception, data, opaque, NULL, 0);
}
static void enforce_values(AspemMachine* m, const AspemFreeze* rules, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const AspemFreeze* f = &rules[i];
        if (!f->width)
            m->cpu->cpu.r[f->address] = f->value;
        else
            native_bus_write(m, f->address, f->width, f->value);
    }
}
bool aspem_machine_run_frozen(AspemMachine* m, uint64_t steps, const AspemBreakpoint* breakpoints,
                              size_t count, bool* hit, const AspemWatchpoint* watches,
                              size_t watch_count, AspemWatchHit* watch_hit, AspemTraceFn trace,
                              AspemExceptionTraceFn exception, AspemDataTraceFn data, void* opaque,
                              const AspemFreeze* rules, size_t n) {
    if (hit)
        *hit = false;
    if (watch_hit)
        *watch_hit = (AspemWatchHit){0};
    if (!m || !m->boot_loaded || steps > 100000000 || count > 128 || watch_count > 128 ||
        (count && (!breakpoints || !hit)) || (watch_count && (!watches || !watch_hit)))
        return false;
    for (size_t i = 0; i < watch_count; ++i) {
        const AspemWatchpoint* watch = &watches[i];
        if (!watch->length || !watch->access || watch->access > 3 ||
            (uint64_t)watch->address + watch->length > UINT64_C(0x100000000))
            return false;
    }
    WatchObservation observer = {.watches = watches,
                                 .count = watch_count,
                                 .result = watch_hit,
                                 .data = data,
                                 .opaque = opaque};
    for (size_t i = 0; i < count; ++i) {
        const AspemBreakpoint* bp = &breakpoints[i];
        if (bp->register_index > 16 || (bp->value & ~bp->mask))
            return false;
    }
    if (n > 128 || (n && !rules))
        return false;
    for (size_t i = 0; i < n; ++i) {
        const AspemFreeze* f = &rules[i];
        if (!f->width) {
            if (f->address >= 15)
                return false;
            continue;
        }
        const uint64_t end = (uint64_t)f->address + f->width;
        if (!width_ok(f->width) || (f->address & (f->width - 1)) ||
            (f->width < 4 && f->value >= (1u << (8 * f->width))) ||
            !(end <= STMP3770_SRAM_MIRROR_SIZE ||
              (f->address >= STMP3770_DRAM_ADDR && end - STMP3770_DRAM_ADDR <= m->dram_size)))
            return false;
    }
    enforce_values(m, rules, n);
    native_enter(m);
    bool ok = true;
    while (steps && !m->timer_fault) {
        if (m->powered_off) {
            if (steps > (INT64_MAX - m->now) / 20) {
                ok = false;
                break;
            }
            uint64_t start = m->now;
            native_advance(m, start + steps * 20);
            uint64_t used = MIN(steps, (m->now - start + 19) / 20);
            m->ticks += used;
            m->gated_slots += used;
            steps -= used;
            if (!m->power_on_pending)
                break;
            if (!complete(m, true))
                return false;
            native_enter(m);
            enforce_values(m, rules, n);
            continue;
        }
        if (count && !aspem_arm_waiting(m->cpu)) {
            AspemArmState state;
            aspem_arm_state(m->cpu, &state);
            for (size_t i = 0; i < count; ++i) {
                const AspemBreakpoint* bp = &breakpoints[i];
                if (state.registers[15] != bp->address)
                    continue;
                uint32_t reg =
                    bp->register_index == 16 ? state.cpsr : state.registers[bp->register_index];
                if ((reg & bp->mask) == bp->value) {
                    *hit = true;
                    break;
                }
            }
            if (*hit)
                break;
        }
        --steps;
        /* STMP3770 RM 1.04, 5.2.4: INTERRUPT_WAIT permits gating only
         * after the ARM executes its CP15 wait-for-interrupt instruction.
         * An enabled ICOLL request wakes the core; losing that request
         * during its ISR must not stop the already-running processor. */
        if (m->icoll_busy && aspem_arm_waiting(m->cpu))
            aspem_arm_wake(m->cpu);
        if (!m->clock_permitted && aspem_arm_waiting(m->cpu)) {
            ++m->gated_slots;
        } else {
            if (watch_count || data) {
                observer.pc = m->cpu->cpu.r[15];
                observer.thumb = (m->cpu->cpu.cpsr & O_T) != 0;
                observer.slot = m->ticks;
                observer.time_ns = m->now;
                m->cpu->observe_data = observe_data_transfer;
                m->cpu->observe_opaque = &observer;
            }
            AspemTraceEntry entry;
            if (trace) {
                entry = (AspemTraceEntry){.slot = m->ticks, .time_ns = m->now};
                m->cpu->observe_fetch = observe_instruction_fetch;
                m->cpu->fetch_opaque = &entry;
            }
            /* A CPU step enters at most one architectural exception. Only
             * observe the committed result, so rolled-back diagnostics never
             * appear as exceptions and no register/MMIO read is introduced. */
            const o_cpu* cpu = &m->cpu->cpu;
            uint64_t exceptions_before = 0;
            AspemExceptionTraceEntry event;
            if (exception) {
                exceptions_before = cpu->exceptions;
                event = (AspemExceptionTraceEntry){
                    .slot = m->ticks, .time_ns = m->now, .pc = cpu->r[15], .cpsr = cpu->cpsr};
            }
            bool step_ok = aspem_arm_step(m->cpu);
            if (trace) {
                m->cpu->observe_fetch = NULL;
                m->cpu->fetch_opaque = NULL;
                if (entry.width) {
                    entry.next_pc = m->cpu->cpu.r[15];
                    entry.step_ok = step_ok;
                    trace(opaque, &entry);
                }
            }
            if (exception && step_ok && cpu->exceptions != exceptions_before) {
                event.vector = cpu->r[15];
                event.vector_offset =
                    event.vector - ((cpu->control & (1u << 13)) ? 0xffff0000u : 0);
                event.link = cpu->r[14];
                event.next_cpsr = cpu->cpsr;
                if (event.vector_offset == 0xc) {
                    event.fault_status = cpu->ifsr;
                    event.fault_address = event.pc;
                } else if (event.vector_offset == 0x10) {
                    event.fault_status = cpu->dfsr;
                    event.fault_address = cpu->far;
                }
                exception(opaque, &event);
            }
            if (watch_count || data) {
                m->cpu->observe_data = NULL;
                m->cpu->observe_opaque = NULL;
            }
            if (!step_ok) {
                ok = false;
                break;
            }
        }
        if (m->now > INT64_MAX - 20) {
            ok = false;
            break;
        }
        finish_power_off(m);
        native_advance(m, m->now + 20);
        ++m->ticks;
        if (m->power_on_pending) {
            if (!complete(m, true))
                return false;
            native_enter(m);
        }
        if (m->reset_pending)
            reset_machine(m);
        if (n)
            enforce_values(m, rules, n);
        if (watch_hit && watch_hit->hit)
            break;
    }
    return complete(m, ok);
}
bool aspem_machine_run_traced(AspemMachine* m, uint64_t steps, const AspemBreakpoint* breakpoints,
                              size_t count, bool* hit, const AspemWatchpoint* watches,
                              size_t watch_count, AspemWatchHit* watch_hit, AspemTraceFn trace,
                              void* opaque) {
    return aspem_machine_run_event_trace(m, steps, breakpoints, count, hit, watches, watch_count,
                                         watch_hit, trace, NULL, opaque);
}
bool aspem_machine_run_debug(AspemMachine* m, uint64_t steps, const AspemBreakpoint* breakpoints,
                             size_t count, bool* hit, const AspemWatchpoint* watches,
                             size_t watch_count, AspemWatchHit* watch_hit) {
    return aspem_machine_run_traced(m, steps, breakpoints, count, hit, watches, watch_count,
                                    watch_hit, NULL, NULL);
}
bool aspem_machine_run_until_breakpoints(AspemMachine* m, uint64_t steps,
                                         const AspemBreakpoint* breakpoints, size_t count,
                                         bool* hit) {
    return aspem_machine_run_debug(m, steps, breakpoints, count, hit, NULL, 0, NULL);
}
bool aspem_machine_run_until(AspemMachine* m, uint64_t steps, const uint32_t* addresses,
                             size_t count, bool* hit) {
    if (count > 128 || (count && (!addresses || !hit))) {
        if (hit)
            *hit = false;
        return false;
    }
    AspemBreakpoint breakpoints[128];
    for (size_t i = 0; i < count; ++i)
        breakpoints[i] = (AspemBreakpoint){.address = addresses[i]};
    return aspem_machine_run_until_breakpoints(m, steps, breakpoints, count, hit);
}
bool aspem_machine_run(AspemMachine* m, uint64_t steps) {
    return aspem_machine_run_until_breakpoints(m, steps, NULL, 0, NULL);
}
bool aspem_machine_peek(const AspemMachine* m, uint32_t address, uint8_t* data, size_t length) {
    if (!m || !data || !length || length > UINT64_C(0x100000000) - address)
        return false;
    uint64_t end = (uint64_t)address + length;
    if (end <= STMP3770_SRAM_MIRROR_SIZE) {
        for (size_t i = 0; i < length; ++i)
            data[i] = m->sram[((size_t)address + i) & (sizeof(m->sram) - 1)];
        return true;
    }
    if (address >= STMP3770_DRAM_ADDR && end - STMP3770_DRAM_ADDR <= m->dram_size) {
        memcpy(data, m->dram + (address - STMP3770_DRAM_ADDR), length);
        return true;
    }
    if (address >= STMP3770_ROM_ADDR && m->rom_size) {
        memcpy(data, m->rom + (address - STMP3770_ROM_ADDR), length);
        return true;
    }
    return false;
}
bool aspem_machine_inspect_cpu(const AspemMachine* m, AspemDebugCpu* state) {
    if (!m || !state)
        return false;
    memset(state, 0, sizeof(*state));
    aspem_arm_state(m->cpu, &state->cpu);
    const uint32_t modes[] = {O_USR, O_FIQ, O_IRQ, O_SVC, O_ABT, O_UND};
    for (unsigned i = 0; i < ASPEM_DEBUG_BANK_COUNT; ++i) {
        o_cpu view = m->cpu->cpu;
        o_set_cpsr(&view, (view.cpsr & ~31u) | modes[i]);
        AspemDebugBank* bank = &state->banks[i];
        bank->mode = modes[i];
        memcpy(bank->r8_r14, &view.r[8], sizeof(bank->r8_r14));
        const uint32_t* spsr = o_spsr(&view);
        bank->has_spsr = spsr != NULL;
        bank->spsr = spsr ? *spsr : 0;
    }
    _Static_assert(O_TLB_ENTRIES == ASPEM_DEBUG_TLB_COUNT, "debug TLB capacity");
    for (unsigned i = 0; i < O_TLB_ENTRIES; ++i) {
        const o_tlb_entry* e = &m->cpu->tlb.entry[i];
        if (e->valid)
            state->tlb[state->tlb_count++] = (AspemDebugTlb){
                i, e->virtual_base, e->physical_base, e->mask, e->ap, e->domain, e->preserved};
    }
    state->lockdown = m->cpu->tlb.lockdown;
    state->next_victim = m->cpu->tlb.next_victim;
    return true;
}
size_t aspem_machine_inspect_devices(const AspemMachine* m, AspemDebugDevice* devices,
                                     size_t capacity) {
    if (!m)
        return 0;
    for (size_t i = 0; devices && i < MIN(capacity, m->device_count); ++i) {
        const DeviceState* d = m->devices[i];
        devices[i] = (AspemDebugDevice){d->base, (uint32_t)d->region->size, d->type->name};
    }
    return m->device_count;
}
size_t aspem_machine_inspect_fields(const AspemMachine* m, uint32_t base, AspemDebugField* fields,
                                    size_t capacity) {
    const DeviceState* d = m ? device_at(m, base) : NULL;
    if (!d)
        return 0;
    size_t n = 0;
#define FIELD(name, val)                                                                           \
    do {                                                                                           \
        if (fields && n < capacity)                                                                \
            fields[n] = (AspemDebugField){name, val};                                              \
        ++n;                                                                                       \
    } while (0)
    switch (base) {
    case STMP3770_CLKCTRL_ADDR:
        FIELD("HCLK_HZ", stmp3770_clkctrl_get_hclk_rate((const STMP3770CLKCTRLState*)d));
        FIELD("GPMI_HZ", stmp3770_clkctrl_get_gpmi_rate((const STMP3770CLKCTRLState*)d));
        FIELD("SSP_HZ", stmp3770_clkctrl_get_ssp_rate((const STMP3770CLKCTRLState*)d));
        FIELD("CPU_CLOCK_PERMITTED", m->clock_permitted);
        break;
    case STMP3770_ICOLL_ADDR: {
        const uint64_t levels = stmp3770_icoll_raw_status((const STMP3770ICOLLState*)d);
        FIELD("INPUT_LEVELS_0_31", (uint32_t)levels);
        FIELD("INPUT_LEVELS_32_63", levels >> 32);
        FIELD("CPU_IRQ", m->irq);
        FIELD("CPU_FIQ", m->fiq);
        FIELD("BUSY", m->icoll_busy);
        break;
    }
    case STMP3770_USB_ADDR: {
        const STMP3770USBState* s = (const STMP3770USBState*)d;
        FIELD("USBCMD", s->usbcmd);
        FIELD("USBSTS_LATCH", s->usbsts);
        FIELD("USBINTR", s->usbintr);
        FIELD("FRINDEX", s->frindex);
        FIELD("PORTSC1_LATCH", s->portsc1);
        FIELD("OTGSC", s->otgsc);
        FIELD("USBMODE", s->usbmode);
        FIELD("DEVICEADDR", s->device_addr);
        FIELD("ENDPTLISTADDR", s->endptlistaddr);
        FIELD("ENDPTSTAT", s->endptstat);
        FIELD("ENDPTCOMPLETE", s->endptcomplete);
        FIELD("ENDPTSETUPSTAT", s->endptsetupstat);
        FIELD("DIGCTL_GATED", s->digctl_gated);
        FIELD("PLL_GATED", s->pll_gated);
        FIELD("PHY_GATED", s->phy_gated);
        FIELD("CLOCK_GATED", s->clock_gated);
        FIELD("HOST_CONNECTED", s->host_connected);
        FIELD("HOST_IDLE", s->host_idle);
        FIELD("HOST_RESUMING", s->host_resuming);
        FIELD("BUS_TRANSITION_DUE", s->bus_transition_due);
        break;
    }
    case STMP3770_USBPHY_ADDR: {
        const STMP3770USBPHYState* s = (const STMP3770USBPHYState*)d;
        FIELD("PWD", s->pwd);
        FIELD("CTRL_LATCH", s->ctrl);
        FIELD("TX", s->tx);
        FIELD("RX", s->rx);
        FIELD("HOST_CONNECTED", s->host_connected);
        FIELD("PLUGIN_CONDITION", s->plugin_condition);
        break;
    }
    case STMP3770_GPMI_ADDR: {
        const STMP3770GPMIState* s = (const STMP3770GPMIState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("CTRL1", s->ctrl1);
        FIELD("ECCCTRL", s->eccctrl);
        FIELD("ECCCOUNT", s->ecccount);
        FIELD("PAYLOAD", s->payload);
        FIELD("AUXILIARY", s->auxiliary);
        FIELD("STAT_LATCH", s->stat);
        FIELD("NAND_CMD", s->nand_cmd);
        FIELD("NAND_STATUS", s->nand_status);
        FIELD("NAND_OPERATION", s->nand_operation);
        FIELD("NAND_PAGE", s->nand_page);
        FIELD("NAND_COLUMN", s->nand_column);
        FIELD("GPMI_HZ", s->gpmi_clk_hz);
        FIELD("PAGES_READ", s->page_read_cnt);
        FIELD("PAGES_WRITTEN", s->page_write_cnt);
        FIELD("BLOCKS_ERASED", s->block_erase_cnt);
        break;
    }
    case STMP3770_APBH_ADDR:
    case STMP3770_APBX_ADDR: {
        const STMP3770DMAState* s = (const STMP3770DMAState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("CTRL1", s->ctrl1);
        FIELD("DEVSEL", s->devsel);
        FIELD("PENDING_CHANNELS", s->pending_channels);
#define CH(i)                                                                                      \
    FIELD("CH" #i "_CURCMDAR", s->ch[i].curcmdar);                                                 \
    FIELD("CH" #i "_NXTCMDAR", s->ch[i].nxtcmdar);                                                 \
    FIELD("CH" #i "_SEMA", s->ch[i].sema);                                                         \
    FIELD("CH" #i "_TRANSFER_COUNT", s->ch[i].transfer_count);                                     \
    FIELD("CH" #i "_TRANSFER_OFFSET", s->ch[i].transfer_offset);                                   \
    FIELD("CH" #i "_WAIT_END", s->ch[i].wait4endcmd_pending)
        CH(0);
        CH(1);
        CH(2);
        CH(3);
        CH(4);
        CH(5);
        CH(6);
        CH(7);
#undef CH
        break;
    }
    case STMP3770_LCDIF_ADDR: {
        const STMP3770LCDIFState* s = (const STMP3770LCDIFState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("CTRL1", s->ctrl1);
        FIELD("CUR_BUF", s->cur_buf);
        FIELD("NEXT_BUF", s->next_buf);
        FIELD("IRQ", s->irq);
        FIELD("IRQ_EN", s->irq_en);
        FIELD("PANEL_CMD", s->panel_cmd);
        FIELD("PANEL_X", s->panel_x);
        FIELD("PANEL_Y", s->panel_y);
        FIELD("DISPLAY_ON", s->display_on);
        FIELD("PANEL_SLEEP", s->panel_sleep);
        break;
    }
    case STMP3770_POWER_ADDR:
        return inspect_power(d, fields, capacity);
    case STMP3770_DIGCTL_ADDR:
        return inspect_digctl(d, fields, capacity);
    case STMP3770_LRADC_ADDR:
        return inspect_lradc(d, fields, capacity);
    case STMP3770_DCP_ADDR:
        return inspect_dcp(d, fields, capacity);
    case STMP3770_DRI_ADDR:
        return inspect_dri(d, fields, capacity);
    case STMP3770_SPDIF_ADDR:
        return inspect_spdif(d, fields, capacity);
    case STMP3770_TIMERS_ADDR: {
        const STMP3770TimerState* s = (const STMP3770TimerState*)d;
        FIELD("ROTCTRL", s->rotctrl);
        FIELD("ROTCOUNT", s->rotcount);
        FIELD("XTAL_GATED", s->xtal_gated);
        FIELD("XBUS_DIV", s->xbus_div);
        FIELD("TIMCTRL0", s->timer[0].timctrl);
        FIELD("FIXED_COUNT0", s->timer[0].fixed_count);
        FIELD("RUNNING0", s->timer[0].running);
        FIELD("TIMCTRL1", s->timer[1].timctrl);
        FIELD("FIXED_COUNT1", s->timer[1].fixed_count);
        FIELD("RUNNING1", s->timer[1].running);
        FIELD("TIMCTRL2", s->timer[2].timctrl);
        FIELD("FIXED_COUNT2", s->timer[2].fixed_count);
        FIELD("RUNNING2", s->timer[2].running);
        FIELD("TIMCTRL3", s->timer[3].timctrl);
        FIELD("FIXED_COUNT3", s->timer[3].fixed_count);
        FIELD("RUNNING3", s->timer[3].running);
        break;
    }
    case STMP3770_PINCTRL_ADDR: {
        const STMP3770PINCTRLState* s = (const STMP3770PINCTRLState*)d;
        FIELD("CTRL", s->ctrl);
        FIELD("DIN0", s->din[0]);
        FIELD("DIN1", s->din[1]);
        FIELD("DIN2", s->din[2]);
        FIELD("DIN3", s->din[3]);
        FIELD("DOUT0", s->dout[0]);
        FIELD("DOUT1", s->dout[1]);
        FIELD("DOUT2", s->dout[2]);
        FIELD("DOUT3", s->dout[3]);
        FIELD("DOE0", s->doe[0]);
        FIELD("DOE1", s->doe[1]);
        FIELD("DOE2", s->doe[2]);
        FIELD("DOE3", s->doe[3]);
        FIELD("IRQEN0", s->irqen[0]);
        FIELD("IRQEN1", s->irqen[1]);
        FIELD("IRQEN2", s->irqen[2]);
        FIELD("IRQEN3", s->irqen[3]);
        FIELD("IRQSTAT0", s->irqstat[0]);
        FIELD("IRQSTAT1", s->irqstat[1]);
        FIELD("IRQSTAT2", s->irqstat[2]);
        FIELD("IRQSTAT3", s->irqstat[3]);
        FIELD("KEY_STATE0", s->key_state[0]);
        FIELD("KEY_STATE1", s->key_state[1]);
        break;
    }
    case STMP3770_PWM_ADDR: {
        const STMP3770PWMState* s = (const STMP3770PWMState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("PERIOD0", s->period[0]);
        FIELD("PERIOD1", s->period[1]);
        FIELD("PERIOD2", s->period[2]);
        FIELD("PERIOD3", s->period[3]);
        FIELD("PERIOD4", s->period[4]);
        FIELD("ACTIVE0", s->active[0]);
        FIELD("ACTIVE1", s->active[1]);
        FIELD("ACTIVE2", s->active[2]);
        FIELD("ACTIVE3", s->active[3]);
        FIELD("ACTIVE4", s->active[4]);
        FIELD("DUTY0", s->duty[0]);
        FIELD("DUTY1", s->duty[1]);
        FIELD("DUTY2", s->duty[2]);
        FIELD("DUTY3", s->duty[3]);
        FIELD("DUTY4", s->duty[4]);
        FIELD("XTAL_GATED", s->xtal_gated);
        FIELD("PWM2_ANALOG_ENABLE", s->pwm2_analog_enable);
        break;
    }
    case STMP3770_RTC_ADDR: {
        const STMP3770RTCState* s = (const STMP3770RTCState*)d;
        FIELD("CTRL", s->ctrl);
        FIELD("STAT", s->stat);
        FIELD("SECONDS_LATCH", s->seconds);
        FIELD("MILLISECONDS_LATCH", s->milliseconds);
        FIELD("ALARM", s->alarm);
        FIELD("WATCHDOG", s->watchdog);
        FIELD("ANALOG_ALARM", s->analog_alarm);
        FIELD("COPY_TO_SHADOW", s->copy_to_shadow);
        FIELD("COPY_TO_ANALOG", s->copy_to_analog);
        break;
    }
    case STMP3770_OCOTP_ADDR: {
        const STMP3770OCOTPState* s = (const STMP3770OCOTPState*)d;
        FIELD("CTRL", s->ctrl);
        FIELD("LOCK", s->lock);
        FIELD("CUSTCAP", s->custcap);
        FIELD("VERSION", s->version);
        break;
    }
    case STMP3770_I2C_ADDR: {
        const STMP3770I2CState* s = (const STMP3770I2CState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("CTRL1", s->ctrl1);
        FIELD("TIMING0", s->timing0);
        FIELD("TIMING1", s->timing1);
        FIELD("TIMING2", s->timing2);
        FIELD("FIFO_COUNT", s->fifo_count);
        FIELD("XFER_COUNT", s->xfer_count);
        FIELD("BUS_BUSY", s->bus_busy);
        FIELD("CURRENT_ADDR", s->current_addr);
        FIELD("ACK_ERROR", s->ack_error);
        FIELD("DATA_ENGINE_BUSY", s->data_engine_busy);
        break;
    }
    case STMP3770_BCH_ADDR: {
        const STMP3770BCHState* s = (const STMP3770BCHState*)d;
        FIELD("CTRL", s->ctrl);
        FIELD("STATUS0", s->status0);
        FIELD("STATUS1", s->status1);
        FIELD("DEBUG0", s->debug0);
        break;
    }
    case STMP3770_AUDIODAC_ADDR: {
        const STMP3770AudioDACState* s = (const STMP3770AudioDACState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("SRR", s->srr);
        FIELD("VOLUME", s->volume);
        FIELD("FIFO_COUNT", s->fifo_count);
        break;
    }
    case STMP3770_AUDIOADC_ADDR: {
        const STMP3770AudioADCState* s = (const STMP3770AudioADCState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("SRR", s->srr);
        FIELD("VOLUME", s->volume);
        FIELD("FIFO_COUNT", s->fifo_count);
        break;
    }
    case STMP3770_SSP1_ADDR:
    case STMP3770_SSP2_ADDR: {
        const STMP3770SSPState* s = (const STMP3770SSPState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("CTRL1", s->ctrl1);
        FIELD("CMD0", s->cmd0);
        FIELD("CMD1", s->cmd1);
        FIELD("TIMING", s->timing);
        FIELD("STATUS", s->status);
        FIELD("FIFO_COUNT", s->fifo_count);
        FIELD("WORDS_REMAINING", s->words_remaining);
        FIELD("SSPCLK_RATE", s->sspclk_rate);
        FIELD("HCLK_HZ", s->hclk_hz);
        break;
    }
    case STMP3770_DBGUART_ADDR: {
        const STMP3770UARTDebugState* s = (const STMP3770UARTDebugState*)d;
        FIELD("RSR", s->rsr);
        FIELD("IBRD", s->ibrd);
        FIELD("FBRD", s->fbrd);
        FIELD("LCR", s->lcr);
        FIELD("CR", s->cr);
        FIELD("IFLS", s->ifls);
        FIELD("IMSC", s->imsc);
        FIELD("RIS", s->ris);
        FIELD("RX_COUNT", s->rx_count);
        FIELD("TX_COUNT", s->tx_count);
        FIELD("TX_SHIFT_BUSY", s->tx_shift_busy);
        break;
    }
    case STMP3770_APPUART_ADDR: {
        const STMP3770UARTAppState* s = (const STMP3770UARTAppState*)d;
        FIELD("CTRL0", s->ctrl0);
        FIELD("CTRL1", s->ctrl1);
        FIELD("CTRL2", s->ctrl2);
        FIELD("LINECTRL", s->linectrl);
        FIELD("INTR_STATUS", s->intr_status);
        FIELD("TX_COUNT", s->tx_count);
        FIELD("RX_COUNT", s->rx_count);
        FIELD("OVERRUN", s->overrun);
        FIELD("TX_DMA_ACTIVE", s->tx_dma_active);
        FIELD("RX_DMA_ACTIVE", s->rx_dma_active);
        break;
    }
    default:
        break;
    }
#undef FIELD
    return n;
}
/* The temporary page-table walker may inspect RAM, supplied ROM and the
 * modeled DFLPT window. It must never dispatch a read to a peripheral. */
typedef struct {
    const NativeMachine* machine;
    bool unavailable;
    uint32_t address;
} InspectTable;
static bool inspect_table_read(void* opaque, uint32_t address, unsigned width, uint32_t* value) {
    InspectTable* table = opaque;
    const NativeMachine* m = table->machine;
    uint8_t bytes[4];
    if (!width_ok(width) || !value)
        return false;
    if (aspem_machine_peek(m, address, bytes, width)) {
        *value = read_bytes(bytes, width);
        return true;
    }
    if (width == 4 && !(address & 3u) && address >= STMP3770_DFLPT_ADDR &&
        address < STMP3770_DFLPT_ADDR + STMP3770_DFLPT_SIZE) {
        unsigned index;
        const uint32_t offset = address - STMP3770_DFLPT_ADDR;
        *value = offset == 0x2000 ? m->dflpt_pte_2048
                                  : (dflpt_index(m, offset, &index) ? m->dflpt_mpte[index] : 0);
        return true;
    }
    table->unavailable = true;
    table->address = address;
    return false;
}
bool aspem_machine_inspect_translation(const AspemMachine* m, uint32_t address, unsigned access,
                                       bool user, AspemDebugTranslation* result) {
    if (!m || !result || access > 2)
        return false;
    *result = (AspemDebugTranslation){.address = address, .mva = address, .tlb_slot = -1};
    AspemArm view = *m->cpu;
    if (view.cpu.control & (1u << 7)) {
        result->status = ASPEM_TRANSLATION_UNSUPPORTED_ENDIAN;
        return true;
    }
    if (!(view.cpu.control & 1u)) {
        result->physical = address;
        return true;
    }
    if (address < 0x02000000u)
        result->mva |= view.cpu.pid & 0xfe000000u;
    result->source = ASPEM_TRANSLATION_WALK;
    for (unsigned i = 0; i < O_TLB_ENTRIES; ++i) {
        const o_tlb_entry* e = &view.tlb.entry[i];
        if (e->valid && (result->mva & ~e->mask) == e->virtual_base) {
            result->source = ASPEM_TRANSLATION_TLB;
            result->tlb_slot = (int32_t)i;
            break;
        }
    }
    InspectTable table = {.machine = m};
    view.bus = (AspemArmBus){.context = &table, .read = inspect_table_read, .write = NULL};
    if (!o_translate_reference(&view, address, access == 1, access == 2, user, &result->physical)) {
        if (table.unavailable) {
            result->status = ASPEM_TRANSLATION_TABLE_UNAVAILABLE;
            result->table_address = table.address;
        } else {
            result->status = ASPEM_TRANSLATION_FAULT;
            result->fault_status = access == 2 ? view.cpu.ifsr : view.cpu.dfsr;
        }
    }
    return true;
}
bool aspem_machine_inspect_instruction(const AspemMachine* m, uint32_t address,
                                       bool virtual_address, bool thumb, uint32_t* physical,
                                       uint32_t* opcode) {
    const unsigned width = thumb ? 2u : 4u;
    if (!m || !physical || !opcode || (address & (width - 1u)))
        return false;
    uint32_t pa = address;
    if (virtual_address) {
        /* Copy only the small CPU state. Any walk, TLB fill or translation
         * exception is local to this view, not the running guest. */
        AspemDebugTranslation translation;
        if (!aspem_machine_inspect_translation(m, address, 2, (m->cpu->cpu.cpsr & 31u) == O_USR,
                                               &translation) ||
            translation.status != ASPEM_TRANSLATION_OK)
            return false;
        pa = translation.physical;
    }
    uint8_t bytes[4];
    if (!aspem_machine_peek(m, pa, bytes, width))
        return false;
    *physical = pa;
    *opcode = read_bytes(bytes, width);
    return true;
}
void aspem_machine_activity(const AspemMachine* m, AspemActivity* activity) {
    if (!m || !activity)
        return;
    const STMP3770LCDIFState* lcd = (const STMP3770LCDIFState*)m->lcdif;
    *activity = (AspemActivity){
        m->gated_slots, !m->powered_off && (m->clock_permitted || !aspem_arm_waiting(m->cpu)),
        m->irq, m->fiq, !m->powered_off && lcd->display_on && !lcd->panel_sleep};
}
bool aspem_machine_powered_off(const AspemMachine* m) {
    return m && m->powered_off;
}
size_t aspem_machine_serial(const AspemMachine* m, unsigned channel, uint8_t* data, size_t capacity,
                            uint64_t* dropped) {
    if (dropped)
        *dropped = 0;
    if (!m || channel >= ARRAY_SIZE(m->serial))
        return 0;
    const NativeSerial* serial = &m->serial[channel];
    if (dropped)
        *dropped = serial->dropped;
    if (data && capacity)
        memcpy(data, serial->bytes, MIN(capacity, serial->length));
    return serial->length;
}
uint64_t aspem_machine_slots(const AspemMachine* m) {
    return m ? m->ticks : 0;
}
uint64_t aspem_machine_time(const AspemMachine* m) {
    return m ? m->now : 0;
}
void aspem_machine_state(const AspemMachine* m, AspemArmState* state) {
    if (m && state)
        aspem_arm_state(m->cpu, state);
}
bool aspem_machine_input(AspemMachine* m, uint32_t base, const char* bank, unsigned index,
                         bool level) {
    if (!m)
        return false;
    qemu_irq irq = native_input(device_at(m, base), bank, index);
    if (!irq)
        return false;
    native_enter(m);
    qemu_set_irq(irq, level);
    return complete(m, true);
}
bool aspem_machine_key(AspemMachine* m, unsigned key, bool pressed) {
    if (!m || (key != 80 && (key / 8 >= 10 || key % 8 >= 5)))
        return false;
    if (key == 80) {
        bool wake = pressed && !m->on_pressed && m->powered_off;
        m->on_pressed = pressed;
        if (wake && !wake_from_poweroff(m))
            return false;
    }
    native_enter(m);
    stmp3770_pinctrl_set_key(STMP3770_PINCTRL(m->pinctrl), key, pressed);
    return complete(m, true);
}
bool aspem_machine_board_inputs(const AspemMachine* m, AspemBoardInputs* inputs) {
    if (!m || !inputs || !m->pinctrl)
        return false;
    const STMP3770LRADCState* adc = (const STMP3770LRADCState*)device_at(m, STMP3770_LRADC_ADDR);
    if (!adc)
        return false;
    uint32_t battery_adc = stmp3770_lradc_get_battery_adc(adc);
    if (battery_adc > 0xfff)
        return false;
    const STMP3770PINCTRLState* pins = (const STMP3770PINCTRLState*)m->pinctrl;
    *inputs =
        (AspemBoardInputs){{pins->key_state[0], pins->key_state[1]}, battery_adc, m->usb_connected};
    return true;
}
bool aspem_machine_faulted(const AspemMachine* m) {
    if (!m || m->timer_fault || m->unbacked_rom_reads)
        return true;
    AspemArmState cpu;
    aspem_arm_state(m->cpu, &cpu);
    return cpu.stop.status != ASPEM_ARM_OK;
}
bool aspem_machine_set_usb_connected(AspemMachine* m, bool connected) {
    if (!m)
        return false;
    qemu_irq power = native_input(m->power, "vbus-present", 0);
    qemu_irq phy = native_input(m->usbphy, "host-connected", 0);
    qemu_irq id = native_input(m->pinctrl, "pin", HP39GII_USB_ID_PIN);
    if (!power || !phy || !id)
        return false;
    native_enter(m);
    bool changed = m->usb_connected != connected;
    m->usb_connected = connected;
    if (changed)
        schedule_vbus_wake(m);
    /* ID is not VBUS: an upstream cable never grounds the ID pad. */
    qemu_set_irq(id, 1);
    if (connected) {
        qemu_set_irq(power, 1);
        qemu_set_irq(phy, 1);
    } else {
        qemu_set_irq(phy, 0);
        qemu_set_irq(power, 0);
    }
    stmp3770_usb_set_host_connected(STMP3770_USB(device_at(m, STMP3770_USB_ADDR)), connected);
    return complete(m, true);
}
AspemUSBResult aspem_machine_usb_reset(AspemMachine* m, bool asserted, bool high_speed) {
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result = stmp3770_usb_host_reset(STMP3770_USB(device_at(m, STMP3770_USB_ADDR)),
                                                    asserted, high_speed);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
AspemUSBResult aspem_machine_usb_idle(AspemMachine* m, bool idle) {
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result =
        stmp3770_usb_host_idle(STMP3770_USB(device_at(m, STMP3770_USB_ADDR)), idle);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
AspemUSBResult aspem_machine_usb_setup(AspemMachine* m, unsigned address, const uint8_t setup[8]) {
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result =
        stmp3770_usb_host_setup(STMP3770_USB(device_at(m, STMP3770_USB_ADDR)), address, setup);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
AspemUSBResult aspem_machine_usb_in(AspemMachine* m, unsigned address, unsigned endpoint,
                                    uint8_t* data, size_t capacity, size_t* actual) {
    if (actual)
        *actual = 0;
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result = stmp3770_usb_host_in(STMP3770_USB(device_at(m, STMP3770_USB_ADDR)),
                                                 address, endpoint, data, capacity, actual);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
AspemUSBResult aspem_machine_usb_out(AspemMachine* m, unsigned address, unsigned endpoint,
                                     const uint8_t* data, size_t length, size_t* actual) {
    if (actual)
        *actual = 0;
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result = stmp3770_usb_host_out(STMP3770_USB(device_at(m, STMP3770_USB_ADDR)),
                                                  address, endpoint, data, length, actual);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
AspemUSBResult aspem_machine_usb_packet_in(AspemMachine* m, unsigned address, unsigned endpoint,
                                           uint8_t* data, size_t capacity, size_t* actual) {
    if (actual)
        *actual = 0;
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result = stmp3770_usb_host_packet_in(
        STMP3770_USB(device_at(m, STMP3770_USB_ADDR)), address, endpoint, data, capacity, actual);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
AspemUSBResult aspem_machine_usb_packet_out(AspemMachine* m, unsigned address, unsigned endpoint,
                                            const uint8_t* data, size_t length, size_t* actual) {
    if (actual)
        *actual = 0;
    if (!m || m->powered_off)
        return ASPEM_USB_DISCONNECTED;
    native_enter(m);
    AspemUSBResult result = stmp3770_usb_host_packet_out(
        STMP3770_USB(device_at(m, STMP3770_USB_ADDR)), address, endpoint, data, length, actual);
    return complete(m, true) ? result : ASPEM_USB_ERROR;
}
bool aspem_machine_set_battery_adc(AspemMachine* m, unsigned code) {
    if (!m || code > 0xfff)
        return false;
    DeviceState* lradc = device_at(m, STMP3770_LRADC_ADDR);
    if (!lradc)
        return false;
    native_enter(m);
    stmp3770_lradc_set_battery_adc(STMP3770_LRADC(lradc), code);
    return complete(m, true);
}
uint32_t aspem_machine_annunciators(const AspemMachine* m) {
    if (!m || !m->lcdif || m->powered_off)
        return 0;
    const STMP3770LCDIFState* s = (const STMP3770LCDIFState*)m->lcdif;
    if (s->panel_sleep || !s->display_on)
        return 0;
    // Packed HP transfers address one 3-pixel group on a specific row.
    // The byte interface uses the repeated 86-byte pattern documented by
    // ExistOS OSLoader/drivers/display/stmp_lcdif.c, portDispSetIndicate.
    static const struct {
        uint8_t row, group, column;
    } electrodes[] = {{6, 6, 37},  {4, 17, 64}, {2, 30, 10}, {0, 43, 44}, {1, 55, 82}, {3, 63, 28},
                      {5, 69, 50}, {7, 84, 84}, {7, 76, 76}, {7, 77, 77}, {7, 75, 75}, {7, 78, 78}};
    uint32_t mask = 0;
    for (unsigned i = 0; i < sizeof(electrodes) / sizeof(electrodes[0]); ++i) {
        unsigned x = s->panel_interface == 2 ? electrodes[i].group * 3 : electrodes[i].column;
        const unsigned y = s->panel_interface == 2 ? electrodes[i].row : 0;
        if (s->panel_vram[y * STMP3770_LCDIF_PANEL_WIDTH + x] < 128)
            mask |= 1u << i;
    }
    return mask;
}

bool aspem_machine_frame(const AspemMachine* m, uint8_t* pixels, size_t length) {
    if (!m || !pixels || length != ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT)
        return false;
    const STMP3770LCDIFState* s = (const STMP3770LCDIFState*)m->lcdif;
    if (m->powered_off || !s->display_on || s->panel_sleep) {
        memset(pixels, 255, length);
        return true;
    }
    for (unsigned y = 0; y < ASPEM_LCD_HEIGHT; y++)
        memcpy(pixels + y * ASPEM_LCD_WIDTH,
               s->panel_vram + (y + STMP3770_LCDIF_VIEW_Y) * STMP3770_LCDIF_PANEL_WIDTH,
               ASPEM_LCD_WIDTH);
    return true;
}
size_t aspem_machine_nand_size(const AspemMachine* m) {
    return m ? (size_t)((const STMP3770GPMIState*)m->gpmi)->storage_size : 0;
}
bool aspem_machine_copy_nand(const AspemMachine* m, uint8_t* image, size_t length) {
    if (!m || !image || length != aspem_machine_nand_size(m))
        return false;
    memcpy(image, ((const STMP3770GPMIState*)m->gpmi)->storage, length);
    return true;
}
unsigned aspem_machine_devices(const AspemMachine* m) {
    return m ? m->device_count : 0;
}

bool aspem_machine_read_nand(const AspemMachine* m, size_t offset, uint8_t* data, size_t size) {
    if (!m || !data || offset > aspem_machine_nand_size(m) ||
        size > aspem_machine_nand_size(m) - offset)
        return false;
    memcpy(data, ((const STMP3770GPMIState*)m->gpmi)->storage + offset, size);
    return true;
}

void aspem_machine_boot_progress(const AspemMachine* m, AspemBootProgress* progress) {
    if (m && progress)
        *progress = m->boot_progress;
}
