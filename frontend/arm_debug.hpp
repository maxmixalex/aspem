// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <aspem/arm_debug.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace aspem {
class ArmDebug {
  public:
    struct Frame {
        uint32_t pc, target, resume, mode;
        bool thumb;
    };
    struct Port {
        std::string name;
        uint32_t address, value;
    };
    std::vector<AspemFreeze> frozen;
    std::vector<Frame> frames;
    bool capture{};
    uint64_t dropped{};

    void clear_stack() {
        frames.clear();
        dropped = 0;
    }
    void recording(bool enabled) {
        if (enabled && !capture) {
            frames.reserve(256);
            clear_stack();
        }
        capture = enabled;
    }
    // BL/BLX, including the second halfword of a Thumb long call. Use the
    // observed destination, not the encoded displacement. Unwind on a matching
    // return address, including POP/LDM returns and nonlocal returns.
    void observe(const AspemTraceEntry& e) {
        if (!capture || !e.step_ok || e.next_pc == e.pc + e.width)
            return;
        const bool thumb = e.width == 2;
        const auto op = e.opcode;
        const auto mode = e.cpsr & 31u;
        const bool link =
            thumb ? (op & 0xf800) == 0xf800 || (op & 0xf801) == 0xe800 || (op & 0xff87) == 0x4780
            : (op & 0xf0000000) == 0xf0000000
                ? (op & 0xfe000000) == 0xfa000000
                : (op & 0x0f000000) == 0x0b000000 || (op & 0x0ffffff0) == 0x012fff30;
        if (link) {
            if (frames.size() == 256) {
                frames.erase(frames.begin());
                ++dropped;
            }
            frames.push_back({e.pc, e.next_pc, e.pc + e.width, mode, thumb});
        } else {
            for (auto i = frames.size(); i; i--) {
                if (frames[i - 1].resume == e.next_pc && frames[i - 1].mode == mode) {
                    frames.resize(i - 1);
                    break;
                }
            }
        }
    }
    static uint32_t parse(std::string_view s) {
        int base = 10;
        if (s.starts_with("0x") || s.starts_with("0X")) {
            base = 16;
            s.remove_prefix(2);
        }
        uint32_t value{};
        const auto r = std::from_chars(s.data(), s.data() + s.size(), value, base);
        if (r.ec != std::errc() || r.ptr != s.data() + s.size())
            throw std::invalid_argument("Expected a 32-bit unsigned integer");
        return value;
    }
    static std::string name(const AspemFreeze& rule) {
        if (!rule.width)
            return "R" + std::to_string(rule.address);
        return "M" + std::to_string(rule.width * 8) + "@" + std::to_string(rule.address);
    }
    void set(AspemMachine* m, std::string_view target, uint32_t value) {
        AspemFreeze f{0, 0, value};
        if (target.starts_with('R') || target.starts_with('r')) {
            f.address = parse(target.substr(1));
            if (f.address >= 15)
                throw std::invalid_argument("Expected R0 through R14");
        } else {
            const auto at = target.find('@');
            if (at == std::string_view::npos ||
                !(target.starts_with('M') || target.starts_with('m')))
                throw std::invalid_argument("Expected register or M8/M16/M32@address");
            const auto bits = parse(target.substr(1, at - 1));
            if (bits != 8 && bits != 16 && bits != 32)
                throw std::invalid_argument("Expected 8, 16 or 32 bits");
            f.width = bits / 8;
            f.address = parse(target.substr(at + 1));
            if (f.address < 0x40000000)
                f.address &= 0x7ffff; // 512 KiB mirrored SRAM
        }
        auto next = frozen;
        auto it = next.end();
        for (auto i = next.begin(); i != next.end(); ++i) {
            if (i->address == f.address && i->width == f.width)
                it = i;
            else if (i->width && f.width && uint64_t(i->address) + i->width > f.address &&
                     uint64_t(f.address) + f.width > i->address)
                throw std::invalid_argument("Overlapping RAM freeze");
        }
        if (it == next.end())
            next.push_back(f);
        else
            *it = f;
        if (!aspem_machine_run_frozen(m, 0, nullptr, 0, nullptr, nullptr, 0, nullptr, nullptr,
                                      nullptr, nullptr, nullptr, next.data(), next.size()))
            throw std::invalid_argument("Invalid freeze (alignment, mapped RAM, width or limit)");
        frozen.swap(next);
    }
    void remove(size_t index) {
        if (index >= frozen.size())
            throw std::invalid_argument("Unknown frozen value");
        frozen.erase(frozen.begin() + index);
    }
    static std::vector<Port> ports(AspemMachine* m) {
        std::array<AspemDebugField, 64> fields{};
        constexpr uint32_t base = 0x80018000;
        const auto n = std::min(
            fields.size(), aspem_machine_inspect_fields(m, base, fields.data(), fields.size()));
        std::vector<Port> out;
        for (size_t i = 0; i < n; i++) {
            const std::string_view label = fields[i].name;
            const uint32_t offset = label.starts_with("DOUT")    ? 0x400
                                    : label.starts_with("DOE")   ? 0x600
                                    : label.starts_with("IRQEN") ? 0x800
                                                                 : 0;
            if (offset && label.back() >= '0' && label.back() <= '3')
                out.push_back({std::string(label), base + offset + 16u * (label.back() - '0'),
                               uint32_t(fields[i].value)});
        }
        return out;
    }
};
} // namespace aspem
