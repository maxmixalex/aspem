/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"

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
    puts("PASS: scheduler codec, rational phase, tie ordering, gate and powered-off deadlines");
    return 0;
}
