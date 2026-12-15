/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"
#include "../arm/internal.h"
#include "device_state.h"
#include "hw/audio/stmp3770_audio.h"
#include "hw/block/stmp3770_gpmi.h"
#include "hw/i2c/stmp3770_i2c.h"
#include "hw/rtc/stmp3770_rtc.h"

typedef struct {
    uint64_t time[32];
    unsigned id[32], count;
} Events;
typedef struct {
    Events* events;
    unsigned id;
} Sink;
typedef struct {
    NativeMachine* m;
    Events events;
    Sink sinks[4];
    QEMUTimer *first, *second;
    ptimer_state *fractional, *gated;
} Fixture;

static void check(bool ok, const char* message) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}
static void record(void* opaque) {
    Sink* s = opaque;
    Events* e = s->events;
    check(e->count < ARRAY_SIZE(e->id), "bounded event count");
    e->time[e->count] = (uint64_t)qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    e->id[e->count++] = s->id;
}
static void init(Fixture* f) {
    memset(f, 0, sizeof(*f));
    f->m = calloc(1, sizeof(*f->m));
    check(f->m != NULL, "machine state allocation");
    f->m->next_deadline = UINT64_MAX;
    for (unsigned i = 0; i < ARRAY_SIZE(f->sinks); ++i)
        f->sinks[i] = (Sink){&f->events, i};
    native_enter(f->m);
    f->first = timer_new_ns(0, record, &f->sinks[0]);
    f->second = timer_new_ns(0, record, &f->sinks[1]);
    f->second->always_on = true;
    f->fractional = ptimer_init(record, &f->sinks[2], PTIMER_POLICY_LEGACY);
    f->gated = ptimer_init(record, &f->sinks[3], PTIMER_POLICY_LEGACY);
    native_leave(f->m);
}
static void advance(Fixture* f, uint64_t target) {
    native_enter(f->m);
    native_advance(f->m, target);
    native_leave(f->m);
}
static void destroy(Fixture* f) {
    native_enter(f->m);
    while (f->m->ptimers)
        ptimer_free(f->m->ptimers);
    while (f->m->timers)
        timer_free(f->m->timers);
    native_leave(f->m);
    free(f->m);
}
static void test_passive_system_inspector(void) {
    NativeMachine* m = aspem_machine_create(NULL);
    check(m != NULL, "inspection fixture");
    o_cpu* cpu = &m->cpu->cpu;
    cpu->r[8] = 0x88;
    cpu->r[13] = 0x1300;
    cpu->r[14] = 0x1400;
    *o_spsr(cpu) = 0x60000010;
    o_set_cpsr(cpu, O_FIQ | O_I | O_F);
    cpu->r[8] = 0xf8;
    cpu->r[13] = 0xf13;
    cpu->r[14] = 0xf14;
    *o_spsr(cpu) = 0x10;
    AspemDebugCpu view;
    check(aspem_machine_inspect_cpu(m, &view), "inspect all CPU banks");
    check(view.banks[1].r8_r14[0] == 0xf8 && view.banks[1].r8_r14[5] == 0xf13 &&
              view.banks[1].spsr == 0x10 && view.banks[3].r8_r14[0] == 0x88 &&
              view.banks[3].r8_r14[5] == 0x1300 && view.banks[3].spsr == 0x60000010 &&
              !view.banks[0].has_spsr,
          "live FIQ and inactive SVC banks plus shared USR register semantics");
    cpu->control |= 1u;
    cpu->ttb = 0x4000;
    cpu->domain = 1; // domain 0 client
    cpu->pid = 0x04000000;
    check(aspem_machine_write(m, 0x4000 + 0x40 * 4, 4, 0x00100412), "FCSE/AP1 section");
    AspemDebugTranslation t;
    check(aspem_machine_inspect_translation(m, 0x123, 0, false, &t) &&
              t.status == ASPEM_TRANSLATION_OK && t.source == ASPEM_TRANSLATION_WALK &&
              t.mva == 0x04000123 && t.physical == 0x00100123,
          "FCSE-aware passive privileged translation");
    check(aspem_machine_inspect_translation(m, 0x123, 1, true, &t) &&
              t.status == ASPEM_TRANSLATION_FAULT && t.fault_status == 13,
          "user protection fault reported without entry");
    check(aspem_machine_inspect_cpu(m, &view) && view.tlb_count == 0,
          "inspection did not fill TLB");
    uint32_t pa = 0;
    check(o_translate(m->cpu, 0x123, false, false, false, &pa), "populate real cached translation");
    check(aspem_machine_write(m, 0x4000 + 0x40 * 4, 4, 0x00200412), "change backing descriptor");
    check(aspem_machine_inspect_translation(m, 0x123, 0, false, &t) &&
              t.source == ASPEM_TRANSLATION_TLB && t.physical == 0x00100123 && t.tlb_slot >= 0,
          "live cached mapping wins over changed descriptor");
    check(aspem_machine_inspect_cpu(m, &view) && view.tlb_count == 1 &&
              view.tlb[0].physical_base == 0x00100000 && view.tlb[0].ap == 1,
          "inspect exact valid TLB entry");
    cpu->ttb = 0x80080000;
    check(aspem_machine_inspect_translation(m, 0x10000123, 2, false, &t) &&
              t.status == ASPEM_TRANSLATION_TABLE_UNAVAILABLE && t.table_address == 0x80080400,
          "MMIO page table is unavailable, not a fabricated guest fault");
    cpu->ttb = 0x4000;
    check(aspem_machine_inspect_translation(m, 0x10000123, 2, false, &t) &&
              t.status == ASPEM_TRANSLATION_FAULT && t.fault_status == 5,
          "actual invalid descriptor reported as fault");
    const size_t length = aspem_machine_snapshot_size(m);
    uint8_t* before = malloc(length);
    uint8_t* after = malloc(length);
    check(before && after && aspem_machine_snapshot_save(m, before, length),
          "save passive baseline");
    AspemDebugDevice devices[40];
    check(aspem_machine_inspect_devices(m, devices, ARRAY_SIZE(devices)) == 27,
          "inventory of every realized peripheral");
    unsigned supported = 0;
    for (unsigned i = 0; i < 27; ++i) {
        AspemDebugField fields[64];
        size_t n = aspem_machine_inspect_fields(m, devices[i].base, fields, ARRAY_SIZE(fields));
        check(n <= ARRAY_SIZE(fields), "bounded peripheral field count");
        supported += n != 0;
        for (size_t j = 0; j < n; ++j)
            check(fields[j].name && fields[j].name[0], "named diagnostic field");
    }
    check(supported == 8, "eight passive peripheral views");
    check(aspem_machine_inspect_cpu(m, &view) &&
              aspem_machine_inspect_translation(m, 0x10000123, 2, false, &t) &&
              aspem_machine_snapshot_save(m, after, length) && !memcmp(before, after, length),
          "all inspector operations leave canonical machine state byte-identical");
    free(before);
    free(after);
    aspem_machine_destroy(m);
}
static void test_soc_scheduler(void) {
    NativeMachine* a = aspem_machine_create(NULL);
    check(a != NULL, "realized SoC scheduler fixture");
    const uint8_t loop[] = {0xfe, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(a, loop, sizeof(loop), 0), "load synthetic ARM loop");
    check(aspem_machine_write(a, 0x8005c008, 4, 0xc0000000), "enable RTC");
    check(aspem_machine_advance(a, 3200123), "advance realized SoC");
    NativeMachine* b = aspem_machine_fork(a);
    check(b != NULL, "fork realized topology and matching device states");
    size_t size = native_scheduler_state_size(a);
    uint8_t* state = malloc(size);
    uint8_t* other = malloc(size);
    check(size && state && other, "real SoC component buffers");
    check(native_scheduler_save(a, state, size) && native_scheduler_load(b, state, size),
          "real SoC scheduler codec");
    check(native_scheduler_save(b, other, size) && !memcmp(state, other, size),
          "real SoC timer topology roundtrip");
    for (unsigned i = 0; i < 4; ++i) {
        check(aspem_machine_advance(a, 1000123) && aspem_machine_advance(b, 1000123),
              "continue real SoC events");
        check(native_scheduler_save(a, state, size) && native_scheduler_save(b, other, size) &&
                  !memcmp(state, other, size),
              "real SoC scheduler continuation");
    }
    uint32_t va = 0, vb = 0;
    check(aspem_machine_read(a, 0x8005c020, 4, &va) && aspem_machine_read(b, 0x8005c020, 4, &vb) &&
              va == vb,
          "RTC callback state matches after continuation");
    free(state);
    free(other);
    aspem_machine_destroy(a);
    aspem_machine_destroy(b);
}
static void test_memory_and_rtc_components(void) {
    AspemMachineConfig config = {.dram_bytes = 1024 * 1024};
    NativeMachine* a = aspem_machine_create(&config);
    NativeMachine* b = aspem_machine_create(&config);
    check(a && b, "independent machine realization");
    const uint8_t loop[] = {0xfe, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(a, loop, sizeof(loop), 0) &&
              aspem_machine_load_sram(b, loop, sizeof(loop), 0),
          "boot both synthetic machines");
    check(aspem_machine_write(a, 0x100, 4, 0xaabbccdd), "SRAM fixture");
    a->dram[987654] = 0xc3;
    a->dflpt_mpte[3] ^= 0x20;
    check(aspem_machine_write(a, 0x8005c008, 4, 0xc0000000), "enable RTC");
    check(aspem_machine_advance(a, 3000000), "refresh RTC");
    check(aspem_machine_write(a, 0x8005c070, 4, 0x12345678), "queue RTC write");
    check(aspem_machine_advance(a, 125000), "partial RTC copy");
    size_t memsize = native_memory_state_size(a), schedsize = native_scheduler_state_size(a);
    size_t rtcsize = stmp3770_rtc_state_size();
    uint8_t *mem = malloc(memsize), *sched = malloc(schedsize), *rtc = malloc(rtcsize);
    uint8_t* readback = malloc(memsize);
    check(mem && sched && rtc && readback && rtcsize == 128, "component buffers");
    check(native_memory_save(a, mem, memsize) && native_scheduler_save(a, sched, schedsize) &&
              stmp3770_rtc_save_state(STMP3770_RTC(a->rtc), rtc, rtcsize),
          "save components");
    check(native_memory_load(b, mem, memsize) &&
              stmp3770_rtc_load_state(STMP3770_RTC(b->rtc), rtc, rtcsize) &&
              native_scheduler_load(b, sched, schedsize),
          "restore into independent SoC");
    check(native_memory_save(b, readback, memsize) && !memcmp(mem, readback, memsize),
          "identical SRAM/DRAM/DFLPT bytes");
    uint32_t value = 0;
    check(aspem_machine_read(b, 0x100, 4, &value) && value == 0xaabbccdd, "restored physical SRAM");
    check(b->dram[987654] == 0xc3 && b->dflpt_mpte[3] == a->dflpt_mpte[3],
          "restored DRAM and default page table");
    mem[20] ^= 1;
    check(!native_memory_load(b, mem, memsize), "reject incompatible DRAM size");
    mem[20] ^= 1;
    check(native_memory_save(b, readback, memsize) && !memcmp(mem, readback, memsize),
          "invalid memory component unchanged");
    check(!native_memory_load(b, mem, memsize - 1), "truncated memory component");
    rtc[124] = 255;
    check(!stmp3770_rtc_load_state(STMP3770_RTC(b->rtc), rtc, rtcsize),
          "reject invalid RTC copy index");
    rtc[124] = 1;
    check(stmp3770_rtc_save_state(STMP3770_RTC(b->rtc), readback, rtcsize) &&
              !memcmp(rtc, readback, rtcsize),
          "invalid RTC component unchanged");
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t delta = i == 0 ? 249999 : 1;
        check(aspem_machine_advance(a, delta) && aspem_machine_advance(b, delta),
              "continue partially completed RTC event");
        check(stmp3770_rtc_save_state(STMP3770_RTC(a->rtc), rtc, rtcsize) &&
                  stmp3770_rtc_save_state(STMP3770_RTC(b->rtc), readback, rtcsize) &&
                  !memcmp(rtc, readback, rtcsize),
              "identical RTC continuation");
    }
    check(aspem_machine_read(b, 0x8005c010, 4, &value) && !(value & (2u << 8)),
          "RTC copy retired on restored deadline");
    b->dram[987654] = 0;
    check(a->dram[987654] == 0xc3, "memory remains independent");
    free(readback);
    free(rtc);
    free(sched);
    free(mem);
    aspem_machine_destroy(b);
    aspem_machine_destroy(a);
}
static void wr(NativeMachine* m, uint32_t address, uint32_t value) {
    check(aspem_machine_write(m, address, 4, value), "device fixture write");
}
static uint32_t rd(NativeMachine* m, uint32_t address) {
    uint32_t value = 0;
    check(aspem_machine_read(m, address, 4, &value), "device fixture read");
    return value;
}
static void compare_device_components(NativeMachine* a, NativeMachine* b) {
    check(a->device_count == b->device_count, "same realized device topology");
    for (unsigned i = 0; i < a->device_count; ++i) {
        DeviceState* src = a->devices[i];
        DeviceState* dst = b->devices[i];
        size_t size = native_device_state_size(src);
        if (!size || src->type->state_blob_count)
            continue;
        uint8_t* one = malloc(size);
        uint8_t* two = malloc(size);
        check(one && two, "device comparison buffers");
        check(native_device_save_state(src, one, size) &&
                  native_device_save_state(dst, two, size) && !memcmp(one, two, size),
              src->type->name);
        free(one);
        free(two);
    }
}
static void test_portable_device_components(void) {
    NativeMachine* a = aspem_machine_create(NULL);
    NativeMachine* b = aspem_machine_create(NULL);
    check(a && b, "independent device topology");
    const uint32_t tim = 0x80068000, clk = 0x80040000, pwm = 0x80064000;
    const uint32_t icoll = 0x80000000;
    /* Freeze partially elapsed TIMROT and PWM periods with pending
     * PWM divisor update, and ICOLL in its first arbitration stage. */
    wr(a, tim + 8, 0xc0000000);
    wr(a, tim + 0x20, 0x88);
    wr(a, tim + 0x30, 4);
    check(aspem_machine_advance(a, 50000), "partial TIMROT");
    wr(a, tim + 4, 0x40000000);
    wr(a, 0x80018140, 0);
    wr(a, clk + 0x58, 1u << 29);
    wr(a, pwm + 8, 0xc0000000);
    wr(a, pwm + 0x10, 0x00010000);
    wr(a, pwm + 0x20, 0x004b0003);
    wr(a, pwm + 4, 1);
    check(aspem_machine_advance(a, 500), "partial PWM");
    wr(a, pwm + 0x20, 0x000b0003);
    wr(a, clk + 0x54, 1u << 29);
    wr(a, icoll + 0x28, 0xc0000000);
    wr(a, icoll + 0x60, 0x900);
    check(aspem_machine_advance(a, 25), "partial ICOLL");
    wr(a, icoll + 0x24, 1u << 30);
    /* Non-default serial configuration and a pending UART byte. */
    wr(a, 0x8006c008, 0xc0000000);
    wr(a, 0x8006c030, 0x00032c70);
    wr(a, 0x8006c020, 0x00000381);
    check(aspem_machine_write(a, 0x8006c060, 1, 0x53), "pending UART byte");
    wr(a, 0x80010008, 0xc0000000);
    wr(a, 0x80010070, 0x13572468);
    wr(a, 0x80034008, 0xc0000000);
    wr(a, 0x80034070, 0xaabbccdd);

    unsigned supported = 0;
    for (unsigned i = 0; i < a->device_count; ++i) {
        DeviceState* src = a->devices[i];
        DeviceState* dst = b->devices[i];
        size_t size = native_device_state_size(src);
        if (!size || src->type->state_blob_count)
            continue;
        ++supported;
        uint8_t* state = malloc(size);
        uint8_t* readback = malloc(size);
        check(state && readback, "device component buffers");
        check(native_device_save_state(src, state, size) &&
                  native_device_load_state(dst, state, size),
              src->type->name);
        check(native_device_save_state(dst, readback, size) && !memcmp(state, readback, size),
              "device canonical roundtrip");
        check(dst->owner == b && dst->type == src->type && dst->region != src->region,
              "destination topology preserved");
        const size_t bad[] = {0, 8, 12, 16, 20, 24, 28};
        for (unsigned j = 0; j < ARRAY_SIZE(bad); ++j) {
            state[bad[j]] ^= 1;
            check(!native_device_load_state(dst, state, size), "reject incompatible device header");
            state[bad[j]] ^= 1;
        }
        check(!native_device_load_state(dst, state, size - 1), "reject truncated component");
        size_t field_offset = 32;
        for (size_t j = 0; j < src->type->state_field_count; ++j) {
            const NativeStateField* f = &src->type->state_fields[j];
            if (f->kind == NS_BOOL) {
                uint8_t original = state[field_offset];
                state[field_offset] = 2;
                check(!native_device_load_state(dst, state, size), "reject invalid guest Boolean");
                state[field_offset] = original;
                break;
            }
            size_t width = f->kind == NS_U64   ? 8
                           : f->kind == NS_U32 ? 4
                           : f->kind == NS_U16 ? 2
                                               : 1;
            field_offset += f->count * width;
        }
        if (dst->bank_count && dst->banks[dst->bank_count - 1].count) {
            uint8_t last = state[size - 1];
            state[size - 1] = 2;
            check(!native_device_load_state(dst, state, size), "reject nonboolean input level");
            state[size - 1] = last;
        }
        check(native_device_save_state(dst, readback, size) && !memcmp(state, readback, size),
              "rejected decode leaves fields unchanged");
        free(state);
        free(readback);
    }
    check(supported == 25, "25 fixed-field device instances");
    size_t size = native_scheduler_state_size(a);
    uint8_t* state = malloc(size);
    uint8_t rtc[128];
    check(state && native_scheduler_save(a, state, size) && native_scheduler_load(b, state, size) &&
              stmp3770_rtc_save_state(STMP3770_RTC(a->rtc), rtc, sizeof(rtc)) &&
              stmp3770_rtc_load_state(STMP3770_RTC(b->rtc), rtc, sizeof(rtc)),
          "coordinate device and scheduler components");
    free(state);
    compare_device_components(a, b);
    NativeMachine* branch = aspem_machine_fork(a);
    check(branch != NULL, "fork using the same field declarations");
    compare_device_components(a, branch);
    aspem_machine_destroy(branch);
    /* Resume each independent machine from its restored event state. */
    for (unsigned i = 0; i < 2; ++i) {
        NativeMachine* m = i == 0 ? a : b;
        wr(m, icoll + 0x28, 1u << 30);
        check(aspem_machine_advance(m, 58), "before ICOLL arbitration");
        check(!(rd(m, icoll + 0x170) & 0x10000), "no early ICOLL pending");
        check(aspem_machine_advance(m, 1), "ICOLL deadline");
        check(rd(m, icoll + 0x170) & 0x10000, "restored ICOLL pending");
        wr(m, tim + 8, 0x40000000);
        wr(m, clk + 0x58, 1u << 29);
        check(aspem_machine_advance(m, 833), "before PWM edge");
        check(rd(m, 0x80018520) & 1, "preserved PWM output before edge");
        check(aspem_machine_advance(m, 1), "PWM edge");
        check(!(rd(m, 0x80018520) & 1), "restored PWM falling edge");
        check(aspem_machine_advance(m, 74166), "TIMROT deadline");
        check(rd(m, tim + 0x20) & 0x8000, "restored TIMROT interrupt");
        check(rd(m, 0x8006c060) == 0x53, "restored UART event");
        check(rd(m, 0x80010070) == 0x13572468 && rd(m, 0x80034070) == 0xaabbccdd,
              "both SSP instances preserved independently");
    }
    compare_device_components(a, b);
    aspem_machine_destroy(b);
    aspem_machine_destroy(a);
}
static void nand_send(NativeMachine* m, const uint8_t* bytes, unsigned size, unsigned address) {
    for (unsigned i = 0; i < size; ++i)
        check(aspem_machine_write(m, 0x8000c0a0, 1, bytes[i]), "NAND FIFO write");
    wr(m, 0x8000c000, (1u << 29) | (1u << 23) | (address << 17) | (1u << 16) | size);
}
static void nand_command(NativeMachine* m, uint8_t command) {
    nand_send(m, &command, 1, 1);
}
static void nand_row(NativeMachine* m, uint8_t command, uint16_t row) {
    uint8_t addr[5] = {command, 0, 0, (uint8_t)row, (uint8_t)(row >> 8)};
    nand_send(m, addr, sizeof(addr), 1);
}
static void test_gpmi_portable_component(void) {
    AspemMachineConfig config = {.nand_profile = "h27u1g8f2b-cs0"};
    NativeMachine* a = aspem_machine_create(&config);
    NativeMachine* b = aspem_machine_create(&config);
    check(a && b, "independent GPMI instances");
    STMP3770GPMIState* ga = STMP3770_GPMI(a->gpmi);
    STMP3770GPMIState* gb = STMP3770_GPMI(b->gpmi);
    wr(a, 0x8000c000, 1u << 23);
    const uint8_t first[] = {0x31, 0x42, 0x53, 0x64};
    const uint8_t second[] = {0xa1, 0xb2, 0xc3, 0xd4};
    nand_row(a, 0x80, 0);
    nand_send(a, first, sizeof(first), 0);
    nand_command(a, 0x10);
    check(aspem_machine_advance(a, 200000), "NAND program completes");
    check(!memcmp(ga->storage, first, sizeof(first)), "program committed NAND page");
    nand_row(a, 0x80, 1);
    nand_send(a, second, sizeof(second), 0);
    check(ga->storage[ga->page_size] == 0xff && ga->page_buf[0] == second[0],
          "second page awaiting program confirm");

    for (unsigned i = 0; i < 64; ++i)
        check(aspem_machine_write(a, 0x8000c0a0, 1, i), "fill GPMI FIFO");
    size_t size = native_device_state_size(a->gpmi);
    uint8_t* saved = malloc(size);
    check(size > ga->storage_size && saved, "GPMI media component buffer");
    check(native_device_save_state(a->gpmi, saved, size), "encode GPMI media and command state");
    size_t media_offset = size - (size_t)ga->storage_size - ga->page_buf_size - 8;
    check(ldl_le_p(saved + media_offset) == ga->storage_size, "bounded NAND media length prefix");
    saved[media_offset] ^= 1;
    check(!native_device_load_state(b->gpmi, saved, size) && gb->storage[0] == 0xff,
          "reject malformed media length without modifying target");
    saved[media_offset] ^= 1;
    /* Storage layout is the first scalar field after the device header. */
    saved[32] ^= 1;
    check(!native_device_load_state(b->gpmi, saved, size) && gb->storage[0] == 0xff,
          "reject incompatible NAND geometry/layout");
    saved[32] ^= 1;
    check(!native_device_load_state(b->gpmi, saved, size - 1), "reject truncated NAND component");
    check(native_device_load_state(b->gpmi, saved, size), "decode independent GPMI media");
    check(gb->storage != ga->storage && gb->page_buf != ga->page_buf &&
              !memcmp(gb->storage, ga->storage, (size_t)ga->storage_size) &&
              !memcmp(gb->page_buf, ga->page_buf, ga->page_buf_size),
          "exact NAND media and pending page contents");
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t one = 0, two = 0;
        check(aspem_machine_read(a, 0x8000c0a0, 1, &one) &&
                  aspem_machine_read(b, 0x8000c0a0, 1, &two) && one == i && two == i,
              "restore full 64-byte DATA FIFO");
    }
    nand_command(a, 0x10);
    check(aspem_machine_advance(a, 200000), "NAND program completes");
    check(!memcmp(ga->storage + ga->page_size, second, sizeof(second)) &&
              gb->storage[gb->page_size] == 0xff,
          "source confirm does not affect restored NAND");
    nand_command(b, 0x10);
    check(aspem_machine_advance(b, 200000), "restored NAND program completes");
    check(!memcmp(gb->storage + gb->page_size, second, sizeof(second)),
          "restored pending program commits correctly");
    nand_row(b, 0, 1);
    nand_command(b, 0x30);
    check(aspem_machine_advance(b, 25000), "NAND read completes");
    wr(b, 0x8000c000, (1u << 29) | (1u << 23) | (1u << 24) | sizeof(second));
    for (unsigned i = 0; i < sizeof(second); ++i) {
        uint32_t v = 0;
        check(aspem_machine_read(b, 0x8000c0a0, 1, &v) && v == second[i],
              "guest NAND readback after portable restore");
    }
    /* Capture the array controller after PROGRAM CONFIRM, with its own
     * timer running and status polling enabled, rather than only a
     * prepared-but-unconfirmed page buffer. */
    const uint8_t pending[] = {0x61, 0x72, 0x83, 0x94};
    nand_row(a, 0x80, 2);
    nand_send(a, pending, sizeof(pending), 0);
    nand_command(a, 0x10);
    check(aspem_machine_advance(a, 75001), "partial NAND program time");
    nand_command(a, 0x70);
    check(ga->nand_operation == NAND_OP_PROGRAM && ga->nand_status == 0x80 &&
              ga->storage[2 * ga->page_size] == 0xff,
          "active program before state capture");
    check(native_device_save_state(a->gpmi, saved, size), "encode active NAND program");
    size_t scheduler_size = native_scheduler_state_size(a);
    uint8_t* scheduler = malloc(scheduler_size);
    check(scheduler && native_scheduler_save(a, scheduler, scheduler_size) &&
              native_device_load_state(b->gpmi, saved, size) &&
              native_scheduler_load(b, scheduler, scheduler_size),
          "restore active NAND operation and pending deadline");
    check(gb->nand_operation == NAND_OP_PROGRAM && gb->nand_status_mode &&
              gb->nand_status == 0x80 && gb->storage[2 * gb->page_size] == 0xff,
          "busy operation, poll mode and uncommitted medium restored");
    free(scheduler);
    free(saved);
    /* Original completes at its remaining 124999 ns boundary. */
    check(aspem_machine_advance(a, 124998) && ga->storage[2 * ga->page_size] == 0xff &&
              ga->nand_status == 0x80,
          "before NAND completion");
    check(aspem_machine_advance(a, 1) &&
              !memcmp(ga->storage + 2 * ga->page_size, pending, sizeof(pending)) &&
              ga->nand_status == 0xe0,
          "complete original NAND operation");
    check(gb->storage[2 * gb->page_size] == 0xff && gb->nand_status == 0x80,
          "restored operation is independent");
    check(aspem_machine_advance(b, 124998) && gb->storage[2 * gb->page_size] == 0xff &&
              gb->nand_status == 0x80,
          "restored exact remaining deadline");
    check(aspem_machine_advance(b, 1) &&
              !memcmp(gb->storage + 2 * gb->page_size, pending, sizeof(pending)) &&
              gb->nand_status == 0xe0,
          "complete restored NAND operation");
    aspem_machine_destroy(b);
    aspem_machine_destroy(a);
}
static void test_dma_usb_lcd_continuation(void) {
    NativeMachine* a = aspem_machine_create(NULL);
    NativeMachine* b = aspem_machine_create(NULL);
    check(a && b, "independent peripheral fixtures");
    const uint32_t dma = 0x80024000, lcd = 0x80030000, usb = 0x80080000;
    const uint32_t tx = 0x2000, buf = 0x2100;
    const uint8_t frame[] = {0xa0, 0x20, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    wr(a, dma + 8, 0xc0000000);
    for (unsigned i = 0; i < sizeof(frame); ++i)
        check(aspem_machine_write(a, buf + i, 1, frame[i]), "I2C TX fixture");
    wr(a, tx, 0);
    wr(a, tx + 4, ((uint32_t)sizeof(frame) << 16) | 0x10ca);
    wr(a, tx + 8, buf);
    wr(a, tx + 12, (1u << 29) | (1u << 20) | (1u << 19) | (1u << 17) | (1u << 16) | sizeof(frame));
    wr(a, dma + 0x1a0, tx);
    wr(a, dma + 0x1d0, 1);
    wr(a, dma + 4, 1u << 3);
    uint32_t residue = rd(a, dma + 0x1f0);
    check(residue && rd(a, dma + 0x1d0) == 0x10000, "frozen I2C descriptor");
    /* A partially consumed panel DDRAM read, not a host LCD screenshot. */
    wr(a, lcd + 8, 0xc0000000);
    wr(a, lcd, 0x00030001);
    check(aspem_machine_write(a, lcd + 0xb0, 1, 0x2c), "LCD memory write command");
    wr(a, lcd, 0x00070004);
    wr(a, lcd + 0xb0, 0x44332211);
    wr(a, lcd, 0x00030001);
    check(aspem_machine_write(a, lcd + 0xb0, 1, 0x2e), "LCD memory read command");
    wr(a, lcd, 0x20030004);
    uint32_t pixel = 0;
    check(aspem_machine_read(a, lcd + 0xb0, 1, &pixel) && pixel == 0x11,
          "consume first panel byte");

    check(aspem_machine_set_usb_connected(a, true) && aspem_machine_set_usb_connected(b, true),
          "matching virtual cable");
    wr(a, 0x80040004, 0x50000);
    wr(a, 0x8007c038, 0xc0000000);
    wr(a, 0x8007c000, 0);
    check(aspem_machine_advance(a, 10000), "USB PLL lock");
    wr(a, 0x8001c008, 4);
    wr(a, usb + 0x140, 2);
    wr(a, usb + 0x1a8, 2);
    wr(a, usb + 0x140, 1);
    check(aspem_machine_usb_reset(a, true, true) == ASPEM_USB_OK &&
              aspem_machine_usb_reset(a, false, true) == ASPEM_USB_OK,
          "USB high-speed reset");
    check(aspem_machine_advance(a, 25000), "partial USB frame and I2C byte events");
    uint32_t frame_index = rd(a, usb + 0x14c);
    check(rd(a, dma + 0x1f0) == residue, "frozen DMA residue");

    /* Restore components into a separately realized SoC, not a fork. */
    for (unsigned i = 0; i < a->device_count; ++i) {
        DeviceState* src = a->devices[i];
        DeviceState* dst = b->devices[i];
        size_t size = native_device_state_size(src);
        if (!size || src->type->state_blob_count)
            continue;
        uint8_t* state = malloc(size);
        check(state && native_device_save_state(src, state, size) &&
                  native_device_load_state(dst, state, size),
              src->type->name);
        free(state);
    }
    size_t size = native_memory_state_size(a);
    uint8_t* state = malloc(size);
    check(state && native_memory_save(a, state, size) && native_memory_load(b, state, size),
          "DMA SRAM continuation");
    free(state);
    uint8_t rtc[128];
    check(stmp3770_rtc_save_state(STMP3770_RTC(a->rtc), rtc, sizeof(rtc)) &&
              stmp3770_rtc_load_state(STMP3770_RTC(b->rtc), rtc, sizeof(rtc)),
          "RTC continuation");
    size = native_scheduler_state_size(a);
    state = malloc(size);
    check(state && native_scheduler_save(a, state, size) && native_scheduler_load(b, state, size),
          "restore pending peripheral events");
    free(state);
    check(rd(b, dma + 0x1f0) == residue && rd(b, usb + 0x14c) == frame_index,
          "restored residue and USB phase");
    for (unsigned i = 0; i < 2; ++i) {
        NativeMachine* m = i == 0 ? a : b;
        for (uint32_t expected = 0x22; expected <= 0x44; expected += 0x11)
            check(aspem_machine_read(m, lcd + 0xb0, 1, &pixel) && pixel == expected,
                  "restored panel cursor and DDRAM");
        check(aspem_machine_advance(m, 99999), "before USB microframe");
        check(rd(m, usb + 0x14c) == frame_index, "USB frame not early");
        check(aspem_machine_advance(m, 1), "USB microframe boundary");
        check(rd(m, usb + 0x14c) == frame_index + 1, "restored USB microframe");
    }
    check(aspem_machine_write(b, buf + 11, 1, 0xab), "branch-specific unsent DMA byte");
    for (unsigned i = 0; i < 2; ++i) {
        NativeMachine* m = i == 0 ? a : b;
        wr(m, dma + 8, 1u << 3);
        check(aspem_machine_advance(m, 5000000), "continue I2C DMA");
        check(rd(m, dma + 0x1d0) == 0 && rd(m, dma + 0x1f0) == 0, "I2C DMA completed");
        STMP3770I2CState* i2c = NULL;
        for (unsigned j = 0; j < m->device_count; ++j)
            if (m->devices[j]->base == 0x80058000)
                i2c = STMP3770_I2C(m->devices[j]);
        check(i2c != NULL, "I2C component instance");
        for (unsigned j = 0; j < sizeof(frame) - 2; ++j)
            check(i2c->bus.bytes[0x20 + j] == (i && j == 9 ? 0xab : frame[j + 2]),
                  "independent exact EEPROM write after portable restore");
    }
    aspem_machine_destroy(b);
    aspem_machine_destroy(a);
}
static void test_audio_dma_fork(void) {
    NativeMachine* a = aspem_machine_create(NULL);
    check(a != NULL, "audio DMA fixture");
    const uint32_t dac = 0x80048000, apbx = 0x80024000;
    const uint32_t desc = 0x500, data = 0x1000;
    wr(a, dac + 8, 0xc0000000);
    wr(a, dac + 0x20, 0x10180000);
    wr(a, apbx + 8, 0xc0000000);
    for (unsigned i = 0; i < 12; ++i)
        wr(a, data + i * 4, 0xabcd0000 + i);
    wr(a, desc, 0);
    wr(a, desc + 4, (48u << 16) | 0x4a);
    wr(a, desc + 8, data);
    wr(a, apbx + 0xc0, desc);
    wr(a, apbx + 0xf0, 1);
    wr(a, dac, 3);
    check(rd(a, apbx + 0x110) == 0x00100010, "initial DAC FIFO fill");
    check(aspem_machine_advance(a, 16000), "partial first audio frame");
    NativeMachine* b = aspem_machine_fork(a);
    check(b != NULL, "fork in-flight DAC descriptor");
    wr(b, data + 10 * 4, 0xdeadbeef);
    for (unsigned branch = 0; branch < 2; ++branch) {
        NativeMachine* m = branch ? b : a;
        check(aspem_machine_advance(m, 15999), "before first DAC event");
        check(rd(m, apbx + 0x110) == 0x00100010, "first refill not early");
        check(aspem_machine_advance(m, 1), "first DAC event");
        check(rd(m, apbx + 0x110) == 0x00080008, "first DAC refill");
        check(aspem_machine_advance(m, 32000), "second DAC event");
        check(rd(m, apbx + 0xf0) == 0 && rd(m, apbx + 0x110) == 0, "all twelve DMA words accepted");
        STMP3770AudioDACState* audio = NULL;
        for (unsigned i = 0; i < m->device_count; ++i)
            if (m->devices[i]->base == dac)
                audio = STMP3770_AUDIO_DAC(m->devices[i]);
        check(audio && audio->converting && audio->fifo_count == 8,
              "DAC retains eight queued words");
        for (unsigned i = 0; i < 8; ++i)
            check(audio->fifo[i] == (branch && i == 6 ? 0xdeadbeef : 0xabcd0004 + i),
                  "exact ordered data after independent DMA refill");
        check(!(rd(m, dac) & 0xc), "no fabricated FIFO error");
    }
    aspem_machine_destroy(b);
    aspem_machine_destroy(a);
}
static void test_full_machine_snapshot(void) {
    uint8_t seed[2048];
    memset(seed, 0xff, sizeof(seed));
    seed[100] = 0x42;
    AspemMachineConfig config = {
        .dram_bytes = 1024 * 1024,
        .nand_profile = "h27u1g8f2b-cs0",
        .nand_image = seed,
        .nand_size = sizeof(seed),
        .chip_id = 0x37b00002,
    };
    NativeMachine* a = aspem_machine_create(&config);
    check(a != NULL, "snapshot with normalized NAND backend");
    uint8_t rom[65536] = {0};
    rom[0x20] = 0x58;
    check(aspem_machine_attach_ocrom(a, rom, sizeof(rom)), "snapshot OCROM");
    const uint8_t loop[] = {0x00, 0x00, 0xa0, 0xe3, 0x01, 0x00, 0x80, 0xe2, 0xfd, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(a, loop, sizeof(loop), 0) && aspem_machine_run(a, 21),
          "snapshot live CPU");
    a->dram[12345] = 0xa7;
    check(aspem_machine_set_usb_connected(a, true) && aspem_machine_set_battery_adc(a, 2000),
          "snapshot external input state");
    wr(a, 0x8005c008, 0xc0000000);
    /* Preserve media before and during a real pending page program. */
    wr(a, 0x8000c000, 1u << 23);
    const uint8_t payload[] = {0x15, 0x26, 0x37, 0x48};
    nand_row(a, 0x80, 1);
    nand_send(a, payload, sizeof(payload), 0);
    nand_command(a, 0x10);
    check(aspem_machine_advance(a, 74001), "partial NAND array operation");
    const uint32_t uart = 0x8006c000;
    wr(a, uart + 8, 0xc0000000);
    wr(a, uart + 0x30, 0x00032c70);
    wr(a, uart + 0x20, 0x00000381);
    check(aspem_machine_write(a, uart + 0x60, 1, 0x53), "snapshot UART character");
    check(aspem_machine_advance(a, 1000), "partial UART character");
    wr(a, uart + 4, 1u << 30);
    size_t size = aspem_machine_snapshot_size(a);
    uint8_t* saved = malloc(size);
    check(saved && size > a->nand.length, "full snapshot allocation");
    check(size < a->nand.length + 2 * 1024 * 1024,
          "identical NAND backend and controller data stored once");
    check(!aspem_machine_snapshot_save(a, saved, size - 1), "snapshot refuses short destination");
    check(aspem_machine_snapshot_save(a, saved, size), "encode all machine components");
    check(aspem_machine_snapshot_restore(saved, size - 1) == NULL, "reject truncated machine");
    uint8_t digest[32];
    memcpy(digest, saved + 48, sizeof(digest));
    NativeMachine* b = aspem_machine_snapshot_restore(saved, size);
    check(b != NULL && b != a, "restore independently realized machine");
    check(b->nand.length == a->nand.length && b->nand.data != a->nand.data &&
              !memcmp(b->nand.data, a->nand.data, a->nand.length) && b->dram[12345] == 0xa7 &&
              b->rom[0x20] == 0x58 && b->usb_connected,
          "exact backend, RAM, ROM and cable state");
    check(aspem_machine_snapshot_size(b) == size && aspem_machine_snapshot_save(b, saved, size) &&
              !memcmp(saved + 48, digest, sizeof(digest)),
          "canonical full snapshot roundtrip");
    free(saved);
    for (unsigned i = 0; i < 2; ++i) {
        NativeMachine* m = i ? b : a;
        wr(m, uart + 8, 1u << 30);
        check(aspem_machine_advance(m, 2069), "before restored UART byte");
        check(rd(m, uart + 0x70) & (1u << 24), "UART FIFO not early");
        check(aspem_machine_advance(m, 1), "restored UART byte boundary");
        check(rd(m, uart + 0x60) == 0x53, "restored UART byte readback");
        check(aspem_machine_advance(m, 122928), "before restored NAND completion");
        check(m->nand.data[2048] == 0xff, "backend unchanged before confirm completes");
        check(aspem_machine_advance(m, 1), "NAND completes at preserved deadline");
        check(!memcmp(m->nand.data + 2048, payload, sizeof(payload)),
              "NAND backend receives actual programmed bytes");
        uint8_t data[4];
        check(aspem_machine_read_nand(m, 2048, data, sizeof(data)) &&
                  !memcmp(data, payload, sizeof(data)),
              "NAND controller copy agrees");
        check(aspem_machine_run(m, 79), "continue restored CPU");
        AspemArmState cpu;
        aspem_machine_state(m, &cpu);
        check(cpu.instructions == 100 && cpu.registers[0] == 50, "CPU continuation");
    }
    check(seed[100] == 0x42 && seed[0] == 0xff, "caller NAND input unchanged");
    b->dram[12345] = 0;
    check(a->dram[12345] == 0xa7, "independent machine state");
    /* Force a divergent controller copy to qualify the lossless fallback.
     * The machine backend remains independent and must not be overwritten. */
    STMP3770GPMIState* gpmi = STMP3770_GPMI(a->gpmi);
    const size_t compact_size = aspem_machine_snapshot_size(a);
    gpmi->storage[123] ^= 1u;
    const size_t full_size = aspem_machine_snapshot_size(a);
    check(full_size == compact_size + gpmi->storage_size, "divergent media not deduplicated");
    uint8_t* full_bytes = malloc(full_size);
    check(full_bytes && aspem_machine_snapshot_save(a, full_bytes, full_size),
          "save divergent media");
    aspem_machine_destroy(b);
    b = aspem_machine_snapshot_restore(full_bytes, full_size);
    check(b && STMP3770_GPMI(b->gpmi)->storage[123] == gpmi->storage[123] &&
              b->nand.data[123] == a->nand.data[123] && b->nand.data[123] != gpmi->storage[123],
          "restore both divergent NAND copies exactly");
    free(full_bytes);
    aspem_machine_destroy(b);
    aspem_machine_destroy(a);
}
typedef struct {
    AspemExceptionTraceEntry exceptions[4];
    AspemTraceEntry instructions[4];
    unsigned n, fetched;
    bool fetch_preceded;
} ExceptionCapture;
static void record_exception(void* opaque, const AspemExceptionTraceEntry* event) {
    ExceptionCapture* capture = opaque;
    check(capture->n < ARRAY_SIZE(capture->exceptions), "bounded exception capture");
    capture->exceptions[capture->n++] = *event;
    capture->fetch_preceded =
        capture->fetched && capture->instructions[capture->fetched - 1].slot == event->slot;
}
static void record_instruction(void* opaque, const AspemTraceEntry* event) {
    ExceptionCapture* capture = opaque;
    check(capture->fetched < ARRAY_SIZE(capture->instructions), "bounded instruction capture");
    capture->instructions[capture->fetched++] = *event;
}
static void test_architectural_exception_trace(void) {
    NativeMachine* m = aspem_machine_create(NULL);
    check(m != NULL, "exception capture machine");
    uint8_t program[64] = {0};
    const uint32_t opcodes[] = {0xef000012, 0xee100010, 0xe5901000, 0xe12fff10};
    const uint32_t vectors[] = {8, 4, 0x10, 0xc};
    for (unsigned i = 0; i < ARRAY_SIZE(opcodes); ++i) {
        stl_le_p(program + 0x20, 0xe3a00206); /* MOV R0, #0x60000000 */
        stl_le_p(program + 0x24, opcodes[i]);
        check(aspem_machine_load_sram(m, program, sizeof(program), 0x20), "exception test boot");
        ExceptionCapture capture = {0};
        check(aspem_machine_run_event_trace(m, i == 3 ? 3 : 2, NULL, 0, NULL, NULL, 0, NULL,
                                            record_instruction, record_exception, &capture),
              "trace instruction and actual exception");
        check(capture.n == 1 && capture.fetched == 2 && capture.fetch_preceded == (i != 3),
              "exception ordering and no fabricated failed fetch");
        const AspemExceptionTraceEntry* e = &capture.exceptions[0];
        check(e->vector == vectors[i] && e->vector_offset == vectors[i] &&
                  e->pc == (i == 3 ? 0x60000000u : 0x24u),
              "exact architectural exception vector and PC");
        if (i >= 2)
            check(e->fault_address == 0x60000000u && e->fault_status == 8,
                  "abort address and CP15 fault status");
        else
            check(!e->fault_address && !e->fault_status, "non-abort has no stale fault");
    }
    for (unsigned fiq = 0; fiq < 2; ++fiq) {
        stl_le_p(program + 0x20, 0xe321f013); /* MSR CPSR_c, #0x13: unmask IRQ/FIQ */
        check(aspem_machine_load_sram(m, program, sizeof(program), 0x20), "interrupt test boot");
        aspem_arm_reset(m->cpu, 0x20, false, true);
        check(aspem_machine_run(m, 1), "unmask interrupts");
        aspem_arm_set_irq(m->cpu, true, fiq != 0);
        ExceptionCapture capture = {0};
        check(aspem_machine_run_event_trace(m, 1, NULL, 0, NULL, NULL, 0, NULL, record_instruction,
                                            record_exception, &capture),
              "trace interrupt-only slot");
        check(capture.n == 1 && !capture.fetched &&
                  capture.exceptions[0].vector == (fiq ? 0xffff001cu : 0xffff0018u) &&
                  capture.exceptions[0].pc == 0x24 && capture.exceptions[0].link == 0x28 &&
                  (capture.exceptions[0].next_cpsr & 31u) == (fiq ? 0x11 : 0x12),
              "high-vector IRQ/FIQ with exact link and no instruction fetch");
    }
    aspem_machine_destroy(m);
}
typedef struct {
    AspemDataTraceEntry entries[32];
    unsigned count, fetched, exceptions;
    bool ordered;
} DataCapture;
static void capture_data(void* opaque, const AspemDataTraceEntry* event) {
    DataCapture* c = opaque;
    check(c->count < ARRAY_SIZE(c->entries), "bounded data trace fixture");
    c->entries[c->count++] = *event;
    c->ordered = c->ordered && c->fetched != 0 && c->exceptions == 0;
}
static void capture_data_instruction(void* opaque, const AspemTraceEntry* event) {
    DataCapture* c = opaque;
    (void)event;
    ++c->fetched;
}
static void capture_data_exception(void* opaque, const AspemExceptionTraceEntry* event) {
    DataCapture* c = opaque;
    (void)event;
    c->ordered = c->ordered && c->count != 0;
    ++c->exceptions;
}
static void test_cpu_data_trace(void) {
    NativeMachine* m = aspem_machine_create(NULL);
    check(m != NULL, "data trace fixture");
    uint8_t program[64] = {0};
    stl_le_p(program + 0x20, 0xe5801000); /* STR R1,[R0] */
    stl_le_p(program + 0x24, 0xe5902001); /* LDR R2,[R0,#1] */
    stl_le_p(program + 0x28, 0xe880ffff); /* STMIA R0,{R0-R15}, no writeback */
    check(aspem_machine_load_sram(m, program, sizeof(program), 0x20), "data trace boot");
    m->cpu->cpu.r[0] = 0x1000;
    m->cpu->cpu.r[1] = 0x11223344;
    DataCapture c = {.ordered = true};
    check(aspem_machine_run_full_trace(m, 3, NULL, 0, NULL, NULL, 0, NULL, capture_data_instruction,
                                       capture_data, capture_data_exception, &c),
          "word accesses and 16-register block transfer");
    check(c.ordered && c.count == 18 && c.fetched == 3 && !c.exceptions,
          "instruction/data order and every block-transfer access");
    const AspemArmDataAccess* a = &c.entries[0].access;
    check(a->result == ASPEM_DATA_OK && a->write && a->has_value && a->has_physical &&
              a->physical_address == 0x1000 && a->virtual_address == 0x1000 &&
              a->value == 0x11223344 && !a->has_fault,
          "successful word store");
    a = &c.entries[1].access;
    check(!a->write && a->virtual_address == 0x1001 && a->physical_address == 0x1000 &&
              a->value == 0x11223344 && m->cpu->cpu.r[2] == 0x44112233,
          "unaligned rotated load reports original VA and raw bus word");
    for (unsigned i = 0; i < 16; ++i)
        check(c.entries[i + 2].ordinal == i && c.entries[i + 2].pc == 0x28 &&
                  c.entries[i + 2].access.physical_address == 0x1000 + i * 4,
              "all block-transfer addresses in order");
    check(!m->cpu->observe_access && !m->cpu->access_opaque, "observer cleared after run");

    /* Three distinct data-path failure stages. Keep fetch mapped when the
     * data VA has an invalid first-level descriptor. */
    stl_le_p(program + 0x20, 0xe5901000);
    const uint32_t va[] = {0x1001, 0x20000000, 0x60000000};
    const AspemDataResult result[] = {ASPEM_DATA_ALIGNMENT, ASPEM_DATA_TRANSLATION, ASPEM_DATA_BUS};
    const uint32_t fault[] = {1, 5, 8};
    for (unsigned i = 0; i < 3; ++i) {
        check(aspem_machine_load_sram(m, program, sizeof(program), 0x20), "fault trace boot");
        m->cpu->cpu.r[0] = va[i];
        if (i == 0)
            m->cpu->cpu.control |= 2;
        if (i == 1) {
            m->cpu->cpu.control |= 1;
            m->cpu->cpu.ttb = 0x4000;
            m->cpu->cpu.domain = 1;
            check(aspem_machine_write(m, 0x4000, 4, 0x00000c02), "identity fetch section");
        }
        c = (DataCapture){.ordered = true};
        check(aspem_machine_run_full_trace(m, 1, NULL, 0, NULL, NULL, 0, NULL,
                                           capture_data_instruction, capture_data,
                                           capture_data_exception, &c),
              "architectural data fault capture");
        a = &c.entries[0].access;
        check(c.ordered && c.count == 1 && c.fetched == 1 && c.exceptions == 1 &&
                  a->result == result[i] && a->has_fault && a->fault_status == fault[i] &&
                  a->fault_address == va[i] && a->virtual_address == va[i] && !a->has_value &&
                  a->has_physical == (i == 2) && a->stop_status == ASPEM_ARM_OK,
              "distinct failure stages, no fabricated values or physical addresses");
    }

    /* Data translation uses actual TLB/FCSE, not a second debug walk. */
    check(aspem_machine_load_sram(m, program, sizeof(program), 0x20), "mapped data trace boot");
    m->cpu->cpu.control |= 1;
    m->cpu->cpu.ttb = 0x4000;
    m->cpu->cpu.domain = 1;
    m->cpu->cpu.r[0] = 0x10001000;
    check(aspem_machine_write(m, 0x4000, 4, 0x00000c02) &&
              aspem_machine_write(m, 0x4400, 4, 0x00000c02) &&
              aspem_machine_write(m, 0x1000, 4, 0x12345678),
          "data alias mapping");
    c = (DataCapture){.ordered = true};
    check(aspem_machine_run_full_trace(m, 1, NULL, 0, NULL, NULL, 0, NULL, capture_data_instruction,
                                       capture_data, NULL, &c) &&
              c.count == 1 && c.entries[0].access.virtual_address == 0x10001000 &&
              c.entries[0].access.physical_address == 0x1000 &&
              c.entries[0].access.value == 0x12345678,
          "trace actual virtual to physical alias");
    aspem_machine_destroy(m);
}
static void test_snapshot_blob_references(void) {
    NativeMachine* a = aspem_machine_create(NULL);
    check(a != NULL, "erased NAND fixture");
    STMP3770GPMIState* gpmi = STMP3770_GPMI(a->gpmi);
    size_t compact = aspem_machine_snapshot_size(a);
    check(compact < 1024 * 1024 && gpmi->storage_size > compact, "erased NAND omitted");
    uint8_t* bytes = malloc(compact);
    check(bytes && aspem_machine_snapshot_save(a, bytes, compact), "erased snapshot");
    NativeMachine* restored = aspem_machine_snapshot_restore(bytes, compact);
    check(restored && aspem_machine_snapshot_size(restored) == compact, "erased fill roundtrip");
    aspem_machine_destroy(restored);
    free(bytes);
    gpmi->storage[123] = 0x42;
    size_t full = aspem_machine_snapshot_size(a);
    check(full == compact + gpmi->storage_size, "non-erased controller uses literal storage");
    bytes = malloc(full);
    check(bytes && aspem_machine_snapshot_save(a, bytes, full), "literal fallback snapshot");
    restored = aspem_machine_snapshot_restore(bytes, full);
    check(restored && STMP3770_GPMI(restored->gpmi)->storage[123] == 0x42,
          "literal fallback retains exact non-erased data");
    aspem_machine_destroy(restored);
    free(bytes);
    aspem_machine_destroy(a);
}
int main(void) {
    Fixture a, b;
    init(&a);
    init(&b);
    native_enter(a.m);
    timer_mod(a.first, 500);
    timer_mod(a.second, 500);
    /* 3 MHz / 2 = 1.5 MHz; preserve a sub-tick phase across gates. */
    native_ptimer_set_rate(a.fractional, 3000000, 2);
    ptimer_set_limit(a.fractional, 2, 1);
    ptimer_run(a.fractional, 1);
    ptimer_set_freq(a.gated, 1000000);
    ptimer_set_limit(a.gated, 1, 1);
    ptimer_run(a.gated, 1);
    native_advance(a.m, 250);
    ptimer_stop(a.gated);
    /* Store a nonzero fractional phase in the running rational timer too. */
    ptimer_transaction_begin(a.fractional);
    ptimer_transaction_commit(a.fractional);
    native_leave(a.m);
    a.m->ticks = 12;
    a.m->gated_slots = 3;

    size_t size = native_scheduler_state_size(a.m);
    check(size == 56 + 4 * 16 + 2 * 48, "fixed component layout");
    uint8_t* saved = malloc(size);
    uint8_t* copied = malloc(size);
    uint8_t* bad = malloc(size);
    check(saved && copied && bad, "component buffers");
    check(native_scheduler_save(a.m, saved, size), "save live scheduler");
    check(native_scheduler_load(b.m, saved, size), "load independent scheduler");
    check(native_scheduler_save(b.m, copied, size) && !memcmp(saved, copied, size),
          "byte-identical scheduler roundtrip");
    check(b.fractional->phase == a.fractional->phase && b.gated->phase == a.gated->phase &&
              b.fractional->rate_divisor == 2 && b.m->next_deadline == 500,
          "fractional, gated, and deadline states");
    check(b.first->opaque == &b.sinks[0] && b.fractional->opaque == &b.sinks[2],
          "destination callbacks and contexts retained");
    const size_t invalid[] = {0, 8, 12, 16, 20, 48, 52, 64, 68, 120, 124, 164};
    for (unsigned i = 0; i < ARRAY_SIZE(invalid); ++i) {
        memcpy(bad, saved, size);
        memset(bad + invalid[i], invalid[i] == 164 ? 0 : 0xff, 4);
        check(!native_scheduler_load(b.m, bad, size), "reject malformed scheduler");
        check(native_scheduler_save(b.m, copied, size) && !memcmp(saved, copied, size),
              "failed decode does not modify scheduler");
    }
    check(!native_scheduler_load(b.m, saved, size - 1), "reject truncated component");
    check(!native_scheduler_load(b.m, saved, size + 1), "reject trailing component data");

    advance(&a, 500);
    advance(&b, 500);
    check(a.events.count == 2 && a.events.id[0] == 1 && a.events.id[1] == 0 &&
              a.events.time[0] == 500 && a.events.time[1] == 500,
          "equal-deadline tie order");
    check(b.events.count == 2 && b.events.id[0] == 1 && b.events.id[1] == 0, "restored tie order");
    native_enter(a.m);
    ptimer_run(a.gated, 1);
    native_leave(a.m);
    native_enter(b.m);
    ptimer_run(b.gated, 1);
    native_leave(b.m);
    advance(&a, 2000);
    advance(&b, 2000);
    check(a.events.count == 4 && b.events.count == 4 && a.events.id[2] == 3 &&
              a.events.time[2] == 1250 && a.events.id[3] == 2 && a.events.time[3] == 1334,
          "resumed gated timer and exact rational deadline");
    for (unsigned i = 0; i < a.events.count; ++i)
        check(a.events.time[i] == b.events.time[i] && a.events.id[i] == b.events.id[i],
              "independent event continuation");
    check(native_scheduler_save(a.m, saved, size) && native_scheduler_save(b.m, copied, size) &&
              !memcmp(saved, copied, size),
          "identical scheduler state after continuation");

    /* A powered-down non-always-on timer may have a past deadline. */
    native_enter(a.m);
    timer_mod(a.first, 2100);
    timer_mod(a.second, 2200);
    a.m->powered_off = true;
    native_refresh_deadline(a.m);
    native_leave(a.m);
    advance(&a, 2300);
    check(a.events.count == 5 && a.events.id[4] == 1, "always-on event only");
    check(native_scheduler_save(a.m, saved, size) && native_scheduler_load(b.m, saved, size),
          "restore powered-down event selection");
    check(b.m->powered_off && b.first->armed && b.first->deadline == 2100 &&
              b.m->next_deadline == UINT64_MAX,
          "past deadline remains excluded while off");
    free(saved);
    free(copied);
    free(bad);
    destroy(&a);
    destroy(&b);
    test_passive_system_inspector();
    test_soc_scheduler();
    test_memory_and_rtc_components();
    test_portable_device_components();
    test_gpmi_portable_component();
    test_dma_usb_lcd_continuation();
    test_audio_dma_fork();
    test_full_machine_snapshot();
    test_architectural_exception_trace();
    test_cpu_data_trace();
    test_snapshot_blob_references();
    puts("PASS: scheduler codec, rational phase, tie ordering, gate and powered-off deadlines");
    return 0;
}
