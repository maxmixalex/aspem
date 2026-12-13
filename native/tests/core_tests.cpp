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
    // Physical contacts are external to GPIO reset. A simultaneous key chord
    // affects the independent ON/C pin and the selected matrix column.
    check(!aspem_machine_key(machine.get(), 5, true), "reject unused matrix column");
    check(!aspem_machine_key(machine.get(), 81, true), "reject nonexistent ON/C neighbor");
    check(aspem_machine_key(machine.get(), 64, true), "hold shift");
    check(aspem_machine_key(machine.get(), 80, true), "hold ON/C");
    check(aspem_machine_read(machine.get(), 0x80018500, 4, &value) && (value & (1u << 14)),
          "ON/C is independent of matrix scan");
    check(aspem_machine_write(machine.get(), 0x80018604, 4, 1u << 20), "drive shift row low");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && !(value & (1u << 23)),
          "shift column low during scan");
    check(aspem_machine_write(machine.get(), 0x80018004, 4, 0x80000000), "PINCTRL soft reset");
    check(aspem_machine_read(machine.get(), 0x80018500, 4, &value) && (value & (1u << 14)),
          "external ON/C survives reset");
    check(aspem_machine_write(machine.get(), 0x80018008, 4, 0xc0000000), "ungate PINCTRL");
    check(aspem_machine_write(machine.get(), 0x80018604, 4, 1u << 20), "rescan held shift");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && !(value & (1u << 23)),
          "held shift survives reset");
    check(aspem_machine_key(machine.get(), 80, false), "release ON/C");
    check(aspem_machine_key(machine.get(), 64, false), "release shift");
    check(aspem_machine_read(machine.get(), 0x80018500, 4, &value) && !(value & (1u << 14)),
          "ON/C released");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && (value & (1u << 23)),
          "shift released");
    // One physical cable transition feeds both external detection circuits.
    check(aspem_machine_write(machine.get(), 0x80044014, 4, 2), "enable power comparator");
    check(aspem_machine_write(machine.get(), 0x80044004, 4, 8), "enable VBUS IRQ");
    check(aspem_machine_write(machine.get(), 0x8007c038, 4, 0xc0000000), "enable USB PHY");
    check(aspem_machine_write(machine.get(), 0x8007c034, 4, 0x810), "enable PHY detect and IRQ");
    check(aspem_machine_set_usb_connected(machine.get(), true), "connect host cable");
    check(aspem_machine_read(machine.get(), 0x800440b0, 4, &value) && (value & 0x12) == 0x12,
          "VBUS voltage visible to POWER");
    check(aspem_machine_read(machine.get(), 0x8007c040, 4, &value) && (value & 0x40),
          "host presence visible to PHY");
    check(aspem_machine_read(machine.get(), 0x80000040, 4, &value) && (value & 0x1008) == 0x1008,
          "both peripheral IRQs reach ICOLL");
    check(aspem_machine_set_usb_connected(machine.get(), false), "disconnect host cable");
    check(aspem_machine_read(machine.get(), 0x800440b0, 4, &value) && !(value & 0x12),
          "POWER sees cable removed");
    check(aspem_machine_read(machine.get(), 0x8007c040, 4, &value) && !(value & 0x40),
          "PHY sees cable removed");
    // Battery is an external analog input. The guest's conversion, not the
    // host setting operation, updates LRADC and the POWER monitor.
    check(!aspem_machine_set_battery_adc(machine.get(), 4096), "reject invalid ADC code");
    check(aspem_machine_set_battery_adc(machine.get(), 2304), "set raw battery input");
    check(aspem_machine_read(machine.get(), 0x800500c0, 4, &value) && (value & 0x3ffff) == 2748,
          "no fabricated ADC conversion");
    check(aspem_machine_write(machine.get(), 0x80050000, 4, 0), "enable LRADC");
    check(aspem_machine_write(machine.get(), 0x80050130, 4, 1u << 20), "enable automatic monitor");
    check(aspem_machine_write(machine.get(), 0x80050000, 4, 1u << 7), "sample battery");
    check(aspem_machine_read(machine.get(), 0x800500c0, 4, &value) && (value & 0x3ffff) == 2304,
          "guest conversion observes external battery ADC");
    check(aspem_machine_read(machine.get(), 0x800440d0, 4, &value) &&
              ((value >> 16) & 0x3ff) == 130,
          "automatic conversion updates POWER monitor");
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
    // Display enable and panel sleep are independent. DDRAM survives sleep.
    auto command = [&](uint8_t cmd) {
        check(aspem_machine_write(machine.get(), 0x80030000, 4, 0x00030001), "panel command mode");
        check(aspem_machine_write(machine.get(), 0x800300b0, 1, cmd), "panel command");
    };
    check(aspem_machine_write(machine.get(), 0x80030008, 4, 0xc0000000), "ungate LCDIF");
    command(0x29);
    aspem_machine_activity(machine.get(), &activity);
    check(!activity.display_on, "display enable alone must not exit sleep");
    command(0x11);
    aspem_machine_activity(machine.get(), &activity);
    check(activity.display_on, "sleep out reveals enabled display");
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()) && frame[0] == 0,
          "visible panel contents");
    command(0x10);
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()) && frame[0] == 255,
          "sleep blanks panel");
    command(0x11);
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()) && frame[0] == 0,
          "sleep retains DDRAM");
    command(0x28);
    command(0x11);
    aspem_machine_activity(machine.get(), &activity);
    check(!activity.display_on, "sleep out does not override display off");
    command(0x29);
    command(0x01);
    aspem_machine_activity(machine.get(), &activity);
    check(!activity.display_on, "panel software reset enters sleep");
    // Split unlock followed by two 32-bit control writes is the stock PMU
    // shutdown transaction. An ordinary unkeyed write still has no effect.
    constexpr uint32_t reset = 0x800440e0;
    check(aspem_machine_write(machine.get(), reset, 4, 1), "unkeyed reset write");
    check(!aspem_machine_powered_off(machine.get()), "reject unkeyed shutdown");
    check(aspem_machine_write(machine.get(), reset + 2, 2, 0x3e76), "wrong key");
    check(aspem_machine_write(machine.get(), reset, 2, 1), "unkeyed halfword");
    check(!aspem_machine_powered_off(machine.get()), "reject wrong halfword key");
    check(aspem_machine_write(machine.get(), reset + 2, 2, 0x3e77), "unlock upper lane");
    check(aspem_machine_read(machine.get(), reset + 2, 2, &value) && value == 0,
          "unlock lane is write-only");
    check(aspem_machine_write(machine.get(), reset, 4, 2), "set PWD_OFF");
    check(!aspem_machine_powered_off(machine.get()), "PWD_OFF alone is not software shutdown");
    check(aspem_machine_key(machine.get(), 80, true), "hold ON/C during poweroff");
    check(aspem_machine_write(machine.get(), reset, 4, 3), "request software shutdown");
    check(aspem_machine_powered_off(machine.get()), "poweroff is not WFI");
    aspem_machine_state(machine.get(), &state);
    const auto stopped = state.instructions;
    const auto time_before_off = aspem_machine_time(machine.get());
    check(aspem_machine_run(machine.get(), 50000000), "advance one second while off");
    aspem_machine_state(machine.get(), &state);
    check(state.instructions == stopped, "powered off CPU executes no instructions");
    check(aspem_machine_time(machine.get()) == time_before_off + 1000000000,
          "virtual wall time advances while off");
    check(aspem_machine_key(machine.get(), 80, true), "held ON/C is not a wake edge");
    check(aspem_machine_powered_off(machine.get()), "held ON/C does not reboot");
    check(aspem_machine_key(machine.get(), 80, false), "release ON/C after shutdown");
    check(aspem_machine_load_sram(machine.get(), program.data(), program.size(), 0),
          "explicit boot restarts SRAM machine");
    check(!aspem_machine_powered_off(machine.get()), "explicit boot clears poweroff");
    std::puts("PASS: native SoC, SRAM mirror, DFLPT, ROM protection, ARM926, timer, LCD and input");
}
