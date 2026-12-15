/* SPDX-License-Identifier: MIT
 * ARM execution core adapted from Orchard d944100c; see licenses/Orchard-MIT.txt.
 * The host owns memory, time and all peripheral state.
 */
#ifndef ASPEM_ARM926_H
#define ASPEM_ARM926_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct AspemArm AspemArm;
/* C API status retains its native enum ABI across C and C++. */
typedef enum { // NOLINT(performance-enum-size)
    ASPEM_ARM_OK = 0,
    ASPEM_ARM_BAD_ARGUMENT,
    ASPEM_ARM_BAD_ROM_SIZE,
    ASPEM_ARM_BAD_ROM_FORMAT,
    ASPEM_ARM_NO_ROM,
    ASPEM_ARM_UNSUPPORTED_INSTRUCTION,
    ASPEM_ARM_UNSUPPORTED_CP15,
    ASPEM_ARM_UNIMPLEMENTED_MMIO,
    ASPEM_ARM_UNIMPLEMENTED_FLASH,
    ASPEM_ARM_UNPREDICTABLE,
    ASPEM_ARM_IO_FULL,
    ASPEM_ARM_UNSUPPORTED_ENDIAN,
    ASPEM_ARM_UNSUPPORTED_LCD,
    ASPEM_ARM_BUS_ERROR,
    ASPEM_ARM_UNIMPLEMENTED_RESET, /* Retained legacy checkpoint diagnostic; WDT now propagates. */
    ASPEM_ARM_GPIO_CONTENTION,
    ASPEM_ARM_UNRESOLVED_ANALOG,
    ASPEM_ARM_UNSUPPORTED_USB
} AspemArmStatus;
typedef struct {
    AspemArmStatus status;
    uint32_t pc;
    uint32_t instruction;
    uint32_t address;
    uint32_t detail;
} AspemArmStop;
typedef bool (*AspemArmRead)(void* context, uint32_t address, unsigned width, uint32_t* value);
typedef bool (*AspemArmWrite)(void* context, uint32_t address, unsigned width, uint32_t value);
typedef struct {
    void* context;
    AspemArmRead read;
    AspemArmWrite write;
} AspemArmBus;
typedef struct {
    uint32_t registers[16], cpsr, control, ttb, domain, dfsr, ifsr, far, pid;
    uint64_t instructions, exceptions;
    bool sleeping;
    AspemArmStop stop;
} AspemArmState;
/* CPU data-path observation, excluding fetch, table walks and DMA. The
 * original VA is retained; physical is the aligned bus address if known.
 * Value is the width-masked bus value or attempted write, not a rotated LDR. */
typedef enum { // NOLINT(performance-enum-size)
    ASPEM_DATA_OK,
    ASPEM_DATA_ALIGNMENT,
    ASPEM_DATA_TRANSLATION,
    ASPEM_DATA_BUS
} AspemDataResult;
typedef struct {
    uint32_t virtual_address, physical_address, width, value, fault_status, fault_address;
    AspemDataResult result;
    AspemArmStatus stop_status;
    bool write, user, has_physical, has_value, has_fault;
} AspemArmDataAccess;
AspemArm* aspem_arm_create(AspemArmBus bus);
void aspem_arm_destroy(AspemArm* arm);
void aspem_arm_reset(AspemArm* arm, uint32_t entry, bool thumb, bool high_vectors);
void aspem_arm_boot_argument(AspemArm* arm, uint32_t argument);
/* Functional ROM entry into ordinary guest code. No guest result is fabricated. */
void aspem_arm_boot_enter(AspemArm* arm, uint32_t entry, uint32_t argument, bool call,
                          uint32_t stack, uint32_t return_address);
void aspem_arm_set_irq(AspemArm* arm, bool irq, bool fiq);
/* Architectural WFI state, distinct from SoC clock permission. */
bool aspem_arm_waiting(const AspemArm* arm);
void aspem_arm_wake(AspemArm* arm);
bool aspem_arm_step(AspemArm* arm);
void aspem_arm_state(const AspemArm* arm, AspemArmState* state);
/* Portable CPU/MMU component only: no memory, timers or peripheral state.
 * Fixed versioned LE format. The caller must use a completed host-call
 * boundary and provide the same guest memory separately. Decode is
 * transactional; host bus callbacks and bindings are not serialized. */
size_t aspem_arm_state_size(void);
bool aspem_arm_save_state(const AspemArm* arm, uint8_t* bytes, size_t size);
bool aspem_arm_load_state(AspemArm* arm, const uint8_t* bytes, size_t size);
#ifdef __cplusplus
}
#endif
#endif
