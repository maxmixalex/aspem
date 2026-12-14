/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"

static _Thread_local NativeMachine* current;
AddressSpace address_space_memory;

void native_enter(NativeMachine* m) {
    g_assert(m && current == NULL);
    current = m;
}
void native_leave(NativeMachine* m) {
    g_assert(current == m);
    current = NULL;
}
void* native_alloc(size_t bytes) {
    void* p = malloc(bytes ? bytes : 1);
    if (!p)
        abort();
    return p;
}
void* native_calloc_bytes(size_t bytes) {
    void* p = calloc(1, bytes ? bytes : 1);
    if (!p)
        abort();
    return p;
}
void qemu_log_mask(int mask, const char* fmt, ...) {
    (void)mask;
    (void)fmt;
    if (current)
        ++current->unknown_mmio;
}
void error_setg(Error** e, const char* fmt, ...) {
    if (!e)
        return;
    *e = native_calloc_bytes(sizeof(**e));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf((*e)->message, sizeof((*e)->message), fmt, ap);
    va_end(ap);
}
void error_free(Error* e) {
    free(e);
}
const char* error_get_pretty(Error* e) {
    return e ? e->message : "no error";
}
const char* object_get_typename(Object* d) {
    return d->type->name;
}
void memory_region_init_io(MemoryRegion* r, Object* obj, const MemoryRegionOps* ops, void* opaque,
                           const char* name, uint64_t size) {
    (void)obj;
    (void)name;
    *r = (MemoryRegion){ops, opaque, size};
}
void sysbus_init_mmio(SysBusDevice* d, MemoryRegion* r) {
    g_assert(!d->region);
    d->region = r;
}
void sysbus_init_irq(SysBusDevice* d, qemu_irq* out) {
    g_assert(d->output_count < ARRAY_SIZE(d->outputs));
    d->outputs[d->output_count++] = out;
}
void qdev_init_gpio_in_named(DeviceState* d, NativeIrqHandler cb, const char* name, unsigned n) {
    g_assert(d->bank_count < ARRAY_SIZE(d->banks));
    NativeInputBank* b = &d->banks[d->bank_count++];
    b->name = name;
    b->count = n;
    b->inputs = g_new0(struct NativeIrq, n);
    for (unsigned i = 0; i < n; i++) {
        b->inputs[i].handler = cb;
        b->inputs[i].opaque = d;
        b->inputs[i].index = (int)i;
    }
}
void qdev_init_gpio_in(DeviceState* d, NativeIrqHandler cb, unsigned n) {
    qdev_init_gpio_in_named(d, cb, NULL, n);
}
qemu_irq native_input(DeviceState* d, const char* name, unsigned n) {
    if (!d)
        return NULL;
    for (unsigned i = 0; i < d->bank_count; i++) {
        NativeInputBank* b = &d->banks[i];
        if ((!name && !b->name) || (name && b->name && !strcmp(name, b->name)))
            return n < b->count ? &b->inputs[n] : NULL;
    }
    return NULL;
}
void qemu_set_irq(qemu_irq q, int level) {
    if (q && q->handler) {
        q->level = !!level;
        q->handler(q->opaque, q->index, level);
    }
}
void native_connect(DeviceState* d, unsigned n, qemu_irq q) {
    g_assert(d && n < d->output_count && q);
    *d->outputs[n] = q;
}
void native_reset_device(DeviceState* d) {
    if (d && d->type->reset)
        d->type->reset(d);
}
DeviceState* native_device_create(NativeMachine* m, const NativeDeviceType* t, uint32_t base) {
    if (m->device_count >= ARRAY_SIZE(m->devices))
        return NULL;
    DeviceState* d = native_calloc_bytes(t->bytes);
    d->type = t;
    d->owner = m;
    d->base = base;
    m->devices[m->device_count++] = d;
    if (t->defaults)
        t->defaults(d);
    if (t->init)
        t->init(d);
    return d;
}
bool native_device_realize(DeviceState* d) {
    Error* e = NULL;
    if (d->type->realize)
        d->type->realize(d, &e);
    if (e) {
        fprintf(stderr, "%s: %s\n", d->type->name, e->message);
        error_free(e);
        return false;
    }
    return d->region != NULL;
}
void native_device_destroy(DeviceState* d) {
    if (d->type->unrealize)
        d->type->unrealize(d);
    if (d->type->finalize)
        d->type->finalize(d);
    for (unsigned i = 0; i < d->bank_count; i++)
        free(d->banks[i].inputs);
    free(d);
}

void native_refresh_deadline(NativeMachine* m) {
    m->next_deadline = UINT64_MAX;
    for (QEMUTimer* t = m->timers; t; t = t->next)
        if (t->armed && (!m->powered_off || t->always_on) && t->deadline < m->next_deadline)
            m->next_deadline = t->deadline;
}
int64_t qemu_clock_get_ns(int clock) {
    (void)clock;
    g_assert(current);
    return (int64_t)current->now;
}
QEMUTimer* timer_new_ns(int clock, void (*cb)(void*), void* opaque) {
    (void)clock;
    g_assert(current);
    QEMUTimer* t = native_calloc_bytes(sizeof(*t));
    t->owner = current;
    t->callback = cb;
    t->opaque = opaque;
    t->next = current->timers;
    current->timers = t;
    return t;
}
void timer_mod(QEMUTimer* t, int64_t when) {
    if (!t)
        return;
    t->deadline = when < 0 ? 0 : (uint64_t)when;
    t->armed = true;
    native_refresh_deadline(t->owner);
}
int64_t native_timer_deadline(const QEMUTimer* t) {
    return t && t->armed ? (int64_t)t->deadline : -1;
}
void timer_del(QEMUTimer* t) {
    if (t) {
        t->armed = false;
        native_refresh_deadline(t->owner);
    }
}
void timer_free(QEMUTimer* t) {
    if (!t)
        return;
    QEMUTimer** p = &t->owner->timers;
    while (*p && *p != t)
        p = &(*p)->next;
    g_assert(*p == t);
    *p = t->next;
    NativeMachine* m = t->owner;
    free(t);
    native_refresh_deadline(m);
}
void native_advance(NativeMachine* m, uint64_t target) {
    if (target < m->now)
        return;
    unsigned events = 0;
    while (m->next_deadline != UINT64_MAX && m->next_deadline <= target) {
        if (++events > 1000000) {
            m->timer_fault = true;
            return;
        }
        QEMUTimer* selected = NULL;
        for (QEMUTimer* t = m->timers; t; t = t->next)
            if (t->armed && (!m->powered_off || t->always_on) && t->deadline == m->next_deadline) {
                selected = t;
                break;
            }
        if (!selected) {
            native_refresh_deadline(m);
            continue;
        }
        if (selected->deadline > m->now)
            m->now = selected->deadline;
        selected->armed = false;
        native_refresh_deadline(m);
        selected->callback(selected->opaque);
        /* Power-on executes outside the active device callback and native
         * context. Stop exactly at the always-on wake event. */
        if (m->power_on_pending)
            return;
        if (m->now > target)
            target = m->now;
    }
    m->now = target;
}
void qemu_clock_advance_virtual_time(int64_t t) {
    g_assert(current);
    if (t >= 0)
        native_advance(current, (uint64_t)t);
}
void native_request_poweroff(void) {
    g_assert(current);
    current->power_off_pending = true;
}
bool native_request_poweron(void) {
    g_assert(current);
    if (!current->powered_off || (!current->boot_from_nand && !current->boot_from_rom))
        return false;
    current->power_on_pending = true;
    return true;
}
void qemu_system_reset_request(int cause) {
    (void)cause;
    g_assert(current);
    current->reset_pending = true;
}

/* A rate is freq/rate_divisor Hz. Keep the sub-tick remainder exactly
 * at this rate; round only the deadline to a whole nanosecond. */
static uint64_t ptimer_tick_units(const ptimer_state* p) {
    return NS_PER_SEC * (uint64_t)p->rate_divisor;
}
static __uint128_t ptimer_elapsed(const ptimer_state* p, uint64_t now) {
    return (__uint128_t)(now - p->started_ns) * p->freq + p->phase;
}
static uint64_t counter_delay(ptimer_state* p) {
    uint64_t count = p->count ? p->count : 1;
    __uint128_t ticks = (__uint128_t)count * ptimer_tick_units(p) - p->phase;
    uint64_t delay = (uint64_t)((ticks + p->freq - 1) / p->freq);
    return MAX(UINT64_C(1), delay);
}
static void ptimer_schedule(ptimer_state* p) {
    if (p->running && p->freq) {
        p->started_ns = p->timer->owner->now;
        timer_mod(p->timer, (int64_t)(p->started_ns + counter_delay(p)));
    } else
        timer_del(p->timer);
}
static void ptimer_expire(void* opaque) {
    ptimer_state* p = opaque;
    if (!p->running)
        return;
    const uint64_t count = p->count ? p->count : 1;
    const __uint128_t elapsed = ptimer_elapsed(p, p->timer->deadline);
    const __uint128_t duration = (__uint128_t)count * ptimer_tick_units(p);
    p->count = 0;
    p->phase = 0;
    if (p->oneshot) {
        p->running = false;
    } else {
        p->count = p->limit;
        if (elapsed >= duration)
            p->phase = (uint64_t)((elapsed - duration) % ptimer_tick_units(p));
    }
    p->callback(p->opaque);
    if (p->running && !p->timer->armed)
        ptimer_schedule(p);
}
ptimer_state* ptimer_init(void (*cb)(void*), void* opaque, unsigned policy) {
    ptimer_state* p = native_calloc_bytes(sizeof(*p));
    p->callback = cb;
    p->opaque = opaque;
    p->policy = policy;
    p->freq = 1;
    p->rate_divisor = 1;
    p->timer = timer_new_ns(0, ptimer_expire, p);
    p->next = current->ptimers;
    current->ptimers = p;
    return p;
}
void ptimer_free(ptimer_state* p) {
    if (!p)
        return;
    NativeMachine* m = p->timer->owner;
    ptimer_state** link = &m->ptimers;
    while (*link && *link != p)
        link = &(*link)->next;
    g_assert(*link == p);
    *link = p->next;
    timer_free(p->timer);
    free(p);
}
uint64_t ptimer_get_count(ptimer_state* p) {
    if (!p->timer->armed || !p->freq)
        return p->count;
    const __uint128_t ticks = ptimer_elapsed(p, p->timer->owner->now) / ptimer_tick_units(p);
    return ticks < p->count ? p->count - (uint64_t)ticks : 0;
}
/* The USB counter exposes the current tick inclusively after its first
 * boundary; observing it must not reload the timer or extend its deadline. */
uint64_t native_ptimer_visible_count(ptimer_state* p) {
    uint64_t count = ptimer_get_count(p);
    if (p->timer->armed && p->freq && (p->policy & PTIMER_POLICY_NO_COUNTER_ROUND_DOWN)) {
        uint64_t now = p->timer->owner->now;
        if (now > p->started_ns && now < p->timer->deadline) {
            const __uint128_t elapsed = ptimer_elapsed(p, now);
            const __uint128_t total = (__uint128_t)p->count * ptimer_tick_units(p);
            if (elapsed < total)
                count = (uint64_t)((total - elapsed) / ptimer_tick_units(p)) + 1;
        }
    }
    return count;
}
/* Sample count and phase together before changing a running clock. */
static void ptimer_capture(ptimer_state* p) {
    if (p->timer->armed && p->freq) {
        const __uint128_t elapsed = ptimer_elapsed(p, p->timer->owner->now);
        p->count = ptimer_get_count(p);
        p->phase = p->count ? (uint64_t)(elapsed % ptimer_tick_units(p)) : 0;
    }
}
void ptimer_transaction_begin(ptimer_state* p) {
    if (!p->transaction) {
        ptimer_capture(p);
        timer_del(p->timer);
        p->transaction = true;
    }
}
void ptimer_transaction_commit(ptimer_state* p) {
    p->transaction = false;
    ptimer_schedule(p);
}
void native_ptimer_set_rate(ptimer_state* p, uint32_t numerator, uint32_t divisor) {
    g_assert(divisor != 0);
    if (p->freq == numerator && p->rate_divisor == divisor)
        return;
    if (!p->transaction)
        ptimer_capture(p);
    /* A retune retains progress through the current input tick. */
    p->phase = (uint64_t)((__uint128_t)p->phase * divisor / p->rate_divisor);
    p->rate_divisor = divisor;
    p->freq = numerator;
    if (!p->transaction)
        ptimer_schedule(p);
}
void ptimer_set_freq(ptimer_state* p, uint32_t f) {
    native_ptimer_set_rate(p, f, 1);
}
void ptimer_set_limit(ptimer_state* p, uint64_t lim, int reload) {
    if (!p->transaction)
        ptimer_capture(p);
    p->limit = lim;
    if (reload) {
        p->count = lim;
        p->phase = 0;
    }
    if (!p->transaction)
        ptimer_schedule(p);
}
/* A periodic expiry callback can change the next interval without losing the
 * fractional input-clock progress beyond the rounded event timestamp. */
void native_ptimer_reload_period(ptimer_state* p, uint64_t ticks) {
    g_assert(p->running && !p->timer->armed && !p->transaction && ticks);
    p->limit = p->count = ticks;
}
void ptimer_set_count(ptimer_state* p, uint64_t n) {
    p->count = n;
    p->phase = 0;
    if (!p->transaction)
        ptimer_schedule(p);
}
void ptimer_run(ptimer_state* p, int oneshot) {
    if (!p->transaction)
        ptimer_capture(p);
    p->oneshot = !!oneshot;
    p->running = true;
    if (!p->transaction)
        ptimer_schedule(p);
}
void ptimer_stop(ptimer_state* p) {
    ptimer_capture(p);
    p->running = false;
    timer_del(p->timer);
}

MemTxResult address_space_rw(AddressSpace* as, hwaddr addr, MemTxAttrs attrs, void* buffer,
                             size_t len, bool write) {
    (void)as;
    (void)attrs;
    g_assert(current);
    if (addr > UINT32_MAX || len > UINT32_MAX + UINT64_C(1) - addr)
        return MEMTX_ERROR;
    uint8_t* bytes = buffer;
    for (size_t i = 0; i < len;) {
        uint32_t v = 0;
        unsigned width = (len - i >= 4 && !(addr & 3)) ? 4 : (len - i >= 2 && !(addr & 1)) ? 2 : 1;
        if (write) {
            for (unsigned j = 0; j < width; j++)
                v |= (uint32_t)bytes[i + j] << (8 * j);
            if (!native_bus_write(current, (uint32_t)addr, width, v))
                return MEMTX_ERROR;
        } else {
            if (!native_bus_read(current, (uint32_t)addr, width, &v))
                return MEMTX_ERROR;
            for (unsigned j = 0; j < width; j++)
                bytes[i + j] = (uint8_t)(v >> (8 * j));
        }
        i += width;
        addr += width;
    }
    return MEMTX_OK;
}
MemTxResult address_space_read(AddressSpace* as, hwaddr a, MemTxAttrs attrs, void* b, size_t n) {
    return address_space_rw(as, a, attrs, b, n, false);
}
MemTxResult address_space_write(AddressSpace* as, hwaddr a, MemTxAttrs attrs, const void* b,
                                size_t n) {
    return address_space_rw(as, a, attrs, (void*)b, n, true);
}

int blk_set_perm(BlockBackend* b, uint64_t perm, uint64_t shared, Error** err) {
    (void)b;
    (void)perm;
    (void)shared;
    (void)err;
    return 0;
}
int64_t blk_getlength(BlockBackend* b) {
    return b ? (int64_t)b->length : -1;
}
void* blk_blockalign(BlockBackend* b, size_t n) {
    (void)b;
    return native_alloc(n);
}
int blk_pread(BlockBackend* b, int64_t a, size_t n, void* p, int flags) {
    (void)flags;
    if (!b || a < 0 || (uint64_t)a > b->length || n > b->length - (size_t)a)
        return -EIO;
    memcpy(p, b->data + a, n);
    return 0;
}
int blk_pwrite(BlockBackend* b, int64_t a, size_t n, const void* p, int flags) {
    (void)flags;
    if (!b || a < 0 || (uint64_t)a > b->length || n > b->length - (size_t)a)
        return -EIO;
    memcpy(b->data + a, p, n);
    return 0;
}
int blk_flush(BlockBackend* b) {
    return b ? 0 : -EIO;
}
int blk_truncate(BlockBackend* b, int64_t n, bool exact, int mode, int flags, Error** err) {
    (void)exact;
    (void)mode;
    (void)flags;
    if (!b || n < 0 || (uint64_t)n > 256 * MiB) {
        error_setg(err, "invalid virtual NAND size");
        return -EIO;
    }
    if ((size_t)n > b->capacity) {
        uint8_t* p = realloc(b->data, (size_t)n);
        if (!p) {
            error_setg(err, "out of memory");
            return -ENOMEM;
        }
        b->data = p;
        b->capacity = (size_t)n;
    }
    if ((size_t)n > b->length)
        memset(b->data + b->length, 0xff, (size_t)n - b->length);
    b->length = (size_t)n;
    return 0;
}
bool qemu_chr_fe_backend_connected(CharBackend* c) {
    return c && c->capture;
}
int qemu_chr_fe_write_all(CharBackend* c, const uint8_t* p, int n) {
    if (n < 0)
        return -1;
    if (c && c->capture && n) {
        NativeSerial* capture = c->capture;
        size_t count = MIN((size_t)n, sizeof(capture->bytes) - capture->length);
        memcpy(capture->bytes + capture->length, p, count);
        capture->length += count;
        capture->dropped += (uint64_t)n - count;
    }
    return n;
}
void qemu_chr_fe_accept_input(CharBackend* c) {
    (void)c;
}
void qemu_chr_fe_set_handlers(CharBackend* c, int (*can)(void*),
                              void (*receive)(void*, const uint8_t*, int),
                              void (*event)(void*, QEMUChrEvent), void* changed, void* opaque,
                              void* ctx, bool open) {
    (void)event;
    (void)changed;
    (void)ctx;
    (void)open;
    c->opaque = opaque;
    c->can_receive = can;
    c->receive = receive;
}
bool AUD_register_card(const char* n, QEMUSoundCard* c, Error** e) {
    (void)n;
    (void)c;
    (void)e;
    return false;
}
SWVoiceIn* AUD_open_in(QEMUSoundCard* c, void* v, const char* n, void* o, void* cb,
                       struct audsettings* a) {
    (void)c;
    (void)v;
    (void)n;
    (void)o;
    (void)cb;
    (void)a;
    return NULL;
}
SWVoiceOut* AUD_open_out(QEMUSoundCard* c, void* v, const char* n, void* o, void* cb,
                         struct audsettings* a) {
    (void)c;
    (void)v;
    (void)n;
    (void)o;
    (void)cb;
    (void)a;
    return NULL;
}
int AUD_read(SWVoiceIn* v, void* p, int n) {
    (void)v;
    (void)p;
    (void)n;
    return 0;
}
int AUD_write(SWVoiceOut* v, const void* p, int n) {
    (void)v;
    (void)p;
    return n;
}
void AUD_set_active_in(SWVoiceIn* v, bool a) {
    (void)v;
    (void)a;
}
void AUD_set_active_out(SWVoiceOut* v, bool a) {
    (void)v;
    (void)a;
}
void AUD_log(const char* n, const char* fmt, ...) {
    (void)n;
    (void)fmt;
}
I2CBus* i2c_init_bus(DeviceState* d, const char* n) {
    (void)d;
    (void)n;
    return native_calloc_bytes(sizeof(I2CBus));
}
int i2c_start_send(I2CBus* b, uint8_t a) {
    b->active = a == 0x50;
    b->read = false;
    b->expect_address = true;
    return !b->active;
}
int i2c_start_recv(I2CBus* b, uint8_t a) {
    b->active = a == 0x50;
    b->read = true;
    return !b->active;
}
int i2c_send(I2CBus* b, uint8_t v) {
    if (!b->active || b->read)
        return 1;
    if (b->expect_address) {
        b->cursor = v;
        b->expect_address = false;
    } else
        b->bytes[b->cursor++] = v;
    return 0;
}
int i2c_recv(I2CBus* b) {
    return b->active && b->read ? b->bytes[b->cursor++] : 0xff;
}
void i2c_end_transfer(I2CBus* b) {
    b->active = false;
}
void i2c_nack(I2CBus* b) {
    (void)b;
}
