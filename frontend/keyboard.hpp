// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace aspem {
inline constexpr std::array<std::pair<std::string_view, unsigned>, 51> key_codes{{
    {"f1", 0},        {"f2", 9},        {"f3", 1},      {"f4", 2},     {"f5", 3},     {"f6", 11},
    {"symb", 8},      {"plot", 17},     {"num", 10},    {"up", 4},     {"right", 12}, {"home", 16},
    {"apps", 25},     {"views", 18},    {"left", 20},   {"down", 28},  {"vars", 24},  {"math", 33},
    {"fraction", 26}, {"variable", 19}, {"del", 27},    {"sin", 32},   {"cos", 41},   {"tan", 34},
    {"ln", 35},       {"log", 36},      {"square", 40}, {"power", 49}, {"(", 42},     {")", 43},
    {"/", 44},        {",", 48},        {"7", 57},      {"8", 50},     {"9", 51},     {"*", 52},
    {"alpha", 56},    {"4", 65},        {"5", 58},      {"6", 59},     {"-", 60},     {"shift", 64},
    {"1", 73},        {"2", 66},        {"3", 67},      {"+", 68},     {"on", 80},    {"0", 72},
    {".", 74},        {"neg", 75},      {"enter", 76},
}};
inline unsigned key_code(std::string_view name) {
    for (const auto& [label, code] : key_codes)
        if (name == label)
            return code;
    throw std::invalid_argument("Unknown key name");
}
} // namespace aspem
