/* SPDX-License-Identifier: MIT */
#include "internal.h"

/* Fixed little-endian architectural CPU component, not a machine snapshot.
 * Host lookup hints, bus callbacks and transient observers are excluded. */
#define CPU_STATE_BYTES 1424u
#define CPU_STATE_VERSION 1u
static const uint8_t cpu_magic[8] = {'A', 'S', 'P', 'C', 'P', 'U', 0, 0};

static void put32(uint8_t** cursor, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i)
        *(*cursor)++ = (uint8_t)(v >> (8 * i));
}
static uint32_t get32(const uint8_t** cursor) {
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i)
        v |= (uint32_t) * (*cursor)++ << (8 * i);
    return v;
}
static void put64(uint8_t** cursor, uint64_t v) {
    put32(cursor, (uint32_t)v);
    put32(cursor, (uint32_t)(v >> 32));
}
static uint64_t get64(const uint8_t** cursor) {
    uint32_t low = get32(cursor), high = get32(cursor);
    return low | ((uint64_t)high << 32);
}

size_t aspem_arm_state_size(void) {
    return CPU_STATE_BYTES;
}

bool aspem_arm_save_state(const AspemArm* m, uint8_t* bytes, size_t size) {
    if (!m || !bytes || size != CPU_STATE_BYTES)
        return false;
    memcpy(bytes, cpu_magic, sizeof(cpu_magic));
    uint8_t* p = bytes + sizeof(cpu_magic);
    put32(&p, CPU_STATE_VERSION);
    put32(&p, CPU_STATE_BYTES);
    const o_cpu* c = &m->cpu;
    for (unsigned i = 0; i < 16; ++i)
        put32(&p, c->r[i]);
    put32(&p, c->cpsr);
    for (unsigned i = 0; i < 7; ++i)
        put32(&p, c->usr[i]);
    for (unsigned i = 0; i < 7; ++i)
        put32(&p, c->fiq[i]);
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 2; ++j)
            put32(&p, c->bank[i][j]);
    for (unsigned i = 0; i < 5; ++i)
        put32(&p, c->spsr[i]);
    put32(&p, c->control);
    put32(&p, c->ttb);
    put32(&p, c->domain);
    put32(&p, c->dfsr);
    put32(&p, c->ifsr);
    put32(&p, c->far);
    put32(&p, c->pid);
    put32(&p, c->next_pc);
    put64(&p, c->instructions);
    put64(&p, c->exceptions);
    put32(&p, (c->sleeping ? 1u : 0u) | (c->data_abort ? 2u : 0u) | (c->prefetch_abort ? 4u : 0u) |
                  (m->irq ? 8u : 0u) | (m->fiq ? 16u : 0u));
    put32(&p, (uint32_t)m->stop.status);
    put32(&p, m->stop.pc);
    put32(&p, m->stop.instruction);
    put32(&p, m->stop.address);
    put32(&p, m->stop.detail);
    put32(&p, m->tlb.lockdown);
    put32(&p, m->tlb.next_victim);
    for (unsigned i = 0; i < O_TLB_ENTRIES; ++i) {
        const o_tlb_entry* e = &m->tlb.entry[i];
        put32(&p, e->virtual_base);
        put32(&p, e->physical_base);
        put32(&p, e->mask);
        put32(&p, e->ap | ((uint32_t)e->domain << 2) | (e->valid ? 64u : 0u) |
                      (e->preserved ? 128u : 0u));
    }
    return p == bytes + size;
}

static bool valid_tlb_entry(const o_tlb_entry* e, unsigned index) {
    if (!e->valid)
        return true;
    bool mask_ok = e->mask == 0xfffffu || e->mask == 0xffffu || e->mask == 0x3fffu ||
                   e->mask == 0xfffu || e->mask == 0x3ffu;
    return mask_ok && !(e->virtual_base & e->mask) && !(e->physical_base & e->mask) &&
           e->preserved == (index < O_TLB_LOCKED);
}

bool aspem_arm_load_state(AspemArm* m, const uint8_t* bytes, size_t size) {
    if (!m || !bytes || size != CPU_STATE_BYTES ||
        memcmp(bytes, cpu_magic, sizeof(cpu_magic)) != 0 || m->observe_data || m->observe_fetch)
        return false;
    const uint8_t* p = bytes + sizeof(cpu_magic);
    if (get32(&p) != CPU_STATE_VERSION || get32(&p) != CPU_STATE_BYTES)
        return false;

    /* Decode completely into temporary values. Commit only after validation.
     * The destination retains its own bus and observer connections. */
    o_cpu c = {0};
    o_tlb tlb = {0};
    AspemArmStop stop = {0};
    for (unsigned i = 0; i < 16; ++i)
        c.r[i] = get32(&p);
    c.cpsr = get32(&p);
    for (unsigned i = 0; i < 7; ++i)
        c.usr[i] = get32(&p);
    for (unsigned i = 0; i < 7; ++i)
        c.fiq[i] = get32(&p);
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 2; ++j)
            c.bank[i][j] = get32(&p);
    for (unsigned i = 0; i < 5; ++i)
        c.spsr[i] = get32(&p);
    c.control = get32(&p);
    c.ttb = get32(&p);
    c.domain = get32(&p);
    c.dfsr = get32(&p);
    c.ifsr = get32(&p);
    c.far = get32(&p);
    c.pid = get32(&p);
    c.next_pc = get32(&p);
    c.instructions = get64(&p);
    c.exceptions = get64(&p);
    uint32_t flags = get32(&p);
    uint32_t status = get32(&p);
    if (!o_mode_valid(c.cpsr & 31u) || (flags & ~31u) || status > ASPEM_ARM_UNSUPPORTED_USB)
        return false;
    c.sleeping = (flags & 1u) != 0;
    c.data_abort = (flags & 2u) != 0;
    c.prefetch_abort = (flags & 4u) != 0;
    stop.status = (AspemArmStatus)status;
    stop.pc = get32(&p);
    stop.instruction = get32(&p);
    stop.address = get32(&p);
    stop.detail = get32(&p);
    tlb.lockdown = get32(&p);
    tlb.next_victim = get32(&p);
    if ((tlb.lockdown & ~O_TLB_LOCKDOWN_MASK) || tlb.next_victim >= O_TLB_NORMAL)
        return false;
    for (unsigned i = 0; i < O_TLB_ENTRIES; ++i) {
        o_tlb_entry* e = &tlb.entry[i];
        e->virtual_base = get32(&p);
        e->physical_base = get32(&p);
        e->mask = get32(&p);
        uint32_t bits = get32(&p);
        if (bits & ~255u)
            return false;
        e->ap = (uint8_t)(bits & 3u);
        e->domain = (uint8_t)((bits >> 2) & 15u);
        e->valid = (bits & 64u) != 0;
        e->preserved = (bits & 128u) != 0;
        if (!valid_tlb_entry(e, i))
            return false;
    }
    if (p != bytes + size)
        return false;
    m->cpu = c;
    m->tlb = tlb;
    m->stop = stop;
    m->irq = (flags & 8u) != 0;
    m->fiq = (flags & 16u) != 0;
    o_zero(m->translations, sizeof(m->translations));
    return true;
}
