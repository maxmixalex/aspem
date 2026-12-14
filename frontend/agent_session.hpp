// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "keyboard.hpp"
#include "session.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace aspem {
// Native local transport: one bounded text command, one JSON response. The
// optional Python SDK supplies the public, ID-correlated JSONL protocol.
class AgentSession {
  public:
    static constexpr uint64_t max_run_slots = 50000000;
    static constexpr size_t max_command_bytes = 8192;
    AgentSession(Machine& machine, ImageKind kind, std::string profile, std::string nand_format,
                 uint32_t chip_id, std::function<void()> restart)
        : machine_(machine), kind_(kind), profile_(std::move(profile)),
          nand_format_(std::move(nand_format)), chip_id_(chip_id), restart_(std::move(restart)) {}

    void serve(std::istream& in, std::ostream& out) {
        out << "{\"ok\":true,\"result\":{\"protocol\":1,\"state\":" << status() << "}}"
            << std::endl;
        std::string line;
        char ch = 0;
        bool overflow = false;
        while (in.get(ch)) {
            if (ch != '\n') {
                if (line.size() < max_command_bytes)
                    line += ch;
                else
                    overflow = true;
                continue;
            }
            if (overflow) {
                out << error("invalid_request", "Native command too long") << std::endl;
            } else {
                try {
                    std::istringstream stream(line);
                    std::vector<std::string> args;
                    for (std::string arg; stream >> arg;)
                        args.push_back(std::move(arg));
                    if (args.size() == 1 && args[0] == "quit") {
                        out << "{\"ok\":true,\"result\":{}}" << std::endl;
                        return;
                    }
                    // Complete the operation before writing an envelope, so
                    // errors never leave a partial JSON record on stdout.
                    const auto result = dispatch(args);
                    out << "{\"ok\":true,\"result\":" << result << '}' << std::endl;
                } catch (const std::invalid_argument& e) {
                    out << error("invalid_request", e.what()) << std::endl;
                } catch (const std::exception& e) {
                    out << error(fault_.empty() ? "operation_failed" : "guest_fault", e.what())
                        << std::endl;
                }
            }
            line.clear();
            overflow = false;
        }
    }

  private:
    Machine& machine_;
    ImageKind kind_;
    std::string profile_, nand_format_;
    uint32_t chip_id_;
    std::function<void()> restart_;
    std::array<bool, 81> keys_{};
    std::vector<uint32_t> breakpoints_;
    std::string fault_;
    bool usb_connected_{};
    unsigned generation_{};
    unsigned battery_adc_ = 0;
    bool battery_set_{};

    AspemMachine* machine() const {
        return machine_.get();
    }
    static std::string quote(std::string_view value) {
        std::string result = "\"";
        constexpr std::string_view hex = "0123456789abcdef";
        for (unsigned char ch : value) {
            if (ch == '"' || ch == '\\') {
                result += '\\';
                result += static_cast<char>(ch);
            } else if (ch < 32) {
                result += "\\u00";
                result += hex[ch >> 4];
                result += hex[ch & 15];
            } else {
                result += static_cast<char>(ch);
            }
        }
        return result + '"';
    }
    static uint64_t number(std::string_view value, uint64_t max) {
        uint64_t n = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
        if (value.empty() || parsed.ec != std::errc{} ||
            parsed.ptr != value.data() + value.size() || n > max)
            throw std::invalid_argument("Invalid or out-of-range integer");
        return n;
    }
    static std::string hex(const uint8_t* data, size_t size) {
        constexpr std::string_view digits = "0123456789abcdef";
        std::string result;
        result.reserve(size * 2);
        for (size_t i = 0; i < size; ++i) {
            result += digits[data[i] >> 4];
            result += digits[data[i] & 15];
        }
        return result;
    }
    static std::filesystem::path path(std::string_view encoded) {
        if (encoded.empty() || encoded.size() % 2)
            throw std::invalid_argument("Invalid output path");
        std::u8string decoded;
        for (size_t i = 0; i < encoded.size(); i += 2) {
            unsigned value = 0;
            const auto r = std::from_chars(encoded.data() + i, encoded.data() + i + 2, value, 16);
            if (r.ec != std::errc{} || r.ptr != encoded.data() + i + 2 || !value || value > 255)
                throw std::invalid_argument("Invalid output path");
            decoded += static_cast<char8_t>(value);
        }
        return std::filesystem::path(decoded);
    }
    std::string error(std::string_view code, std::string_view message) const {
        return "{\"ok\":false,\"error\":{\"code\":" + quote(code) +
               ",\"message\":" + quote(message) + ",\"state\":" + status() + "}}";
    }
    std::string status() const {
        AspemArmState cpu{};
        AspemActivity activity{};
        AspemOcromStatus rom{};
        aspem_machine_state(machine(), &cpu);
        aspem_machine_activity(machine(), &activity);
        aspem_machine_ocrom_status(machine(), &rom);
        std::ostringstream out;
        out << std::boolalpha
            << "{\"schema\":\"aspem.session.state.v1\",\"generation\":" << generation_
            << ",\"slots\":" << aspem_machine_slots(machine())
            << ",\"virtual_time_ns\":" << aspem_machine_time(machine())
            << ",\"cpu\":{\"pc\":" << cpu.registers[15] << ",\"cpsr\":" << cpu.cpsr
            << ",\"thumb\":" << ((cpu.cpsr & 32) != 0) << ",\"control\":" << cpu.control
            << ",\"ttb\":" << cpu.ttb << ",\"dfsr\":" << cpu.dfsr << ",\"ifsr\":" << cpu.ifsr
            << ",\"far\":" << cpu.far << ",\"instructions\":" << cpu.instructions
            << ",\"exceptions\":" << cpu.exceptions << ",\"sleeping\":" << cpu.sleeping
            << ",\"registers\":[";
        for (size_t i = 0; i < 16; ++i) {
            if (i)
                out << ',';
            out << cpu.registers[i];
        }
        out << "],\"stop\":{\"status\":" << cpu.stop.status << ",\"pc\":" << cpu.stop.pc
            << ",\"instruction\":" << cpu.stop.instruction << ",\"address\":" << cpu.stop.address
            << ",\"detail\":" << cpu.stop.detail
            << "}},\"activity\":{\"powered_off\":" << aspem_machine_powered_off(machine())
            << ",\"gated_slots\":" << activity.gated_slots
            << ",\"clock_running\":" << activity.clock_running << ",\"irq\":" << activity.irq
            << ",\"fiq\":" << activity.fiq << ",\"display_on\":" << activity.display_on
            << "},\"ocrom\":{\"backed\":" << rom.backed
            << ",\"unbacked_reads\":" << rom.unbacked_reads
            << ",\"first_unbacked_address\":" << rom.first_unbacked_address
            << "},\"usb_connected\":" << usb_connected_ << ",\"battery_adc\":";
        if (battery_set_)
            out << battery_adc_;
        else
            out << "null";
        out << ",\"fault\":" << (fault_.empty() ? "null" : quote(fault_)) << ",\"keys_down\":[";
        bool first = true;
        for (const auto& [name, code] : key_codes) {
            if (keys_[code]) {
                if (!first)
                    out << ',';
                out << quote(name);
                first = false;
            }
        }
        out << "]}";
        return out.str();
    }
    void require_running() const {
        if (!fault_.empty())
            throw std::runtime_error("Guest fault is latched; cold restart required");
    }
    void check_execution(bool ok) {
        AspemOcromStatus rom{};
        aspem_machine_ocrom_status(machine(), &rom);
        if (rom.unbacked_reads)
            fault_ = "Execution accessed unbacked OCROM";
        else if (!ok)
            fault_ = "Native execution stopped";
        if (!fault_.empty())
            throw std::runtime_error(fault_);
    }
    struct RunResult {
        uint64_t used{};
        bool hit{};
    };
    RunResult run(uint64_t slots, bool honor_breakpoints) {
        require_running();
        const auto before = aspem_machine_slots(machine());
        AspemOcromStatus rom{};
        aspem_machine_ocrom_status(machine(), &rom);
        bool hit = false;
        while (aspem_machine_slots(machine()) - before < slots && !hit) {
            const auto remaining = slots - (aspem_machine_slots(machine()) - before);
            const auto budget = std::min(remaining, rom.backed ? max_run_slots : UINT64_C(1000000));
            const auto old = aspem_machine_slots(machine());
            const bool ok = honor_breakpoints && !breakpoints_.empty()
                                ? aspem_machine_run_until(machine(), budget, breakpoints_.data(),
                                                          breakpoints_.size(), &hit)
                                : aspem_machine_run(machine(), budget);
            check_execution(ok);
            if (!hit && aspem_machine_slots(machine()) == old) {
                fault_ = "Native execution made no progress";
                throw std::runtime_error(fault_);
            }
        }
        return {aspem_machine_slots(machine()) - before, hit};
    }
    std::string run_result(uint64_t requested, RunResult r) const {
        return "{\"requested_slots\":" + std::to_string(requested) +
               ",\"completed_slots\":" + std::to_string(r.used) +
               ",\"reason\":" + quote(r.hit ? "breakpoint" : "budget") + ",\"state\":" + status() +
               '}';
    }
    void key(unsigned code, bool down) {
        require_running();
        if (keys_[code] == down)
            return;
        check_execution(aspem_machine_key(machine(), code, down));
        keys_[code] = down;
    }
    std::string dispatch(const std::vector<std::string>& args) {
        if (args.empty())
            throw std::invalid_argument("Empty native command");
        const auto& op = args[0];
        const auto arity = [&](size_t count) {
            if (args.size() != count + 1)
                throw std::invalid_argument("Wrong number of arguments");
        };
        if (op == "info") {
            arity(0);
            constexpr std::array<std::string_view, 4> kinds{"sram", "rom", "sb", "nand"};
            return "{\"machine\":\"hp39gii\",\"soc\":\"stmp3770\",\"boot_kind\":" +
                   quote(kinds[static_cast<size_t>(kind_)]) +
                   ",\"nand_profile\":" + quote(profile_) +
                   ",\"nand_format\":" + quote(nand_format_) +
                   ",\"chip_id\":" + std::to_string(chip_id_ ? chip_id_ : 0x37b00000u) +
                   ",\"nand_bytes\":" + std::to_string(aspem_machine_nand_size(machine())) +
                   ",\"slot_ns\":20}";
        }
        if (op == "status") {
            arity(0);
            return status();
        }
        if (op == "run" || op == "step") {
            arity(op == "run" ? 1 : 0);
            const uint64_t budget = op == "step" ? 1 : number(args[1], max_run_slots);
            return run_result(budget, run(budget, op == "run"));
        }
        if (op == "restart") {
            arity(0);
            restart_();
            fault_.clear();
            keys_.fill(false);
            breakpoints_.clear();
            usb_connected_ = battery_set_ = false;
            ++generation_;
            return status();
        }
        if (op == "keys") {
            arity(0);
            std::string result = "[";
            for (const auto& [name, code] : key_codes) {
                if (result.size() > 1)
                    result += ',';
                result += "{\"key\":" + quote(name) + ",\"code\":" + std::to_string(code) + '}';
            }
            return result + ']';
        }
        if (op == "down" || op == "up") {
            arity(1);
            key(key_code(args[1]), op == "down");
            return status();
        }
        if (op == "release-all") {
            arity(0);
            require_running();
            for (const auto& [name, code] : key_codes) {
                (void)name;
                if (keys_[code])
                    key(code, false);
            }
            return status();
        }
        if (op == "tap") {
            arity(3);
            const auto code = key_code(args[1]);
            const auto hold = number(args[2], max_run_slots);
            const auto settle = number(args[3], max_run_slots);
            if (!hold || hold + settle > max_run_slots || keys_[code])
                throw std::invalid_argument(
                    "Tap requires a released key and a bounded positive hold");
            key(code, true);
            try {
                const auto first = run(hold, true);
                key(code, false);
                const auto second = first.hit ? RunResult{} : run(settle, true);
                return run_result(hold + settle,
                                  {first.used + second.used, first.hit || second.hit});
            } catch (...) {
                // Best effort release even when execution has stopped.
                aspem_machine_key(machine(), code, false);
                keys_[code] = false;
                throw;
            }
        }
        if (op == "frame") {
            arity(0);
            std::array<uint8_t, ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT> pixels{};
            if (!aspem_machine_frame(machine(), pixels.data(), pixels.size()))
                throw std::runtime_error("Cannot capture display");
            return "{\"width\":" + std::to_string(ASPEM_LCD_WIDTH) +
                   ",\"height\":" + std::to_string(ASPEM_LCD_HEIGHT) +
                   ",\"encoding\":\"hex\",\"data\":\"" + hex(pixels.data(), pixels.size()) + "\"}";
        }
        if (op == "peek") {
            arity(2);
            auto address = static_cast<uint32_t>(number(args[1], UINT32_MAX));
            auto count = static_cast<size_t>(number(args[2], 4096));
            if (!count)
                throw std::invalid_argument("Read must contain at least one byte");
            std::vector<uint8_t> bytes(count);
            if (!aspem_machine_peek(machine(), address, bytes.data(), bytes.size()))
                throw std::invalid_argument(
                    "Address range is not readable physical backing memory");
            return "{\"address\":" + std::to_string(address) +
                   ",\"count\":" + std::to_string(count) + ",\"hex\":\"" +
                   hex(bytes.data(), bytes.size()) + "\"}";
        }
        if (op == "breakpoints" || op == "bp-add" || op == "bp-remove" || op == "bp-clear") {
            const bool has_address = op == "bp-add" || op == "bp-remove";
            arity(has_address ? 1 : 0);
            if (has_address) {
                auto address = static_cast<uint32_t>(number(args[1], UINT32_MAX));
                if (address & 1)
                    throw std::invalid_argument("Breakpoint address must be halfword aligned");
                const auto it = std::lower_bound(breakpoints_.begin(), breakpoints_.end(), address);
                if (op == "bp-add" && (it == breakpoints_.end() || *it != address)) {
                    if (breakpoints_.size() == 128)
                        throw std::invalid_argument("Breakpoint limit reached");
                    breakpoints_.insert(it, address);
                } else if (op == "bp-remove" && it != breakpoints_.end() && *it == address) {
                    breakpoints_.erase(it);
                }
            } else if (op == "bp-clear") {
                breakpoints_.clear();
            }
            std::string result = "[";
            for (auto address : breakpoints_) {
                if (result.size() > 1)
                    result += ',';
                result += std::to_string(address);
            }
            return result + ']';
        }
        if (op == "usb") {
            arity(1);
            if (args[1] != "on" && args[1] != "off")
                throw std::invalid_argument("USB requires on or off");
            require_running();
            check_execution(aspem_machine_set_usb_connected(machine(), args[1] == "on"));
            usb_connected_ = args[1] == "on";
            return status();
        }
        if (op == "battery") {
            arity(1);
            auto code = static_cast<unsigned>(number(args[1], 4095));
            require_running();
            check_execution(aspem_machine_set_battery_adc(machine(), code));
            battery_adc_ = code;
            battery_set_ = true;
            return status();
        }
        if (op == "nand-export") {
            arity(1);
            export_nand(machine(), path(args[1]));
            return "{\"bytes\":" + std::to_string(aspem_machine_nand_size(machine())) + '}';
        }
        throw std::invalid_argument("Unknown native command");
    }
};
} // namespace aspem
