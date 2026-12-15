/* SPDX-License-Identifier: MIT
 * ARM926 page-table walks and unified TLB with eight lockdown entries.
 * Functional translation/lockdown state; cache contents and timing are not modeled. */
#include "internal.h"

void o_fault(o_cpu* c, uint32_t address, unsigned status, unsigned domain, bool fetch) {
    uint32_t fsr = (status & 15u) | ((domain & 15u) << 4);
    if (fetch) {
        c->ifsr = fsr;
        c->prefetch_abort = true;
    } else {
        c->dfsr = fsr;
        c->far = address;
        c->data_abort = true;
    }
}
static bool permission(o_cpu* c, unsigned ap, bool user, bool write) {
    if (ap == 3)
        return true;
    if (ap == 2)
        return !user || !write;
    if (ap == 1)
        return !user;
    unsigned sr = (c->control >> 8) & 3u;
    return !write && (sr == 2 || (sr == 1 && !user));
}
static bool matches(const o_tlb_entry* entry, uint32_t va) {
    return entry->valid && (va & ~entry->mask) == entry->virtual_base;
}
static bool translated_access(AspemArm* m, const o_tlb_entry* entry, uint32_t va, bool write,
                              bool fetch, bool user, uint32_t* physical) {
    o_cpu* c = &m->cpu;
    unsigned access = (c->domain >> (entry->domain * 2u)) & 3u;
    bool section = entry->mask == 0xfffffu;
    if (access == 0 || access == 2) {
        o_fault(c, va, section ? 9 : 11, entry->domain, fetch);
        return false;
    }
    if (access != 3 && !permission(c, entry->ap, user, write)) {
        o_fault(c, va, section ? 13 : 15, entry->domain, fetch);
        return false;
    }
    *physical = entry->physical_base | (va & entry->mask);
    return true;
}
/* A completed walk supplies a translation, including its protection bits.
 * Invalid descriptors and failed bus reads never manufacture a TLB entry.
 * Domain/AP decisions on a hit use current DACR/S/R/mode/access values. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static bool
translate_walk(AspemArm* m, uint32_t va, bool write, bool fetch, bool user, uint32_t* physical,
               unsigned* filled) {
    o_cpu* c = &m->cpu;
    uint32_t l1;
    uint32_t l1addr = (c->ttb & 0xffffc000u) | ((va >> 18) & 0x3ffcu);
    if (!o_phys_read(m, l1addr, 4, &l1)) {
        o_fault(c, va, 12, 0, fetch);
        return false;
    }
    unsigned type = l1 & 3u, domain = (l1 >> 5) & 15u;
    o_tlb_entry entry = {.domain = (uint8_t)domain, .valid = true};
    if (!type) {
        o_fault(c, va, 5, 0, fetch);
        return false;
    }
    if (type == 2) {
        entry.mask = 0xfffffu;
        entry.physical_base = l1 & ~entry.mask;
        entry.ap = (uint8_t)((l1 >> 10) & 3u);
    } else {
        /* Figure 3-14/Table 3-9 put page translation faults before domain
         * faults: obtain and validate L2 even when the domain denies access. */
        uint32_t l2;
        uint32_t l2addr = type == 1 ? (l1 & 0xfffffc00u) | ((va >> 10) & 0x3fcu)
                                    : (l1 & 0xfffff000u) | ((va >> 8) & 0xffcu);
        if (!o_phys_read(m, l2addr, 4, &l2)) {
            o_fault(c, va, 14, domain, fetch);
            return false;
        }
        unsigned shift = 0;
        switch (l2 & 3u) {
        case 1:
            entry.mask = 0xffffu;
            shift = 14;
            break;
        case 2:
            entry.mask = 0xfffu;
            shift = 10;
            break;
        case 3:
            if (type != 3) {
                o_fault(c, va, 7, domain, fetch);
                return false;
            }
            entry.mask = 0x3ffu;
            break;
        default:
            o_fault(c, va, 7, domain, fetch);
            return false;
        }
        entry.physical_base = l2 & ~entry.mask;
        entry.ap = (uint8_t)((l2 >> 4) & 3u);
        if (shift && ((l2 >> 4) & 255u) != entry.ap * 0x55u) {
            /* Equal APs occupy one whole-page entry. Unequal APs load only
             * the selected quarter (3.3.12), also defining MVA invalidation. */
            entry.ap = (uint8_t)((l2 >> (4u + 2u * ((va >> shift) & 3u))) & 3u);
            entry.mask >>= 2;
            entry.physical_base |= va & (3u << shift);
        }
    }
    entry.virtual_base = va & ~entry.mask;
    o_tlb* tlb = &m->tlb;
    unsigned victim;
    entry.preserved = (tlb->lockdown & 1u) != 0;
    if (entry.preserved) {
        victim = (tlb->lockdown >> 26) & 7u;
        tlb->lockdown = ((victim + 1u) & 7u) << 26 | 1u;
    } else {
        /* Ordinary replacement policy is not architecturally visible.
         * Keep normal entries disjoint from the eight locked slots. */
        victim = O_TLB_LOCKED + tlb->next_victim;
        tlb->next_victim = (tlb->next_victim + 1u) % O_TLB_NORMAL;
    }
    tlb->entry[victim] = entry;
    o_zero(m->translations, sizeof(m->translations));
    if (filled)
        *filled = victim;
    /* A valid translation may still fail protection; retain it so a later
     * access checks the cached AP/domain, not a silently changed table. */
    return translated_access(m, &entry, va, write, fetch, user, physical);
}
static bool translate(AspemArm* m, uint32_t address, bool write, bool fetch, bool user,
                      uint32_t* physical, bool hint) {
    o_cpu* c = &m->cpu;
    if (!(c->control & 1u)) {
        *physical = address;
        return true;
    }
    uint32_t va = address;
    if (va < 0x02000000u)
        va |= c->pid & 0xfe000000u;
    unsigned bank = fetch ? 1 : 0;
    o_tlb* tlb = &m->tlb;
    unsigned slot = ((va >> 10) ^ (va >> 20)) & (O_TRANSLATIONS - 1u);
    o_tlb_hint* memo = &m->translations[bank][slot];
    if (hint) {
        const o_tlb_entry* entry = &tlb->entry[memo->index];
        if (memo->valid && memo->virtual_page == (va & ~1023u) && matches(entry, va))
            return translated_access(m, entry, va, write, fetch, user, physical);
    }
    for (unsigned i = 0; i < O_TLB_ENTRIES; ++i) {
        const o_tlb_entry* entry = &tlb->entry[i];
        if (matches(entry, va)) {
            if (hint)
                *memo =
                    (o_tlb_hint){.virtual_page = va & ~1023u, .index = (uint8_t)i, .valid = true};
            return translated_access(m, entry, va, write, fetch, user, physical);
        }
    }
    unsigned filled = O_TLB_ENTRIES;
    bool ok = translate_walk(m, va, write, fetch, user, physical, &filled);
    if (hint && filled < O_TLB_ENTRIES)
        *memo = (o_tlb_hint){.virtual_page = va & ~1023u, .index = (uint8_t)filled, .valid = true};
    return ok;
}
bool o_translate_reference(AspemArm* m, uint32_t address, bool write, bool fetch, bool user,
                           uint32_t* physical) {
    return translate(m, address, write, fetch, user, physical, false);
}
#if defined(__wasm__) && !defined(ASPEM_ARM_REFERENCE) && (defined(__GNUC__) || defined(__clang__))
__attribute__((always_inline))
#endif
bool o_translate(AspemArm *m, uint32_t address, bool write, bool fetch,
                 bool user, uint32_t *physical) {
#ifdef ASPEM_ARM_REFERENCE
    return o_translate_reference(m, address, write, fetch, user, physical);
#else
    return translate(m, address, write, fetch, user, physical, true);
#endif
}
static void invalidate(AspemArm* m, bool single, uint32_t mva) {
    o_tlb* tlb = &m->tlb;
    o_zero(m->translations, sizeof(m->translations));
    for (unsigned i = 0; i < O_TLB_ENTRIES; ++i) {
        o_tlb_entry* entry = &tlb->entry[i];
        if (single ? matches(entry, mva) : !entry->preserved)
            entry->valid = false;
    }
}
static bool aligned(AspemArm* m, uint32_t address, unsigned width) {
    if (!(address & (width - 1u)))
        return true;
    if (m->cpu.control & 2u) {
        o_fault(&m->cpu, address, 1, 0, false);
        return false;
    }
    if (width == 2) {
        /* Misaligned halfwords are architecturally unpredictable in ARMv4T. */
        o_stop(m, ASPEM_ARM_UNPREDICTABLE, address, width);
        return false;
    }
    return true;
}
static void record_access(AspemArm* m, uint32_t address, unsigned width, bool user, bool write,
                          uint32_t physical, bool mapped, uint32_t value, bool has_value,
                          AspemDataResult result) {
    if (!m->observe_access)
        return;
    uint32_t mask = width == 4 ? UINT32_MAX : (1u << (8 * width)) - 1u;
    const bool fault =
        result != ASPEM_DATA_OK && m->stop.status == ASPEM_ARM_OK && m->cpu.data_abort;
    AspemArmDataAccess access = {
        .virtual_address = address,
        .physical_address = physical & ~(width - 1u),
        .width = width,
        .value = value & mask,
        .fault_status = fault ? m->cpu.dfsr : 0,
        .fault_address = fault ? m->cpu.far : 0,
        .result = result,
        .stop_status = m->stop.status,
        .write = write,
        .user = user,
        .has_physical = mapped,
        .has_value = has_value,
        .has_fault = fault,
    };
    m->observe_access(m->access_opaque, &access);
}
static bool load(AspemArm* m, uint32_t address, unsigned width, bool user, uint32_t* value,
                 bool rotate) {
    user = user || (m->cpu.cpsr & 31u) == O_USR;
    if (!aligned(m, address, width)) {
        record_access(m, address, width, user, false, 0, false, 0, false, ASPEM_DATA_ALIGNMENT);
        return false;
    }
    uint32_t physical;
    if (!o_translate(m, address, false, false, user, &physical)) {
        record_access(m, address, width, user, false, 0, false, 0, false, ASPEM_DATA_TRANSLATION);
        return false;
    }
    if (!o_phys_read(m, physical & ~(width - 1u), width, value)) {
        if (m->stop.status == ASPEM_ARM_OK)
            o_fault(&m->cpu, address, 8, 0, false);
        record_access(m, address, width, user, false, physical, true, 0, false, ASPEM_DATA_BUS);
        return false;
    }
    if (m->observe_access)
        record_access(m, address, width, user, false, physical, true, *value, true, ASPEM_DATA_OK);
    if (m->observe_data)
        m->observe_data(m->observe_opaque, address & ~(width - 1u), physical & ~(width - 1u), width,
                        *value, false);
    if (rotate && width == 4)
        *value = o_ror(*value, (address & 3u) * 8u);
    return true;
}
bool o_load(AspemArm* m, uint32_t address, unsigned width, bool user, uint32_t* value) {
    return load(m, address, width, user, value, true);
}
bool o_load_multiple(AspemArm* m, uint32_t address, bool user, uint32_t* value) {
    /* ARM920T LDM and its Thumb forms transfer whole words, without LDR's
     * unaligned rotation. Preserve the original address for CP15.A and FAR. */
    return load(m, address, 4, user, value, false);
}
bool o_store(AspemArm* m, uint32_t address, unsigned width, bool user, uint32_t value) {
    user = user || (m->cpu.cpsr & 31u) == O_USR;
    if (!aligned(m, address, width)) {
        record_access(m, address, width, user, true, 0, false, value, true, ASPEM_DATA_ALIGNMENT);
        return false;
    }
    uint32_t physical;
    if (!o_translate(m, address, true, false, user, &physical)) {
        record_access(m, address, width, user, true, 0, false, value, true, ASPEM_DATA_TRANSLATION);
        return false;
    }
    if (!o_phys_write(m, physical & ~(width - 1u), width, value)) {
        if (m->stop.status == ASPEM_ARM_OK)
            o_fault(&m->cpu, address, 8, 0, false);
        record_access(m, address, width, user, true, physical, true, value, true, ASPEM_DATA_BUS);
        return false;
    }
    if (m->observe_access)
        record_access(m, address, width, user, true, physical, true, value, true, ASPEM_DATA_OK);
    if (m->observe_data)
        m->observe_data(m->observe_opaque, address & ~(width - 1u), physical & ~(width - 1u), width,
                        value, true);
    return true;
}
bool o_cp15(AspemArm* m, uint32_t op) {
    o_cpu* c = &m->cpu;
    if ((c->cpsr & 31u) == O_USR || ((op >> 21) & 7u))
        return false;
    bool read = (op & (1u << 20)) != 0;
    unsigned crn = (op >> 16) & 15u, rd = (op >> 12) & 15u;
    unsigned crm = op & 15u, op2 = (op >> 5) & 7u;
    uint32_t value = o_getr(c, rd);
    if (read) {
        /* ARM926EJ-S identity; no external TCM installed by this board. */
        if (crn == 0 && crm == 0 && op2 == 0)
            value = 0x41069265u;
        else if (crn == 0 && crm == 0 && op2 == 1)
            value = 0x01dd20d2u;
        else if (crn == 0 && crm == 0 && op2 == 2)
            value = 0;
        else if (crn == 1 && crm == 0 && op2 == 0)
            value = c->control;
        else if (crn == 2 && crm == 0 && op2 == 0)
            value = c->ttb;
        else if (crn == 3 && crm == 0 && op2 == 0)
            value = c->domain;
        else if (crn == 5 && crm == 0 && op2 <= 1)
            value = op2 ? c->ifsr : c->dfsr;
        else if (crn == 6 && crm == 0 && op2 == 0)
            value = c->far;
        else if (crn == 13 && crm == 0 && op2 == 0)
            value = c->pid;
        else if (crn == 10 && crm == 0 && op2 == 0)
            value = m->tlb.lockdown;
        else if (crn == 7 && (crm == 10 || crm == 14) && op2 == 3)
            value = O_Z; /* Test-and-clean: the functional model has no dirty cache. */
        else
            return false;
        if (rd == 15)
            c->cpsr = (c->cpsr & 0x0fffffffu) | (value & 0xf0000000u);
        else
            c->r[rd] = value;
        return true;
    }
    if (rd == 15)
        return false;
    if (crn == 1 && crm == 0 && op2 == 0) {
        if (value & 128u) {
            o_stop(m, ASPEM_ARM_UNSUPPORTED_ENDIAN, c->r[15], value);
            return true;
        }
        c->control = value | 0x78u;
    } else if (crn == 2 && crm == 0 && op2 == 0)
        c->ttb = value & 0xffffc000u;
    else if (crn == 3 && crm == 0 && op2 == 0)
        c->domain = value;
    else if (crn == 5 && crm == 0 && op2 <= 1) {
        if (op2)
            c->ifsr = value;
        else
            c->dfsr = value;
    } else if (crn == 6 && crm == 0 && op2 == 0)
        c->far = value;
    else if (crn == 13 && crm == 0 && op2 == 0)
        c->pid = value & 0xfe000000u;
    else if (crn == 10 && crm == 0 && op2 == 0) {
        m->tlb.lockdown = value & O_TLB_LOCKDOWN_MASK;
    } else if (crn == 7 && crm == 0 && op2 == 4)
        c->sleeping = !(m->irq || m->fiq);
    else if (crn == 7 &&
             ((crm == 5 && op2 <= 2) || (crm == 6 && op2 <= 2) || (crm == 7 && op2 == 0) ||
              (crm == 10 && (op2 == 1 || op2 == 2 || op2 == 4)) ||
              (crm == 14 && (op2 == 1 || op2 == 2)))) {
        /* Coherent functional memory: maintenance has no dirty data to flush. */
    } else if (crn == 8 && (crm == 5 || crm == 6 || crm == 7) && op2 <= 1) {
        /* ARM926EJ-S DDI0198E Table 2-19: all six architectural forms
         * act on the unified TLB, irrespective of which access populated
         * an entry. Rd is already the modified virtual address. */
        invalidate(m, op2 != 0, value);
    } else
        return false;
    return true;
}
