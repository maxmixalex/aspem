/* SPDX-License-Identifier: MIT */
#include "internal.h"

void o_zero(void* p, size_t size) {
    memset(p, 0, size);
}
void o_copy(void* dst, const void* src, size_t size) {
    memcpy(dst, src, size);
}

void o_stop(AspemArm* m, AspemArmStatus status, uint32_t address, uint32_t detail) {
    if (m->stop.status == ASPEM_ARM_OK) {
        m->stop = (AspemArmStop){status, m->cpu.r[15], 0, address, detail};
    }
}

bool o_phys_read(AspemArm* m, uint32_t address, unsigned width, uint32_t* value) {
    return m->bus.read(m->bus.context, address, width, value);
}

bool o_phys_write(AspemArm* m, uint32_t address, unsigned width, uint32_t value) {
    return m->bus.write(m->bus.context, address, width, value);
}

AspemArm* aspem_arm_create(AspemArmBus bus) {
    if (!bus.read || !bus.write)
        return NULL;
    AspemArm* m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    m->bus = bus;
    aspem_arm_reset(m, 0xffff0000u, false, true);
    return m;
}

void aspem_arm_destroy(AspemArm* m) {
    free(m);
}

void aspem_arm_reset(AspemArm* m, uint32_t entry, bool thumb, bool high_vectors) {
    AspemArmBus bus = m->bus;
    o_zero(m, sizeof(*m));
    m->bus = bus;
    o_cpu_reset(&m->cpu);
    if (thumb)
        m->cpu.cpsr |= O_T;
    if (high_vectors)
        m->cpu.control |= 1u << 13;
    m->cpu.r[15] = entry & (thumb ? ~1u : ~3u);
}

void aspem_arm_set_irq(AspemArm* m, bool irq, bool fiq) {
    m->irq = irq;
    m->fiq = fiq;
    if (irq || fiq)
        m->cpu.sleeping = false;
}

bool aspem_arm_waiting(const AspemArm* m) {
    return m->cpu.sleeping;
}

void aspem_arm_wake(AspemArm* m) {
    m->cpu.sleeping = false;
}

bool aspem_arm_step(AspemArm* m) {
    o_cpu* c = &m->cpu;
    if (m->stop.status != ASPEM_ARM_OK)
        return false;
    if (m->fiq && !(c->cpsr & O_F)) {
        o_exception(c, O_FIQ, 0x1c, c->r[15] + 4);
    } else if (m->irq && !(c->cpsr & O_I)) {
        o_exception(c, O_IRQ, 0x18, c->r[15] + 4);
    } else if (c->sleeping) {
        return true;
    } else {
        o_cpu_step(m);
    }
    return m->stop.status == ASPEM_ARM_OK;
}

void aspem_arm_state(const AspemArm* m, AspemArmState* s) {
    const o_cpu* c = &m->cpu;
    o_zero(s, sizeof(*s));
    memcpy(s->registers, c->r, sizeof(c->r));
    s->cpsr = c->cpsr;
    s->control = c->control;
    s->ttb = c->ttb;
    s->domain = c->domain;
    s->dfsr = c->dfsr;
    s->ifsr = c->ifsr;
    s->far = c->far;
    s->pid = c->pid;
    s->instructions = c->instructions;
    s->exceptions = c->exceptions;
    s->sleeping = c->sleeping;
    s->stop = m->stop;
}

void aspem_arm_boot_argument(AspemArm* m, uint32_t argument) {
    m->cpu.r[0] = argument;
}

void aspem_arm_boot_enter(AspemArm* m, uint32_t entry, uint32_t argument, bool call, uint32_t stack,
                          uint32_t return_address) {
    o_cpu* c = &m->cpu;
    o_set_cpsr(c, (c->cpsr & ~O_T) | ((entry & 1u) ? O_T : 0));
    c->r[0] = argument;
    if (call) {
        c->r[13] = stack;
        c->r[14] = return_address;
    }
    c->r[15] = entry & (entry & 1u ? ~1u : ~3u);
    c->next_pc = c->r[15];
    c->sleeping = false;
}
