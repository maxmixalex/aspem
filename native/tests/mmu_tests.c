/* SPDX-License-Identifier: MIT
 * Architectural MMU contracts for the ARM926 unified TLB.
 */
#include "internal.h"
#include <stdio.h>

typedef struct {
    uint32_t first[4096];
} Memory;
static bool read_bus(void* opaque, uint32_t address, unsigned width, uint32_t* value) {
    const Memory* memory = opaque;
    if (width != 4 || address < 0x4000 || address >= 0x8000 || (address & 3))
        return false;
    *value = memory->first[(address - 0x4000) / 4];
    return true;
}
static bool write_bus(void* opaque, uint32_t address, unsigned width, uint32_t value) {
    (void)opaque;
    (void)address;
    (void)width;
    (void)value;
    return false;
}
static void check(bool ok, const char* message) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}
static void cp15(AspemArm* m, unsigned crn, unsigned crm, unsigned op2, uint32_t value) {
    m->cpu.r[0] = value;
    check(o_cp15(m, 0xee000f10u | crn << 16 | op2 << 5 | crm), "CP15 write");
}
static uint32_t cp15_read(AspemArm* m, unsigned crn, unsigned crm, unsigned op2) {
    check(o_cp15(m, 0xee100f10u | crn << 16 | op2 << 5 | crm), "CP15 read");
    return m->cpu.r[0];
}
static uint32_t translate_address(AspemArm* m, uint32_t va, bool fetch) {
    uint32_t pa = 0;
    check(o_translate(m, va, false, fetch, false, &pa), "translation");
    return pa;
}
int main(void) {
    Memory memory = {0};
    AspemArm* m = aspem_arm_create((AspemArmBus){&memory, read_bus, write_bus});
    check(m != NULL, "core creation");
    cp15(m, 2, 0, 0, 0x4000);
    cp15(m, 3, 0, 0, 3);
    cp15(m, 1, 0, 0, 0x79);
    memory.first[1] = 0x00300c12;
    check(translate_address(m, 0x100123, false) == 0x300123, "first data walk");
    memory.first[1] = 0x00400c12;
    check(translate_address(m, 0x100123, true) == 0x300123,
          "instruction fetch uses the same cached translation");
    cp15(m, 8, 7, 1, 0x100000);
    check(translate_address(m, 0x100123, true) == 0x400123, "unified MVA invalidate");
    cp15(m, 8, 5, 1, 0x100000);
    cp15(m, 10, 0, 0, 0x1c000001);
    check(translate_address(m, 0x100123, false) == 0x400123, "locked translation");
    check(cp15_read(m, 10, 0, 0) == 1, "victim wraps after slot seven");
    cp15(m, 10, 0, 0, 0);
    memory.first[1] = 0x00500c12;
    for (unsigned crm = 5; crm <= 7; crm++) {
        cp15(m, 8, crm, 0, 0);
        check(translate_address(m, 0x100123, true) == 0x400123,
              "all-invalidate preserves locked entry");
    }
    cp15(m, 8, 6, 1, 0x100000);
    check(translate_address(m, 0x100123, true) == 0x500123, "single invalidates locked entry");
    for (unsigned crm = 5; crm <= 7; crm++) {
        memory.first[1] += 0x100000;
        cp15(m, 8, crm, 1, 0x100000);
        check(translate_address(m, 0x100123, false) == ((memory.first[1] & 0xfff00000u) | 0x123u),
              "all MVA forms invalidate unified entry");
    }
    aspem_arm_destroy(m);
    puts("PASS: unified TLB, eight-slot lockdown, victim wrap and six maintenance forms");
    return 0;
}
