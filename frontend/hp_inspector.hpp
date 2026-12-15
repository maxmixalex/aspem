// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <aspem/machine.h>
#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Passive view of the stock 17818 interpreter. All addresses are physical
// SRAM offsets. Only accept complete structures, never follow guest pointers
// outside the copy. This code does not modify application or interpreter RAM.
namespace aspem::hp {
using Bytes = std::span<const uint8_t>;
inline uint32_t word(Bytes data, size_t offset) {
    return uint32_t(data[offset]) | (uint32_t(data[offset + 1]) << 8) |
           (uint32_t(data[offset + 2]) << 16) | (uint32_t(data[offset + 3]) << 24);
}
inline std::optional<std::string> real(Bytes value) {
    if (value.size() != 16 || value[0] != 0 || (value[3] != 1 && value[3] != 255))
        return {};
    const auto power = int32_t(word(value, 4));
    if (power < -999 || power > 999)
        return {};
    std::string digits;
    for (unsigned i = 0; i < 16; ++i) {
        const auto d = (value[15 - i / 2] >> (i % 2 ? 0 : 4)) & 15;
        if (d > 9 || (!i && d))
            return {};
        if (i)
            digits += char('0' + d);
    }
    while (!digits.empty() && digits.back() == '0')
        digits.pop_back();
    if (digits.empty())
        return "0";
    if (digits.front() == '0')
        return {};
    const std::string sign = value[3] == 255 ? "-" : "";
    if (power < -5 || power > 14) {
        if (digits.size() > 1)
            digits.insert(1, ".");
        return sign + digits + "E" + std::to_string(power);
    }
    if (power < 0)
        return sign + "0." + std::string(size_t(-power - 1), '0') + digits;
    const auto point = size_t(power) + 1;
    if (point < digits.size())
        digits.insert(point, ".");
    else
        digits.resize(point, '0');
    return sign + digits;
}
struct Value {
    std::string name, text;
    uint32_t address{};
};
struct Frame {
    std::string function;
    unsigned statement{};
    std::vector<Value> locals;
};
struct View {
    std::vector<Value> globals;
    std::vector<Frame> frames;
    std::vector<uint8_t> source;
};
// A cached source block has a byte count followed by UTF-16LE text. Refuse
// ambiguous matches when the guest has multiple versions of a function.
inline std::vector<uint8_t> cached_source(Bytes s, const std::string& function) {
    const auto prefix = "EXPORT " + function + "(";
    std::vector<uint8_t> result;
    for (size_t i = 0x10004; i + prefix.size() * 2 < s.size(); i += 2) {
        if (s[i] != 'E' || s[i + 1])
            continue;
        const auto n = word(s, i - 4);
        if (n % 2 || n > 65536 || n < prefix.size() * 2 || n > s.size() - i)
            continue;
        size_t j = 0;
        while (j < prefix.size() && s[i + j * 2] == uint8_t(prefix[j]) && !s[i + j * 2 + 1])
            ++j;
        if (j != prefix.size())
            continue;
        auto text = s.subspan(i, n);
        if (!text[n - 1] && !text[n - 2])
            text = text.first(n - 2);
        if (!result.empty() && !std::ranges::equal(result, text))
            return {};
        result.assign(text.begin(), text.end());
    }
    return result;
}
inline std::string symbol(Bytes s, uint32_t ptr) {
    if (ptr < 0x1000 || ptr > s.size() - 24 || s[ptr] != 7 || s[ptr + 1] != 1)
        return {};
    const auto count = word(s, ptr + 4);
    if (!count || count > 8)
        return {};
    std::string out;
    for (unsigned i = 0; i < count; ++i) {
        const char c = char(s[ptr + 8 + 2 * i]);
        if (s[ptr + 9 + 2 * i] || !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                    (c >= '0' && c <= '9') || c == '_'))
            return {};
        out += c;
    }
    return out;
}
inline View inspect(const AspemMachine* m) {
    constexpr unsigned table = 0xa13c;
    std::array<uint8_t, 27 * 16> values{};
    if (!m || aspem_machine_powered_off(m) ||
        !aspem_machine_peek(m, table, values.data(), values.size()))
        return {};
    View result;
    for (unsigned i = 0; i < 27; ++i) {
        const auto text = real(Bytes(values).subspan(i * 16, 16));
        if (!text)
            return {};
        result.globals.push_back(
            {i == 26 ? "θ" : std::string(1, char('A' + i)), *text, table + i * 16});
    }
    // A live debug call has matching evaluator and expression records.
    // The low halfword in the evaluator frame is the statement ordinal.
    std::vector<uint8_t> s(0x80000);
    if (!aspem_machine_peek(m, 0, s.data(), s.size()))
        return result;
    for (unsigned at = 0x38000; at + 52 < 0x41000; at += 4) {
        if (word(s, at + 8) != 0x3e22a0)
            continue;
        const auto call = word(s, at), fn = word(s, at + 12), index = word(s, at + 32) & 0xffff;
        if (call < 0x1000 || call > 0x1fff0 || fn < 0x1000 || fn > 0x1fff0 || index == 0 ||
            index >= 0x8000 || word(s, call + 8) != 0x3e22a0 || word(s, call + 12) != fn ||
            s[fn] != 8)
            continue;
        auto ptr = word(s, fn + 4);
        if (ptr >= 0x20000) {
            AspemDebugTranslation mapping{};
            if (!aspem_machine_inspect_translation(m, ptr, 0, false, &mapping) ||
                mapping.status != ASPEM_TRANSLATION_OK)
                continue;
            ptr = mapping.physical;
        }
        auto name = symbol(s, ptr);
        if (name.empty())
            continue;
        Frame frame{name, index, {}};
        // LOCAL installs parallel arrays of variable keys and object
        // pointers. Both are guest virtual addresses and can cross pages.
        const auto count = word(s, at + 40);
        const auto names = word(s, at + 44);
        const auto pointers = word(s, at + 48);
        auto mapped = [&](uint32_t address) -> std::optional<uint32_t> {
            AspemDebugTranslation t{};
            if ((address & 3) || !aspem_machine_inspect_translation(m, address, 0, false, &t) ||
                t.status != ASPEM_TRANSLATION_OK || t.physical > s.size() - 4)
                return {};
            return word(s, t.physical);
        };
        if (count <= 32 && pointers < 0x80000 && names == pointers + 4 * count) {
            for (unsigned i = 0; i < count; ++i) {
                const auto id = mapped(names + 4 * i);
                const auto location = mapped(pointers + 4 * i);
                if (!id || !location)
                    continue;
                std::string label;
                if ((*id >= 'A' && *id <= 'Z') || (*id >= 'a' && *id <= 'z'))
                    label += char(*id);
                else
                    label = symbol(s, *id);
                if (label.empty())
                    continue;
                if (*location == 0x551148) {
                    frame.locals.push_back({label, "0", *location});
                } else if (*location >= 0x1000 && *location <= 0x1fff0) {
                    auto number = real(Bytes(s).subspan(*location, 16));
                    if (number)
                        frame.locals.push_back({label, *number, *location});
                }
            }
        }
        result.frames.push_back(std::move(frame));
        if (result.frames.size() == 32)
            break;
    }
    if (!result.frames.empty())
        result.source = cached_source(s, result.frames.back().function);
    return result;
}
} // namespace aspem::hp
