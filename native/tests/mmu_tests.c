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
static void test_cpu_state_codec(AspemArm* source, Memory* memory) {
    size_t size = aspem_arm_state_size();
    check(size == 1424, "CPU v1 canonical component size");
    uint8_t* bytes = malloc(size);
    uint8_t* after = malloc(size);
    uint8_t* bad = malloc(size);
    check(bytes && after && bad, "CPU state test buffers");

    /* Preserve a live locked translation after the backing table changes.
     * Banked registers and exception state must not be inferred from CPSR. */
    memory->first[2] = 0x00700c12;
    cp15(source, 10, 0, 0, 0x08000001);
    check(translate_address(source, 0x200124, false) == 0x700124, "codec locked translation");
    memory->first[2] = 0x00800c12;
    source->cpu.usr[2] = 0x11223344;
    source->cpu.fiq[4] = 0x55667788;
    source->cpu.bank[2][1] = 0x99aabbcc;
    source->cpu.spsr[1] = 0x60000013;
    source->cpu.instructions = UINT64_C(0x100000002);
    source->cpu.exceptions = UINT64_C(0x200000003);
    source->cpu.sleeping = true;
    source->stop = (AspemArmStop){ASPEM_ARM_BUS_ERROR, 0x1234, 0xabcd, 0x4567, 9};
    source->fiq = true;
    check(aspem_arm_save_state(source, bytes, size), "serialize CPU component");
    check(!memcmp(bytes, "ASPCPU", 6) && bytes[8] == 1 && bytes[12] == 0x90 && bytes[13] == 5 &&
              bytes[14] == 0 && bytes[15] == 0,
          "explicit LE header");
    Memory destination_memory = *memory;
    AspemArm* dest = aspem_arm_create((AspemArmBus){&destination_memory, read_bus, write_bus});
    check(dest != NULL, "independent CPU construction");
    check(aspem_arm_load_state(dest, bytes, size), "decode CPU component");
    check(dest->bus.context == &destination_memory && dest->bus.read == read_bus &&
              dest->bus.write == write_bus,
          "destination bus retained");
    check(aspem_arm_save_state(dest, after, size) && !memcmp(bytes, after, size),
          "canonical byte-for-byte round trip");
    check(dest->cpu.usr[2] == 0x11223344 && dest->cpu.fiq[4] == 0x55667788 &&
              dest->cpu.bank[2][1] == 0x99aabbcc && dest->cpu.spsr[1] == 0x60000013,
          "banked registers and SPSR restored");
    check(dest->stop.status == ASPEM_ARM_BUS_ERROR && dest->cpu.sleeping && dest->fiq,
          "CPU stop and sleep state restored");
    check(translate_address(dest, 0x200124, true) == 0x700124,
          "locked TLB survives fresh CPU load despite changed page table");

    const size_t invalid_offsets[] = {0, 8, 12, 80, 240, 244, 264, 268, 272 + 12};
    for (unsigned i = 0; i < sizeof(invalid_offsets) / sizeof(invalid_offsets[0]); ++i) {
        size_t off = invalid_offsets[i];
        memcpy(bad, bytes, size);
        /* 0x1f (SYS) is a valid mode, so corrupt CPSR to mode zero. */
        memset(bad + off, off == 80 ? 0 : 0xff, 4);
        check(!aspem_arm_load_state(dest, bad, size), "reject malformed component");
        check(aspem_arm_save_state(dest, after, size) && !memcmp(bytes, after, size),
              "malformed component leaves CPU unchanged");
    }
    check(!aspem_arm_load_state(dest, bytes, size - 1), "reject truncated component");
    check(!aspem_arm_load_state(dest, bytes, size + 1), "reject trailing component bytes");
    check(!aspem_arm_save_state(dest, after, size - 1), "reject short output");
    /* Resume actual guest instructions in two independently constructed CPUs.
     * Host translation hints may differ; the architectural component must not. */
    aspem_arm_reset(source, 0x4000, false, false);
    memory->first[0] = 0xe3a00007;
    memory->first[1] = 0xe2800008;
    memory->first[2] = 0xeafffffe;
    destination_memory = *memory;
    check(aspem_arm_step(source), "initial guest instruction");
    check(aspem_arm_save_state(source, bytes, size) && aspem_arm_load_state(dest, bytes, size),
          "load executable CPU component into independent bus");
    for (unsigned i = 0; i < 10; ++i)
        check(aspem_arm_step(source) && aspem_arm_step(dest), "independent CPU continuation");
    check(dest->cpu.r[0] == 15 && aspem_arm_save_state(source, bytes, size) &&
              aspem_arm_save_state(dest, after, size) && !memcmp(bytes, after, size),
          "identical canonical CPU state after continuation");
    aspem_arm_destroy(dest);
    free(bytes);
    free(after);
    free(bad);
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
    test_cpu_state_codec(m, &memory);
    aspem_arm_destroy(m);
    puts("PASS: unified TLB, eight-slot lockdown, victim wrap and six maintenance forms");
    return 0;
}
