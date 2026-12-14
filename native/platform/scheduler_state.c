/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"

/* Internal, versioned scheduler component. The timer-list order is the
 * scheduler's tie-break order. Restore only into an identical realized
 * topology, with matching device/CPU state restored by the eventual
 * enclosing snapshot loader. No host callbacks or addresses are encoded. */
#define SCHED_HEADER 56u
#define SCHED_TIMER_BYTES 16u
#define SCHED_PTIMER_BYTES 48u
#define SCHED_MAX_TIMERS 256u
#define SCHED_VERSION 1u
static const uint8_t sched_magic[8] = {'A', 'S', 'P', 'S', 'C', 'H', 0, 0};

static void put32(uint8_t** p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i)
        *(*p)++ = (uint8_t)(v >> (i * 8));
}
static uint32_t get32(const uint8_t** p) {
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i)
        v |= (uint32_t) * (*p)++ << (i * 8);
    return v;
}
static void put64(uint8_t** p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p, (uint32_t)(v >> 32));
}
static uint64_t get64(const uint8_t** p) {
    uint32_t lo = get32(p), hi = get32(p);
    return lo | ((uint64_t)hi << 32);
}
typedef struct {
    QEMUTimer* timers[SCHED_MAX_TIMERS];
    ptimer_state* ptimers[SCHED_MAX_TIMERS];
    uint32_t nt, np;
} SchedTopology;

static bool topology(const NativeMachine* m, SchedTopology* out) {
    out->nt = out->np = 0;
    for (QEMUTimer* t = m->timers; t; t = t->next) {
        if (out->nt == SCHED_MAX_TIMERS || t->owner != m || !t->callback)
            return false;
        out->timers[out->nt++] = t;
    }
    for (ptimer_state* p = m->ptimers; p; p = p->next) {
        if (out->np == SCHED_MAX_TIMERS || !p->callback || p->transaction)
            return false;
        out->ptimers[out->np++] = p;
    }
    return true;
}
static uint32_t timer_index(const SchedTopology* t, const QEMUTimer* timer) {
    for (uint32_t i = 0; i < t->nt; ++i)
        if (t->timers[i] == timer)
            return i;
    return UINT32_MAX;
}
static size_t component_size(const SchedTopology* t) {
    return SCHED_HEADER + SCHED_TIMER_BYTES * t->nt + SCHED_PTIMER_BYTES * t->np;
}
size_t native_scheduler_state_size(const NativeMachine* m) {
    SchedTopology t;
    return m && topology(m, &t) ? component_size(&t) : 0;
}
bool native_scheduler_save(const NativeMachine* m, uint8_t* bytes, size_t size) {
    SchedTopology t;
    if (!m || !bytes || !topology(m, &t) || size != component_size(&t))
        return false;
    memcpy(bytes, sched_magic, sizeof(sched_magic));
    uint8_t* out = bytes + sizeof(sched_magic);
    put32(&out, SCHED_VERSION);
    put32(&out, (uint32_t)size);
    put32(&out, t.nt);
    put32(&out, t.np);
    put64(&out, m->now);
    put64(&out, m->ticks);
    put64(&out, m->gated_slots);
    put32(&out, (m->powered_off ? 1u : 0u) | (m->timer_fault ? 2u : 0u) |
                    (m->power_on_pending ? 4u : 0u) | (m->power_off_pending ? 8u : 0u) |
                    (m->reset_pending ? 16u : 0u));
    put32(&out, 0);
    for (uint32_t i = 0; i < t.nt; ++i) {
        const QEMUTimer* q = t.timers[i];
        put64(&out, q->deadline);
        put32(&out, (q->armed ? 1u : 0u) | (q->always_on ? 2u : 0u));
        put32(&out, i);
    }
    for (uint32_t i = 0; i < t.np; ++i) {
        const ptimer_state* p = t.ptimers[i];
        uint32_t index = timer_index(&t, p->timer);
        if (index == UINT32_MAX)
            return false;
        put32(&out, index);
        put32(&out, p->policy | (p->running ? 0x80000000u : 0u) | (p->oneshot ? 0x40000000u : 0u));
        put64(&out, p->count);
        put64(&out, p->limit);
        put64(&out, p->started_ns);
        put64(&out, p->phase);
        put32(&out, p->freq);
        put32(&out, p->rate_divisor);
    }
    return out == bytes + size;
}

typedef struct {
    uint64_t deadline;
    bool armed;
} TimerValue;
typedef struct {
    uint64_t count, limit, started, phase;
    uint32_t freq, divisor;
    bool running, oneshot;
} PTimerValue;

bool native_scheduler_load(NativeMachine* m, const uint8_t* bytes, size_t size) {
    SchedTopology t;
    if (!m || !bytes || !topology(m, &t) || size != component_size(&t) ||
        memcmp(bytes, sched_magic, sizeof(sched_magic)))
        return false;
    const uint8_t* in = bytes + sizeof(sched_magic);
    if (get32(&in) != SCHED_VERSION || get32(&in) != size || get32(&in) != t.nt ||
        get32(&in) != t.np)
        return false;
    uint64_t now = get64(&in), ticks = get64(&in), gated = get64(&in);
    uint32_t flags = get32(&in);
    if (get32(&in) != 0 || flags & ~31u || now > INT64_MAX || gated > ticks)
        return false;
    TimerValue timers[SCHED_MAX_TIMERS];
    PTimerValue ptimers[SCHED_MAX_TIMERS];
    for (uint32_t i = 0; i < t.nt; ++i) {
        uint64_t deadline = get64(&in);
        uint32_t bits = get32(&in);
        if (get32(&in) != i || bits & ~3u || deadline > INT64_MAX ||
            ((bits & 2u) != 0) != t.timers[i]->always_on)
            return false;
        timers[i] = (TimerValue){deadline, (bits & 1u) != 0};
    }
    for (uint32_t i = 0; i < t.np; ++i) {
        const ptimer_state* p = t.ptimers[i];
        uint32_t index = get32(&in), policy = get32(&in);
        if (index >= t.nt || t.timers[index] != p->timer || (policy & 0x3fffffffu) != p->policy)
            return false;
        PTimerValue v;
        v.count = get64(&in);
        v.limit = get64(&in);
        v.started = get64(&in);
        v.phase = get64(&in);
        v.freq = get32(&in);
        v.divisor = get32(&in);
        v.running = (policy & 0x80000000u) != 0;
        v.oneshot = (policy & 0x40000000u) != 0;
        if (!v.divisor || v.started > now || v.phase >= UINT64_C(1000000000) * v.divisor ||
            (v.running && v.freq != 0) != timers[index].armed)
            return false;
        /* Prevent impossible/overflowing future event times. Preserve
         * past deadlines for powered-down non-always-on clocks. */
        if (timers[index].armed) {
            if (!v.freq)
                return false;
            __uint128_t unit = (__uint128_t)1000000000u * v.divisor;
            __uint128_t units = (__uint128_t)(v.count ? v.count : 1) * unit - v.phase;
            __uint128_t delay = (units + v.freq - 1) / v.freq;
            if (!delay || delay > (uint64_t)INT64_MAX - v.started ||
                timers[index].deadline != v.started + (uint64_t)delay)
                return false;
        }
        ptimers[i] = v;
    }
    if (in != bytes + size)
        return false;

    /* No callbacks fire during restore; all validation precedes mutation. */
    m->now = now;
    m->ticks = ticks;
    m->gated_slots = gated;
    m->powered_off = (flags & 1u) != 0;
    m->timer_fault = (flags & 2u) != 0;
    m->power_on_pending = (flags & 4u) != 0;
    m->power_off_pending = (flags & 8u) != 0;
    m->reset_pending = (flags & 16u) != 0;
    for (uint32_t i = 0; i < t.nt; ++i) {
        t.timers[i]->deadline = timers[i].deadline;
        t.timers[i]->armed = timers[i].armed;
    }
    for (uint32_t i = 0; i < t.np; ++i) {
        ptimer_state* p = t.ptimers[i];
        PTimerValue v = ptimers[i];
        p->count = v.count;
        p->limit = v.limit;
        p->started_ns = v.started;
        p->phase = v.phase;
        p->freq = v.freq;
        p->rate_divisor = v.divisor;
        p->running = v.running;
        p->oneshot = v.oneshot;
    }
    native_refresh_deadline(m);
    return true;
}
