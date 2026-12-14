/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"
#include "../arm/internal.h"

/* Realization establishes a fresh topology in a deterministic order. Never
 * copy a host pointer, callback, list link, or bus connection from the source.
 * Timers are allocated during realization; their order also defines ties. */
static bool copy_timers(NativeMachine* dst, const NativeMachine* src) {
    QEMUTimer* d = dst->timers;
    const QEMUTimer* s = src->timers;
    for (; d && s; d = d->next, s = s->next) {
        if (d->callback != s->callback || d->always_on != s->always_on)
            return false;
        d->deadline = s->deadline;
        d->armed = s->armed;
    }
    if (d || s)
        return false;
    ptimer_state* dp = dst->ptimers;
    const ptimer_state* sp = src->ptimers;
    for (; dp && sp; dp = dp->next, sp = sp->next) {
        if (dp->callback != sp->callback || dp->policy != sp->policy)
            return false;
        dp->count = sp->count;
        dp->limit = sp->limit;
        dp->started_ns = sp->started_ns;
        dp->phase = sp->phase;
        dp->freq = sp->freq;
        dp->rate_divisor = sp->rate_divisor;
        dp->running = sp->running;
        dp->oneshot = sp->oneshot;
        dp->transaction = sp->transaction;
    }
    return !dp && !sp;
}

static bool copy_devices(NativeMachine* dst, const NativeMachine* src) {
    if (dst->device_count != src->device_count)
        return false;
    for (unsigned i = 0; i < src->device_count; ++i) {
        DeviceState* d = dst->devices[i];
        const DeviceState* s = src->devices[i];
        if (d->type != s->type || d->base != s->base || d->bank_count != s->bank_count ||
            !d->type->copy_state || !d->type->copy_state(d, s))
            return false;
        /* Restore latched input levels without firing edge-sensitive handlers. */
        for (unsigned b = 0; b < s->bank_count; ++b) {
            if (d->banks[b].count != s->banks[b].count)
                return false;
            for (unsigned n = 0; n < s->banks[b].count; ++n)
                d->banks[b].inputs[n].level = s->banks[b].inputs[n].level;
        }
    }
    return true;
}

AspemMachine* aspem_machine_fork(const AspemMachine* src) {
    if (!src)
        return NULL;
    const AspemMachineConfig config = {
        .dram_bytes = src->dram_size,
        .nand_profile = src->nand_profile,
        .nand_image = src->nand.data,
        .nand_size = src->nand.length,
    };
    NativeMachine* dst =
        src->physical_ecc4 ? aspem_machine_create_ecc4(&config) : aspem_machine_create(&config);
    if (!dst)
        return NULL;
    /* Construction may normalize an appended-OOB backend. Restore the exact
     * source backend bytes as well as the controller's private storage. */
    if ((dst->nand.length != src->nand.length &&
         blk_truncate(&dst->nand, (int64_t)src->nand.length, true, 0, 0, NULL) < 0) ||
        !copy_devices(dst, src) || !copy_timers(dst, src)) {
        aspem_machine_destroy(dst);
        return NULL;
    }
    if (src->nand.length)
        memcpy(dst->nand.data, src->nand.data, src->nand.length);
    if (src->dram_size)
        memcpy(dst->dram, src->dram, src->dram_size);
    memcpy(dst->sram, src->sram, sizeof(dst->sram));
    memcpy(dst->rom, src->rom, sizeof(dst->rom));
    memcpy(dst->dflpt_mpte, src->dflpt_mpte, sizeof(dst->dflpt_mpte));
    memcpy(dst->serial, src->serial, sizeof(dst->serial));
    memcpy(dst->or_levels, src->or_levels, sizeof(dst->or_levels));
    dst->cpu->cpu = src->cpu->cpu;
    dst->cpu->tlb = src->cpu->tlb;
    memcpy(dst->cpu->translations, src->cpu->translations, sizeof(dst->cpu->translations));
    dst->cpu->stop = src->cpu->stop;
    dst->cpu->irq = src->cpu->irq;
    dst->cpu->fiq = src->cpu->fiq;
    for (unsigned i = 0; i < ARRAY_SIZE(dst->cpu_inputs); ++i)
        dst->cpu_inputs[i].level = src->cpu_inputs[i].level;
    for (unsigned i = 0; i < ARRAY_SIZE(dst->or_inputs); ++i)
        dst->or_inputs[i].level = src->or_inputs[i].level;
    dst->boot_progress = src->boot_progress;
    dst->boot_entry = src->boot_entry;
    dst->boot_thumb = src->boot_thumb;
    dst->boot_high = src->boot_high;
    dst->boot_loaded = src->boot_loaded;
    dst->boot_from_rom = src->boot_from_rom;
    dst->rom_size = src->rom_size;
    dst->unbacked_rom_reads = src->unbacked_rom_reads;
    dst->first_unbacked_rom_address = src->first_unbacked_rom_address;
    dst->dflpt_pte_2048 = src->dflpt_pte_2048;
    dst->now = src->now;
    dst->ticks = src->ticks;
    dst->gated_slots = src->gated_slots;
    dst->irq = src->irq;
    dst->fiq = src->fiq;
    dst->reset_pending = src->reset_pending;
    dst->timer_fault = src->timer_fault;
    dst->power_off_pending = src->power_off_pending;
    dst->powered_off = src->powered_off;
    dst->boot_from_nand = src->boot_from_nand;
    dst->on_pressed = src->on_pressed;
    dst->power_on_pending = src->power_on_pending;
    dst->usb_connected = src->usb_connected;
    dst->unknown_mmio = src->unknown_mmio;
    dst->clock_permitted = src->clock_permitted;
    dst->icoll_busy = src->icoll_busy;
    native_refresh_deadline(dst);
    if (dst->next_deadline != src->next_deadline) {
        aspem_machine_destroy(dst);
        return NULL;
    }
    return dst;
}
