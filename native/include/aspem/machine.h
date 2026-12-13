/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ASPEM_MACHINE_H
#define ASPEM_MACHINE_H
#include "aspem/arm926.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct NativeMachine AspemMachine;
typedef struct {
    size_t dram_bytes;
    const char* nand_profile;
    const uint8_t* nand_image;
    size_t nand_size;
    uint32_t chip_id;
} AspemMachineConfig;
typedef struct {
    uint32_t entry, argument;
    int ncb_block, ldlb_block;
} AspemBootInfo;
typedef struct {
    uint32_t commands_executed, calls_returned;
    uint64_t call_steps;
    char message[160];
} AspemBootProgress;
void aspem_machine_boot_progress(const AspemMachine* machine, AspemBootProgress* progress);

bool aspem_machine_load_sb(AspemMachine* machine, const uint8_t* data, size_t size,
                           AspemBootInfo* info);
bool aspem_machine_boot_nand(AspemMachine* machine, AspemBootInfo* info);
bool aspem_machine_read_nand(const AspemMachine* machine, size_t offset, uint8_t* data,
                             size_t size);
#define ASPEM_LCD_WIDTH 256
#define ASPEM_LCD_HEIGHT 128
AspemMachine* aspem_machine_create(const AspemMachineConfig* config);
void aspem_machine_destroy(AspemMachine* machine);
bool aspem_machine_load_sram(AspemMachine* machine, const uint8_t* data, size_t length,
                             uint32_t entry);
bool aspem_machine_load_rom(AspemMachine* machine, const uint8_t* data, size_t length);
bool aspem_machine_read(AspemMachine* machine, uint32_t address, unsigned width, uint32_t* value);
bool aspem_machine_write(AspemMachine* machine, uint32_t address, unsigned width, uint32_t value);
bool aspem_machine_run(AspemMachine* machine, uint64_t steps);
bool aspem_machine_advance(AspemMachine* machine, uint64_t ns);
bool aspem_machine_next_event(AspemMachine* machine);
uint64_t aspem_machine_time(const AspemMachine* machine);
uint64_t aspem_machine_slots(const AspemMachine* machine);
void aspem_machine_state(const AspemMachine* machine, AspemArmState* state);
bool aspem_machine_input(AspemMachine* machine, uint32_t base, const char* bank, unsigned index,
                         bool level);
bool aspem_machine_key(AspemMachine* machine, unsigned key, bool pressed);
bool aspem_machine_frame(const AspemMachine* machine, uint8_t* pixels, size_t length);
size_t aspem_machine_nand_size(const AspemMachine* machine);
bool aspem_machine_copy_nand(const AspemMachine* machine, uint8_t* image, size_t length);
unsigned aspem_machine_devices(const AspemMachine* machine);
#ifdef __cplusplus
}
#endif
#endif
