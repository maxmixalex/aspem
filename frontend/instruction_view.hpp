// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <aspem/machine.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace aspem {
// A deliberately conservative ARMv5TE/Thumb-1 preview. Unknown encodings
// remain data; this decoder never executes instructions or reads the host.
inline std::string instruction_hex(uint32_t value, unsigned digits = 8) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setfill('0') << std::setw(static_cast<int>(digits)) << value;
    return out.str();
}
inline std::string reg(unsigned n) {
    if (n == 13)
        return "sp";
    if (n == 14)
        return "lr";
    if (n == 15)
        return "pc";
    return "r" + std::to_string(n);
}
inline std::string imm(uint32_t n) {
    return "#" + instruction_hex(n, 1);
}
inline uint32_t signed_bits(uint32_t value, unsigned bits) {
    const uint32_t sign = uint32_t{1} << (bits - 1);
    return (value ^ sign) - sign;
}
inline constexpr std::array<std::string_view, 16> conditions{
    "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "", ""};
inline std::string arm_shift(uint32_t op, bool by_register) {
    std::string result = reg(op & 15u);
    constexpr std::array<std::string_view, 4> shifts{"lsl", "lsr", "asr", "ror"};
    const unsigned kind = (op >> 5) & 3u;
    const unsigned amount = (op >> 7) & 31u;
    if (by_register)
        return result + ", " + std::string(shifts[kind]) + " " + reg((op >> 8) & 15u);
    if (!amount && !kind)
        return result;
    if (!amount && kind == 3)
        return result + ", rrx";
    return result + ", " + std::string(shifts[kind]) + " #" + std::to_string(amount ? amount : 32u);
}
inline std::string arm_preview(uint32_t address, uint32_t op) {
    const std::string suffix(conditions[op >> 28]);
    const auto unknown = [&] { return ".word " + instruction_hex(op); };
    if ((op & 0xfe000000u) == 0xfa000000u)
        return "blx " + instruction_hex(address + 8u + (signed_bits(op & 0xffffffu, 24) << 2) +
                                        ((op >> 23) & 2u));
    if ((op >> 28) == 15)
        return unknown();
    if ((op & 0x0ffffff0u) == 0x012fff10u || (op & 0x0ffffff0u) == 0x012fff30u)
        return std::string(op & 32u ? "blx" : "bx") + suffix + " " + reg(op & 15u);
    if ((op & 0x0e000000u) == 0x0a000000u)
        return std::string(op & (1u << 24) ? "bl" : "b") + suffix + " " +
               instruction_hex(address + 8u + (signed_bits(op & 0xffffffu, 24) << 2));
    if ((op & 0x0f000000u) == 0x0f000000u)
        return "swi" + suffix + " " + imm(op & 0xffffffu);
    if ((op & 0x0fc000f0u) == 0x00000090u) {
        const bool accumulate = (op & (1u << 21)) != 0;
        auto result = std::string(accumulate ? "mla" : "mul") + suffix +
                      (op & (1u << 20) ? "s " : " ") + reg((op >> 16) & 15u) + ", " +
                      reg(op & 15u) + ", " + reg((op >> 8) & 15u);
        if (accumulate)
            result += ", " + reg((op >> 12) & 15u);
        return result;
    }
    if ((op & 0x0c000000u) == 0) {
        constexpr std::array<std::string_view, 16> names{"and", "eor", "sub", "rsb", "add", "adc",
                                                         "sbc", "rsc", "tst", "teq", "cmp", "cmn",
                                                         "orr", "mov", "bic", "mvn"};
        const unsigned kind = (op >> 21) & 15u;
        const bool flags = (op & (1u << 20)) != 0;
        const bool test = kind >= 8 && kind <= 11;
        const bool immediate = (op & (1u << 25)) != 0;
        if ((test && !flags) || (!immediate && (op & 0x90u) == 0x90u))
            return unknown();
        const auto operand = immediate
                                 ? imm(std::rotr(op & 255u, static_cast<int>((op >> 7) & 30u)))
                                 : arm_shift(op, (op & 16u) != 0);
        std::string result = std::string(names[kind]) + suffix + (flags && !test ? "s " : " ");
        if (!test)
            result += reg((op >> 12) & 15u) + ", ";
        if (kind != 13 && kind != 15)
            result += reg((op >> 16) & 15u) + ", ";
        return result + operand;
    }
    if ((op & 0x0c000000u) == 0x04000000u) {
        const bool reg_offset = (op & (1u << 25)) != 0;
        if (reg_offset && (op & 16u))
            return unknown();
        const bool pre = (op & (1u << 24)) != 0, up = (op & (1u << 23)) != 0;
        const bool writeback = (op & (1u << 21)) != 0;
        std::string result = std::string(op & (1u << 20) ? "ldr" : "str") +
                             (op & (1u << 22) ? "b" : "") + (!pre && writeback ? "t" : "") +
                             suffix + " " + reg((op >> 12) & 15u) + ", [" + reg((op >> 16) & 15u);
        if (!pre)
            result += ']';
        if (reg_offset || (op & 0xfffu) || !pre) {
            result += ", ";
            if (reg_offset)
                result += std::string(up ? "" : "-") + arm_shift(op, false);
            else
                result += std::string(up ? "#" : "#-") + instruction_hex(op & 0xfffu, 1);
        }
        if (pre)
            result += writeback ? "]!" : "]";
        return result;
    }
    if ((op & 0x0f000010u) == 0x0e000010u) {
        return std::string(op & (1u << 20) ? "mrc" : "mcr") + suffix + " p" +
               std::to_string((op >> 8) & 15u) + ", " + std::to_string((op >> 21) & 7u) + ", " +
               reg((op >> 12) & 15u) + ", c" + std::to_string((op >> 16) & 15u) + ", c" +
               std::to_string(op & 15u) + ", " + std::to_string((op >> 5) & 7u);
    }
    return unknown();
}
inline std::string thumb_preview(uint32_t address, uint32_t op) {
    const unsigned rd = op & 7u, rs = (op >> 3) & 7u, rn = (op >> 6) & 7u;
    if ((op & 0xf800u) == 0x1800u) {
        return std::string(op & 0x0200u ? "subs " : "adds ") + reg(rd) + ", " + reg(rs) + ", " +
               (op & 0x0400u ? imm(rn) : reg(rn));
    }
    if ((op & 0xe000u) == 0) {
        constexpr std::array<std::string_view, 3> names{"lsls", "lsrs", "asrs"};
        const unsigned kind = (op >> 11) & 3u, amount = (op >> 6) & 31u;
        if (kind < names.size())
            return std::string(names[kind]) + " " + reg(rd) + ", " + reg(rs) + ", #" +
                   std::to_string(amount || !kind ? amount : 32u);
    }
    if ((op & 0xe000u) == 0x2000u) {
        constexpr std::array<std::string_view, 4> names{"movs", "cmp", "adds", "subs"};
        return std::string(names[(op >> 11) & 3u]) + " " + reg((op >> 8) & 7u) + ", " +
               imm(op & 255u);
    }
    if ((op & 0xfc00u) == 0x4000u) {
        constexpr std::array<std::string_view, 16> names{
            "ands", "eors", "lsls", "lsrs", "asrs", "adcs", "sbcs", "rors",
            "tst",  "negs", "cmp",  "cmn",  "orrs", "muls", "bics", "mvns"};
        return std::string(names[(op >> 6) & 15u]) + " " + reg(rd) + ", " + reg(rs);
    }
    if ((op & 0xfc00u) == 0x4400u) {
        const unsigned kind = (op >> 8) & 3u;
        const auto source = reg((op >> 3) & 15u);
        if (kind == 3 && rd == 0)
            return std::string(op & 128u ? "blx " : "bx ") + source;
        if (kind < 3) {
            constexpr std::array<std::string_view, 3> names{"add", "cmp", "mov"};
            return std::string(names[kind]) + " " + reg(rd | ((op >> 4) & 8u)) + ", " + source;
        }
    }
    if ((op & 0xf800u) == 0x4800u)
        return "ldr " + reg((op >> 8) & 7u) + ", [pc, " + imm((op & 255u) * 4u) + "]";
    if ((op & 0xe000u) == 0x6000u || (op & 0xf000u) == 0x8000u) {
        const bool half = (op & 0xf000u) == 0x8000u;
        const bool byte = !half && (op & 0x1000u);
        return std::string(op & 0x0800u ? "ldr" : "str") +
               (half   ? "h"
                : byte ? "b"
                       : "") +
               " " + reg(rd) + ", [" + reg(rs) + ", " +
               imm(((op >> 6) & 31u) * (half   ? 2u
                                        : byte ? 1u
                                               : 4u)) +
               "]";
    }
    if ((op & 0xf000u) == 0x9000u)
        return std::string(op & 0x0800u ? "ldr " : "str ") + reg((op >> 8) & 7u) + ", [sp, " +
               imm((op & 255u) * 4u) + "]";
    if ((op & 0xf000u) == 0xd000u) {
        const unsigned cond = (op >> 8) & 15u;
        if (cond < 14)
            return "b" + std::string(conditions[cond]) + " " +
                   instruction_hex(address + 4u + (signed_bits(op & 255u, 8) << 1));
        if (cond == 15)
            return "swi " + imm(op & 255u);
    }
    if ((op & 0xf800u) == 0xe000u)
        return "b " + instruction_hex(address + 4u + (signed_bits(op & 0x7ffu, 11) << 1));
    // BL/BLX pairs and other unrecognized halfwords remain raw; don't guess
    // a target from an isolated prefix or suffix.
    return ".hword " + instruction_hex(op, 4);
}
struct InstructionRow {
    uint32_t address{}, physical{}, opcode{};
    bool readable{}, pc{}, breakpoint{};
    std::string mnemonic;
};
struct InstructionView {
    bool thumb{}, virtual_address{};
    std::vector<InstructionRow> rows;
};
inline InstructionView inspect_instructions(const AspemMachine* machine, uint32_t address,
                                            size_t count, bool thumb, bool virtual_address,
                                            const std::vector<uint32_t>& breakpoints) {
    const unsigned width = thumb ? 2u : 4u;
    if (!machine || !count || count > 128 || (address & (width - 1u)) ||
        uint64_t{address} + count * width > UINT64_C(0x100000000))
        throw std::invalid_argument("Invalid instruction range or alignment");
    AspemArmState state{};
    aspem_machine_state(machine, &state);
    InstructionView result{thumb, virtual_address, {}};
    result.rows.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        InstructionRow row{};
        row.address = address + static_cast<uint32_t>(i * width);
        row.pc = virtual_address && row.address == state.registers[15];
        row.breakpoint = virtual_address &&
                         std::binary_search(breakpoints.begin(), breakpoints.end(), row.address);
        row.readable = aspem_machine_inspect_instruction(machine, row.address, virtual_address,
                                                         thumb, &row.physical, &row.opcode);
        if (row.readable)
            row.mnemonic = thumb ? thumb_preview(row.address, row.opcode)
                                 : arm_preview(row.address, row.opcode);
        result.rows.push_back(std::move(row));
    }
    return result;
}
} // namespace aspem
