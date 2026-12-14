/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ASPEM_MACHINE_INTERNAL_H
#define ASPEM_MACHINE_INTERNAL_H
#include "aspem_platform.h"
#include "aspem/machine.h"
struct NativeTimer {
    NativeMachine* owner;
    void (*callback)(void*);
    void* opaque;
    uint64_t deadline;
    bool armed, always_on;
    struct NativeTimer* next;
};
struct NativePTimer {
    QEMUTimer* timer;
    void (*callback)(void*);
    void* opaque;
    uint64_t count, limit, started_ns;
    uint64_t phase; /* Fraction of one tick in 1/(NS_PER_SEC * rate_divisor) units. */
    uint32_t freq, rate_divisor;
    unsigned policy;
    bool running, oneshot, transaction;
    struct NativePTimer* next;
};
struct NativeBlock {
    uint8_t* data;
    size_t length, capacity;
};
struct NativeMachine {
    AspemArm* cpu;
    AspemBootProgress boot_progress;
    struct NativeBlock nand;
    char* nand_profile;
    uint32_t boot_entry;
    bool boot_thumb, boot_high, boot_loaded, boot_from_rom;
    uint8_t sram[0x80000], rom[0x10000];
    uint8_t* dram;
    size_t dram_size, rom_size;
    uint64_t unbacked_rom_reads;
    uint32_t first_unbacked_rom_address;
    uint32_t dflpt_mpte[8], dflpt_pte_2048;
    DeviceState* devices[40];
    unsigned device_count;
    struct NativeTimer* timers;
    struct NativePTimer* ptimers;
    uint64_t now, next_deadline, ticks, gated_slots;
    NativeSerial serial[2];
    bool irq, fiq, reset_pending, timer_fault;
    bool power_off_pending, powered_off, boot_from_nand, on_pressed;
    bool physical_ecc4, power_on_pending, usb_connected;
    QEMUTimer* vbus_wake_timer;
    unsigned unknown_mmio;
    struct NativeIrq cpu_inputs[4], or_inputs[4];
    bool clock_permitted, icoll_busy, or_levels[4];
    qemu_irq or_output;
    DeviceState *icoll, *clkctrl, *digctl, *gpmi, *lcdif, *pinctrl, *rtc, *power, *usbphy;
};
/* Internal scheduler component. Restore into the same realized topology
 * only as part of an enclosing CPU/device/memory state transaction. */
size_t native_scheduler_state_size(const NativeMachine* m);
bool native_scheduler_save(const NativeMachine* m, uint8_t* bytes, size_t size);
bool native_scheduler_load(NativeMachine* m, const uint8_t* bytes, size_t size);
/* Mutable RAM and default page-table component, excluding ROM and NAND. */
size_t native_memory_state_size(const NativeMachine* m);
bool native_memory_save(const NativeMachine* m, uint8_t* bytes, size_t size);
bool native_memory_load(NativeMachine* m, const uint8_t* bytes, size_t size);
#endif
