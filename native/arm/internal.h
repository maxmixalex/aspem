/* SPDX-License-Identifier: MIT */
#ifndef ASPEM_ARM_INTERNAL_H
#define ASPEM_ARM_INTERNAL_H
#include "aspem/arm926.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define O_N UINT32_C(0x80000000)
#define O_Z UINT32_C(0x40000000)
#define O_C UINT32_C(0x20000000)
#define O_V UINT32_C(0x10000000)
#define O_I 0x80u
#define O_F 0x40u
#define O_T 0x20u
#define O_USR 0x10u
#define O_FIQ 0x11u
#define O_IRQ 0x12u
#define O_SVC 0x13u
#define O_ABT 0x17u
#define O_UND 0x1bu
#define O_SYS 0x1fu
#define O_Q UINT32_C(0x08000000)
typedef struct {
    uint32_t r[16], cpsr;
    uint32_t usr[7], fiq[7], bank[4][2], spsr[5];
    uint32_t control, ttb, domain, dfsr, ifsr, far, pid;
    uint32_t next_pc;
    uint64_t instructions, exceptions;
    bool sleeping, data_abort, prefetch_abort;
} o_cpu;
typedef struct {
    uint32_t virtual_base, physical_base, mask;
    uint8_t ap, domain;
    bool valid, preserved;
} o_tlb_entry;
#define O_TLB_LOCKED 8u
#define O_TLB_NORMAL 64u
#define O_TLB_ENTRIES (O_TLB_LOCKED + O_TLB_NORMAL)
#define O_TLB_LOCKDOWN_MASK UINT32_C(0x1c000001)
typedef struct {
    o_tlb_entry entry[O_TLB_ENTRIES];
    uint32_t lockdown; /* ARM926: victim[28:26], preserve[0]. */
    unsigned next_victim;
} o_tlb;
/* Host lookup hints only. Exact MVA tags and invalidation on guest-bank
 * mutation preserve the reference scan's priority for overlapping entries. */
typedef struct {
    uint32_t virtual_page;
    uint8_t index;
    bool valid;
} o_tlb_hint;
#define O_TRANSLATIONS 64u
struct AspemArm {
    o_cpu cpu;
    o_tlb_hint translations[2][O_TRANSLATIONS];
    o_tlb tlb;
    AspemArmBus bus;
    AspemArmStop stop;
    bool irq, fiq;
    /* Optional host-only observer, installed only for a bounded debug run.
     * It is never serialized or copied to a machine fork. */
    void (*observe_data)(void* opaque, uint32_t va, uint32_t pa, unsigned width, uint32_t value,
                         bool write);
    void* observe_opaque;
    void (*observe_access)(void* opaque, const AspemArmDataAccess* access);
    void* access_opaque;
    void (*observe_fetch)(void* opaque, uint32_t pc, uint32_t physical, unsigned width,
                          uint32_t opcode, uint32_t cpsr);
    void* fetch_opaque;
};
void o_zero(void* p, size_t size);
void o_copy(void* dst, const void* src, size_t size);
void o_stop(AspemArm* m, AspemArmStatus status, uint32_t address, uint32_t detail);
uint32_t o_ror(uint32_t n, unsigned amount);
void o_cpu_reset(o_cpu* c);
bool o_mode_valid(uint32_t mode);
void o_set_cpsr(o_cpu* c, uint32_t value);
uint32_t* o_spsr(o_cpu* c);
void o_exception(o_cpu* c, unsigned mode, uint32_t vector, uint32_t link);
void o_undefined(o_cpu* c);
void o_cpu_step(AspemArm* m);
/* Full-checkpoint dispatcher retained for test/reference comparison. */
void o_cpu_step_reference(AspemArm* m);
uint32_t o_getr(const o_cpu* c, unsigned r);
void o_putr(o_cpu* c, unsigned r, uint32_t value);
uint32_t o_get_user(const o_cpu* c, unsigned r);
void o_put_user(o_cpu* c, unsigned r, uint32_t value);
bool o_condition(const o_cpu* c, unsigned condition);
void o_nz(o_cpu* c, uint32_t value);
uint32_t o_add(o_cpu* c, uint32_t a, uint32_t b, unsigned carry, bool flags);
uint32_t o_shift(uint32_t value, unsigned kind, unsigned amount, bool immediate, bool* carry);
void o_thumb(AspemArm* m, uint16_t op);
bool o_cp15(AspemArm* m, uint32_t op);

bool o_phys_read(AspemArm* m, uint32_t address, unsigned width, uint32_t* value);
bool o_phys_write(AspemArm* m, uint32_t address, unsigned width, uint32_t value);
bool o_translate_reference(AspemArm* m, uint32_t address, bool write, bool fetch, bool user,
                           uint32_t* physical);
bool o_translate(AspemArm* m, uint32_t address, bool write, bool fetch, bool user,
                 uint32_t* physical);
bool o_load(AspemArm* m, uint32_t address, unsigned width, bool user, uint32_t* value);
bool o_load_multiple(AspemArm* m, uint32_t address, bool user, uint32_t* value);
bool o_store(AspemArm* m, uint32_t address, unsigned width, bool user, uint32_t value);
void o_fault(o_cpu* c, uint32_t address, unsigned status, unsigned domain, bool fetch);

#endif
