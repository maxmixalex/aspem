/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native STMP3770 device services; no QEMU headers or runtime.
 */
#ifndef ASPEM_PLATFORM_H
#define ASPEM_PLATFORM_H
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "aspem/arm926.h"
typedef uint64_t hwaddr;
typedef int MemTxResult;
typedef unsigned MemTxAttrs;
enum { MEMTX_OK = 0, MEMTX_ERROR = 1 };
#define MEMTXATTRS_UNSPECIFIED 0
#define HWADDR_PRIx PRIx64
#define HWADDR_FMT_plx "%" PRIx64
#define NS_PER_SEC INT64_C(1000000000)
#define NANOSECONDS_PER_SECOND NS_PER_SEC
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define DIV_ROUND_UP(a, b) (((a) / (b)) + ((a) % (b) != 0))
#define ROUND_UP(a, b) (DIV_ROUND_UP(a, b) * (b))
#define MiB (UINT64_C(1024) * 1024)
#define KiB (UINT64_C(1024))
#define g_assert(a)                                                                                \
    do {                                                                                           \
        if (!(a))                                                                                  \
            abort();                                                                               \
    } while (0)
#define g_assert_not_reached() abort()
#define g_free free
#define g_malloc native_alloc
#define g_malloc0 native_calloc_bytes
#define g_new0(t, n) ((t*)native_calloc_bytes(sizeof(t) * (size_t)(n)))
static inline void native_auto_free(void* p) {
    free(*(void**)p);
}
#define g_autofree __attribute__((cleanup(native_auto_free)))
void* native_alloc(size_t bytes);
void* native_calloc_bytes(size_t bytes);
static inline uint32_t ldl_le_p(const void* ptr) {
    const uint8_t* p = ptr;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint32_t ldl_be_p(const void* ptr) {
    const uint8_t* p = ptr;
    return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24;
}
static inline void stl_le_p(void* ptr, uint32_t v) {
    uint8_t* p = ptr;
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (i * 8));
}
static inline uint32_t cpu_to_le32(uint32_t x) {
    uint32_t v;
    stl_le_p(&v, x);
    return v;
}
static inline uint32_t le32_to_cpu(uint32_t x) {
    return ldl_le_p(&x);
}
static inline uint32_t bswap32(uint32_t v) {
    return __builtin_bswap32(v);
}
static inline unsigned ctz32(uint32_t x) {
    return x ? (unsigned)__builtin_ctz(x) : 32;
}
static inline unsigned clz32(uint32_t x) {
    return x ? (unsigned)__builtin_clz(x) : 32;
}
static inline unsigned ctpop32(uint32_t x) {
    return (unsigned)__builtin_popcount(x);
}
static inline uint32_t extract32(uint32_t v, unsigned start, unsigned len) {
    return len == 32 ? v : (v >> start) & ((UINT32_C(1) << len) - 1);
}
static inline uint32_t deposit32(uint32_t v, unsigned start, unsigned len, uint32_t val) {
    uint32_t mask = len == 32 ? UINT32_MAX : ((UINT32_C(1) << len) - 1) << start;
    return (v & ~mask) | ((val << start) & mask);
}
static inline uint64_t muldiv64(uint64_t a, uint32_t b, uint32_t c) {
    return c ? (uint64_t)(((__uint128_t)a * b) / c) : 0;
}
typedef struct NativeMachine NativeMachine;
typedef struct NativeDevice DeviceState;
typedef DeviceState Object;
typedef DeviceState SysBusDevice;
typedef struct NativeDeviceType NativeDeviceType;
typedef struct NativeError {
    char message[256];
} Error;
typedef struct NativeTimer QEMUTimer;
typedef struct NativePTimer ptimer_state;
typedef struct NativeBlock BlockBackend;
typedef void (*NativeIrqHandler)(void*, int, int);
typedef struct NativeIrq {
    NativeIrqHandler handler;
    void* opaque;
    int index;
    int level;
}* qemu_irq;
typedef struct {
    uint64_t (*read)(void*, hwaddr, unsigned);
    void (*write)(void*, hwaddr, uint64_t, unsigned);
    MemTxResult (*read_with_attrs)(void*, hwaddr, uint64_t*, unsigned, MemTxAttrs);
    MemTxResult (*write_with_attrs)(void*, hwaddr, uint64_t, unsigned, MemTxAttrs);
    int endianness;
    struct {
        unsigned min_access_size, max_access_size;
        bool unaligned;
    } valid, impl;
} MemoryRegionOps;
typedef struct {
    const MemoryRegionOps* ops;
    void* opaque;
    uint64_t size;
} MemoryRegion;
enum { DEVICE_NATIVE_ENDIAN = 0, DEVICE_LITTLE_ENDIAN = 0 };
typedef struct {
    const char* name;
    unsigned count;
    struct NativeIrq* inputs;
} NativeInputBank;
struct NativeDevice {
    const NativeDeviceType* type;
    NativeMachine* owner;
    MemoryRegion* region;
    uint32_t base;
    qemu_irq* outputs[64];
    unsigned output_count;
    NativeInputBank banks[8];
    unsigned bank_count;
};
struct NativeDeviceType {
    const char* name;
    size_t bytes;
    void (*init)(Object*);
    void (*defaults)(DeviceState*);
    void (*realize)(DeviceState*, Error**);
    void (*reset)(DeviceState*);
    void (*finalize)(Object*);
    void (*unrealize)(DeviceState*);
    /* Copy guest-owned state into an independently realized device. */
    bool (*copy_state)(DeviceState*, const DeviceState*);
    /* Optional portable guest fields; also used for native fork. */
    const struct NativeStateField* state_fields;
    size_t state_field_count;
    uint32_t state_version;
    bool (*validate_state)(const DeviceState*);
    /* Optional realized byte buffers, with lengths checked before loading. */
    const struct NativeStateBlob* state_blobs;
    size_t state_blob_count;
    bool (*state_compatible)(const DeviceState* target, const DeviceState* decoded);
};
#define OBJECT(x) ((Object*)(x))
#define DEVICE(x) ((DeviceState*)(x))
#define SYS_BUS_DEVICE(x) ((SysBusDevice*)(x))
#define OBJECT_DECLARE_SIMPLE_TYPE(T, CAST)                                                        \
    typedef struct T T;                                                                            \
    static inline T* CAST(void* x) {                                                               \
        return (T*)x;                                                                              \
    }
#define LOG_GUEST_ERROR 1
#define LOG_UNIMP 2
#define LOG_TRACE 4
void qemu_log_mask(int mask, const char* format, ...);
void error_setg(Error** errp, const char* format, ...);
void error_free(Error* error);
const char* error_get_pretty(Error* error);
const char* object_get_typename(Object* obj);
void memory_region_init_io(MemoryRegion*, Object*, const MemoryRegionOps*, void*, const char*,
                           uint64_t);
void sysbus_init_mmio(SysBusDevice*, MemoryRegion*);
void sysbus_init_irq(SysBusDevice*, qemu_irq*);
void qdev_init_gpio_in_named(DeviceState*, NativeIrqHandler, const char*, unsigned);
void qdev_init_gpio_in(DeviceState*, NativeIrqHandler, unsigned);
qemu_irq native_input(DeviceState*, const char*, unsigned);
void qemu_set_irq(qemu_irq, int);
void native_connect(DeviceState*, unsigned, qemu_irq);
void native_reset_device(DeviceState*);
DeviceState* native_device_create(NativeMachine*, const NativeDeviceType*, uint32_t);
bool native_device_realize(DeviceState*);
void native_device_destroy(DeviceState*);
#define device_cold_reset(d) native_reset_device(d)
#define QEMU_CLOCK_VIRTUAL 0
#define QEMU_CLOCK_REALTIME 1
#define SHUTDOWN_CAUSE_GUEST_RESET 0
int64_t qemu_clock_get_ns(int clock);
void qemu_clock_advance_virtual_time(int64_t target);
void qemu_system_reset_request(int cause);
QEMUTimer* timer_new_ns(int clock, void (*cb)(void*), void* opaque);
void timer_mod(QEMUTimer*, int64_t);
void timer_del(QEMUTimer*);
void timer_free(QEMUTimer*);
int64_t native_timer_deadline(const QEMUTimer*);
#define PTIMER_POLICY_LEGACY 0
#define PTIMER_POLICY_NO_COUNTER_ROUND_DOWN 1
#define PTIMER_POLICY_TRIGGER_ONLY_ON_DECREMENT 2
#define PTIMER_POLICY_WRAP_AFTER_ONE_PERIOD 4
ptimer_state* ptimer_init(void (*cb)(void*), void* opaque, unsigned policy);
void ptimer_free(ptimer_state*);
void ptimer_transaction_begin(ptimer_state*);
void ptimer_transaction_commit(ptimer_state*);
void ptimer_set_freq(ptimer_state*, uint32_t);
void native_ptimer_set_rate(ptimer_state*, uint32_t numerator, uint32_t divisor);
void ptimer_set_limit(ptimer_state*, uint64_t, int);
void native_ptimer_reload_period(ptimer_state*, uint64_t);
void ptimer_set_count(ptimer_state*, uint64_t);
uint64_t ptimer_get_count(ptimer_state*);
uint64_t native_ptimer_visible_count(ptimer_state*);
void ptimer_run(ptimer_state*, int);
void ptimer_stop(ptimer_state*);
typedef int AddressSpace;
extern AddressSpace address_space_memory;
MemTxResult address_space_read(AddressSpace*, hwaddr, MemTxAttrs, void*, size_t);
MemTxResult address_space_write(AddressSpace*, hwaddr, MemTxAttrs, const void*, size_t);
MemTxResult address_space_rw(AddressSpace*, hwaddr, MemTxAttrs, void*, size_t, bool);
#define BLK_PERM_CONSISTENT_READ 1u
#define BLK_PERM_WRITE 2u
#define BLK_PERM_RESIZE 4u
#define BLK_PERM_ALL 7u
#define BDRV_REQ_ZERO_WRITE 0
#define PREALLOC_MODE_OFF 0
int blk_set_perm(BlockBackend*, uint64_t, uint64_t, Error**);
int64_t blk_getlength(BlockBackend*);
void* blk_blockalign(BlockBackend*, size_t);
int blk_pread(BlockBackend*, int64_t, size_t, void*, int);
int blk_pwrite(BlockBackend*, int64_t, size_t, const void*, int);
int blk_flush(BlockBackend*);
int blk_truncate(BlockBackend*, int64_t, bool, int, int, Error**);
typedef enum { CHR_EVENT_BREAK = 1 } QEMUChrEvent;
#define NATIVE_SERIAL_CAPACITY (64u * 1024u)
typedef struct {
    uint8_t bytes[NATIVE_SERIAL_CAPACITY];
    size_t length;
    uint64_t dropped;
} NativeSerial;
typedef struct {
    void* opaque;
    int (*can_receive)(void*);
    void (*receive)(void*, const uint8_t*, int);
    NativeSerial* capture;
} CharBackend;
bool qemu_chr_fe_backend_connected(CharBackend*);
int qemu_chr_fe_write_all(CharBackend*, const uint8_t*, int);
void qemu_chr_fe_accept_input(CharBackend*);
void qemu_chr_fe_set_handlers(CharBackend*, int (*)(void*), void (*)(void*, const uint8_t*, int),
                              void (*)(void*, QEMUChrEvent), void*, void*, void*, bool);
typedef struct {
    void* state;
} QEMUSoundCard;
typedef struct NativeAudioVoice SWVoiceIn;
typedef struct NativeAudioVoice SWVoiceOut;
enum { AUDIO_FORMAT_S16 = 0, AUDIO_FORMAT_U16 = 1 };
struct audsettings {
    int freq, nchannels, fmt, endianness;
};
bool AUD_register_card(const char*, QEMUSoundCard*, Error**);
SWVoiceIn* AUD_open_in(QEMUSoundCard*, void*, const char*, void*, void*, struct audsettings*);
SWVoiceOut* AUD_open_out(QEMUSoundCard*, void*, const char*, void*, void*, struct audsettings*);
int AUD_read(SWVoiceIn*, void*, int);
int AUD_write(SWVoiceOut*, const void*, int);
void AUD_set_active_in(SWVoiceIn*, bool);
void AUD_set_active_out(SWVoiceOut*, bool);
void AUD_log(const char*, const char*, ...);
typedef struct NativeI2C {
    uint8_t bytes[256], cursor;
    bool active, read, expect_address;
} I2CBus;
int i2c_start_send(I2CBus*, uint8_t);
int i2c_start_recv(I2CBus*, uint8_t);
int i2c_send(I2CBus*, uint8_t);
int i2c_recv(I2CBus*);
void i2c_end_transfer(I2CBus*);
void i2c_nack(I2CBus*);
void native_enter(NativeMachine*);
void native_leave(NativeMachine*);
bool native_bus_read(void*, uint32_t, unsigned, uint32_t*);
bool native_bus_write(void*, uint32_t, unsigned, uint32_t);
void native_advance(NativeMachine*, uint64_t);
void native_refresh_deadline(NativeMachine*);
void native_request_poweroff(void);
bool native_request_poweron(void);
#endif
