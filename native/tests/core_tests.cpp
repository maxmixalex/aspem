// SPDX-License-Identifier: GPL-2.0-or-later
#include "aspem/machine.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
static void check(bool value, const char* msg) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}
int main() {
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> machine(
        aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(machine != nullptr, "machine creation");
    check(aspem_machine_devices(machine.get()) == 27, "27 peripheral instances");
    std::uint32_t value = 0;
    check(aspem_machine_write(machine.get(), 0x1234, 4, 0x12345678), "SRAM write");
    check(aspem_machine_read(machine.get(), 0x81234, 4, &value) && value == 0x12345678,
          "SRAM alias");
    check(aspem_machine_read(machine.get(), 0x800c2000, 4, &value) && value == 0x80000c12,
          "DFLPT fixed entry");
    check(!aspem_machine_write(machine.get(), 0xffff0000, 4, 0), "ROM read-only");
    check(aspem_machine_nand_size(machine.get()) >= 128U * 1024U * 1024U, "NAND allocation");
    // MOV r0,#7; MOV r1,#8; MUL r2,r0,r1; MRC p15,0,r3,c0,c0,0; CLZ r4,r2; B .
    const std::array<std::uint8_t, 24> program{7,    0,    0xa0, 0xe3, 8,    0x10, 0xa0, 0xe3,
                                               0x90, 1,    2,    0xe0, 0x10, 0x3f, 0x10, 0xee,
                                               0x12, 0x4f, 0x6f, 0xe1, 0xfe, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(machine.get(), program.data(), program.size(), 0),
          "load program");
    check(aspem_machine_run(machine.get(), 5), "execute ARMv5");
    AspemArmState state{};
    aspem_machine_state(machine.get(), &state);
    check(state.registers[2] == 56, "ARM multiply");
    check(state.registers[3] == 0x41069265, "ARM926 identification");
    check(state.registers[4] == 26, "ARMv5 CLZ");
    check(aspem_machine_advance(machine.get(), 1000000), "clock advance");
    std::array<std::uint8_t, ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT> frame{};
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()), "frame access");
    check(aspem_machine_key(machine.get(), 0, true), "key press");
    check(aspem_machine_key(machine.get(), 0, false), "key release");
    // INT_WAIT alone cannot stop the processor. WFI gates it, and a
    // pending enabled ICOLL source wakes it even with ARM IRQ masked.
    const std::array<std::uint8_t, 16> wait_program{0,  0,    0xa0, 0xe3, 0x90, 0x0f, 0x07, 0xee,
                                                    42, 0x10, 0xa0, 0xe3, 0xfe, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(machine.get(), wait_program.data(), wait_program.size(), 0),
          "load WFI program");
    check(aspem_machine_write(machine.get(), 0x80000028, 4, 0xc0010000), "enable ICOLL");
    check(aspem_machine_write(machine.get(), 0x80040024, 4, 0x1000), "permit CPU clock gating");
    check(aspem_machine_run(machine.get(), 1), "execute before WFI");
    aspem_machine_state(machine.get(), &state);
    check(state.registers[15] == 4 && !state.sleeping, "WAIT bit alone must not gate CPU");
    check(aspem_machine_run(machine.get(), 1), "execute WFI");
    aspem_machine_state(machine.get(), &state);
    check(state.registers[15] == 8 && state.sleeping, "WFI sleeps at next instruction");
    AspemActivity activity{};
    aspem_machine_activity(machine.get(), &activity);
    const auto gated_before = activity.gated_slots;
    check(!activity.clock_running, "clock gated after WFI");
    check(aspem_machine_run(machine.get(), 20), "advance gated CPU");
    aspem_machine_activity(machine.get(), &activity);
    check(activity.gated_slots == gated_before + 20, "gated slots counted");
    check(aspem_machine_write(machine.get(), 0x80000060, 4, 0xc), "assert enabled soft IRQ");
    check(aspem_machine_write(machine.get(), 0x80000068, 4, 8), "clear soft IRQ");
    check(aspem_machine_run(machine.get(), 1), "execute after wake and IRQ clear");
    aspem_machine_state(machine.get(), &state);
    check(state.registers[1] == 42 && !state.sleeping, "wake remains effective after IRQ clear");
    std::uint64_t dropped = 0;
    std::uint8_t byte = 0;
    check(aspem_machine_write(machine.get(), 0x80070000, 4, 'A'), "debug UART TX");
    check(aspem_machine_serial(machine.get(), 0, &byte, 1, &dropped) == 0,
          "capture observes TX completion, not enqueue");
    check(aspem_machine_advance(machine.get(), 1000000), "complete UART TX");
    check(aspem_machine_serial(machine.get(), 0, &byte, 1, &dropped) == 1 && byte == 'A' &&
              dropped == 0,
          "debug UART capture");
    std::puts("PASS: native SoC, SRAM mirror, DFLPT, ROM protection, ARM926, timer, LCD and input");
}
