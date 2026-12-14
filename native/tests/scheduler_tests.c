/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"
#include "device_state.h"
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
        if (!size)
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
        if (!size)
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
    check(supported == 8, "seven device types / eight instances");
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
    test_soc_scheduler();
    test_memory_and_rtc_components();
    test_portable_device_components();
    puts("PASS: scheduler codec, rational phase, tie ordering, gate and powered-off deadlines");
    return 0;
}
