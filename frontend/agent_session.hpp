// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "session_controls.hpp"
#include "instruction_view.hpp"
#include "hp_inspector.hpp"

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
inline std::string annunciator_json(uint32_t mask) {
    std::ostringstream out;
    out << "{\"mask\":" << mask;
    constexpr std::array names{"left", "right", "upper", "lower", "busy", "tx", "rx", "battery"};
    for (unsigned i = 0; i < names.size(); ++i)
        out << ",\"" << names[i] << "\":" << ((mask & (1u << i)) ? "true" : "false");
    out << ",\"bars\":" << ((mask >> 8) & 15) << "}";
    return out.str();
}
// Native local transport: one bounded text command, one JSON response. The
// optional Python SDK supplies the public, ID-correlated JSONL protocol.
class AgentSession : private SessionControls {
  public:
    static constexpr size_t max_command_bytes = 8192;
    AgentSession(Machine& machine, const BootInputs& boot, std::function<void()> restart,
                 bool restored = false)
        : SessionControls(machine, std::move(restart)), boot_(boot) {
        if (restored)
            initialize_restored_inputs();
    }

    void serve(std::istream& in, std::ostream& out) {
        out << "{\"ok\":true,\"result\":{\"protocol\":1,\"state\":" << status() << "}}" << '\n'
            << std::flush;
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
                out << error("invalid_request", "Native command too long") << '\n' << std::flush;
            } else {
                try {
                    std::istringstream stream(line);
                    std::vector<std::string> args;
                    for (std::string arg; stream >> arg;)
                        args.push_back(std::move(arg));
                    if (args.size() == 1 && args[0] == "quit") {
                        out << "{\"ok\":true,\"result\":{}}" << '\n' << std::flush;
                        return;
                    }
                    // Complete the operation before writing an envelope, so
                    // errors never leave a partial JSON record on stdout.
                    const auto result = dispatch(args);
                    out << "{\"ok\":true,\"result\":" << result << '}' << '\n' << std::flush;
                } catch (const std::invalid_argument& e) {
                    out << error("invalid_request", e.what()) << '\n' << std::flush;
                } catch (const std::exception& e) {
                    out << error(fault_.empty() ? "operation_failed" : "guest_fault", e.what())
                        << '\n'
                        << std::flush;
                }
            }
            line.clear();
            overflow = false;
        }
    }

    // The interactive protocol has no unsolicited greeting. Replays stop at
    // the first rejected command; interactive clients can correct it in place.
    void commands(std::istream& in, std::ostream& out, bool interactive) {
        std::string line;
        size_t index = 0;
        while (in.peek() != std::char_traits<char>::eof()) {
            ++index;
            line.clear();
            bool oversized = false;
            for (char c = 0; in.get(c) && c != '\n';) {
                if (line.size() < max_command_bytes)
                    line += c;
                else
                    oversized = true;
            }
            try {
                if (oversized || line.find('\0') != std::string::npos)
                    throw std::invalid_argument("Invalid command length or NUL");
                std::istringstream stream(line);
                std::vector<std::string> args;
                for (std::string part; stream >> part;)
                    args.push_back(std::move(part));
                if (args.empty() || args[0].starts_with("#")) {
                    if (!interactive)
                        continue;
                    throw std::invalid_argument("Empty command");
                }
                if (args.size() == 1 && args[0] == "quit") {
                    if (interactive)
                        out << "{\"ok\":true,\"result\":{}}\n" << std::flush;
                    return;
                }
                const auto result = command(args, line);
                if (interactive)
                    out << "{\"ok\":true,\"result\":" << result << "}\n" << std::flush;
                else
                    out << result << '\n' << std::flush;
            } catch (const std::exception& e) {
                if (!interactive)
                    throw std::runtime_error("Replay line " + std::to_string(index) + ": " +
                                             e.what());
                out << "{\"ok\":false,\"error\":" << quote(e.what())
                    << ",\"faulted\":" << (fault_.empty() ? "false" : "true") << "}\n"
                    << std::flush;
            }
        }
        if (in.bad())
            throw std::runtime_error("Command read failed");
    }

  private:
    std::string command(std::vector<std::string>& args, const std::string& line) {
        const auto& op = args.front();
        if (op == "capabilities" && args.size() == 1)
            return R"({"transport":1,"machine":"hp39gii","slot_ns":20,"max_cycles":50000000})";
        if (op == "frame" || op == "shot" || op == "snapshot-load" || op == "snapshot-save" ||
            op == "flash-save") {
            const auto start = line.find_first_not_of(" \t", line.find(op) + op.size());
            if (start == line.npos)
                throw std::invalid_argument("Missing file path");
            auto file = line.substr(start, line.find_last_not_of("\r \t") - start + 1);
            if (file.size() >= 2 && file.front() == '"' && file.back() == '"')
                file = file.substr(1, file.size() - 2);
            const auto dest = path(hex(reinterpret_cast<const uint8_t*>(file.data()), file.size()));
            if (op == "snapshot-load")
                restore_portable(boot_, dest);
            else if (op == "snapshot-save")
                save_portable(boot_, dest);
            else if (op == "flash-save")
                export_nand(machine(), dest);
            else {
                std::array<uint8_t, ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT> pixels{};
                if (!aspem_machine_frame(machine(), pixels.data(), pixels.size()))
                    throw std::runtime_error("Cannot capture display");
                std::vector<uint8_t> bytes;
                if (op == "shot") {
                    const std::string header = "P4\n256 128\n";
                    bytes.assign(header.begin(), header.end());
                    bytes.resize(header.size() + pixels.size() / 8);
                    for (size_t i = 0; i < pixels.size(); ++i)
                        if (pixels[i] < 128)
                            bytes[header.size() + i / 8] |= uint8_t(128u >> (i % 8));
                } else {
                    bytes.assign(pixels.begin(), pixels.end());
                }
                write_new_file(dest, bytes);
            }
            return "{}";
        }
        if (op == "tap" && args.size() == 2)
            return dispatch({"tap", args[1], "10000000", "25000000"});
        if (op == "disassemble" && args.size() == 3)
            return dispatch({"disassemble", args[1], args[2], "auto", "virtual"});
        if (op == "watch-add" && args.size() == 4)
            return dispatch({"wp-add", args[1], "virtual", args[2],
                             args[3] == "access" ? "read_write" : args[3]});
        if (op == "watch-remove" && args.size() == 2) {
            const auto i = number(args[1], UINT32_MAX);
            if (i >= watchpoints().size())
                throw std::invalid_argument("Invalid watchpoint index");
            const auto& w = watchpoints().at(i);
            return dispatch(
                {"wp-remove", std::to_string(w.address), w.physical ? "physical" : "virtual"});
        }
        if (op == "wait" || (op == "step" && args.size() == 2)) {
            if (args.size() != 2)
                throw std::invalid_argument("One cycle budget required");
            const auto total = number(args[1], 10000000000ULL);
            auto left = total;
            do {
                const auto chunk = std::min(left, max_run_slots);
                auto result = run(chunk, true);
                left -= result.used;
                if (result.hit || !left || result.used != chunk) {
                    result.used = total - left;
                    return run_result(total, result);
                }
            } while (left);
        }
        static constexpr std::pair<std::string_view, std::string_view> aliases[] = {
            {"profile", "info"},
            {"snapshot-base", "info"},
            {"step-cycle", "step"},
            {"cold-restart", "restart"},
            {"memory-read", "peek"},
            {"break-add", "bp-add"},
            {"break-remove", "bp-remove"},
            {"break-clear", "bp-clear"},
            {"break-list", "breakpoints"},
            {"watch-list", "wp-list"},
            {"watch-clear", "wp-clear"},
            {"clear-break", "bp-clear"},
            {"break", "bp-add"}};
        for (const auto& [name, target] : aliases)
            if (op == name) {
                args.front() = target;
                break;
            }
        return dispatch(args);
    }

    const BootInputs& boot_;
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
        const bool hexadecimal = value.starts_with("0x") || value.starts_with("0X");
        if (hexadecimal)
            value.remove_prefix(2);
        const auto parsed =
            std::from_chars(value.data(), value.data() + value.size(), n, hexadecimal ? 16 : 10);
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
    std::string cpu_inspection_json() const {
        AspemDebugCpu view{};
        if (!aspem_machine_inspect_cpu(machine(), &view))
            throw std::runtime_error("CPU inspection unavailable");
        const auto& c = view.cpu;
        std::ostringstream out;
        out << std::boolalpha << "{\"mode\":" << quote(cpu_mode_name(c.cpsr))
            << ",\"cpsr\":" << c.cpsr << ",\"registers\":[";
        for (unsigned i = 0; i < 16; ++i)
            out << (i ? "," : "") << c.registers[i];
        out << "],\"cp15\":{\"control\":" << c.control << ",\"ttb\":" << c.ttb
            << ",\"dacr\":" << c.domain << ",\"dfsr\":" << c.dfsr << ",\"ifsr\":" << c.ifsr
            << ",\"far\":" << c.far << ",\"pid\":" << c.pid << ",\"lockdown\":" << view.lockdown
            << "},\"banks\":[";
        for (size_t i = 0; i < ASPEM_DEBUG_BANK_COUNT; ++i) {
            const auto& b = view.banks[i];
            out << (i ? "," : "") << "{\"mode\":" << quote(cpu_mode_name(b.mode))
                << ",\"r8_r14\":[";
            for (size_t j = 0; j < 7; ++j)
                out << (j ? "," : "") << b.r8_r14[j];
            out << "],\"spsr\":" << (b.has_spsr ? std::to_string(b.spsr) : "null") << '}';
        }
        out << "],\"tlb\":[";
        for (size_t i = 0; i < view.tlb_count; ++i) {
            const auto& e = view.tlb[i];
            out << (i ? "," : "") << "{\"slot\":" << e.slot
                << ",\"virtual_base\":" << e.virtual_base
                << ",\"physical_base\":" << e.physical_base << ",\"size\":" << e.mask + 1u
                << ",\"ap\":" << e.ap << ",\"domain\":" << e.domain
                << ",\"preserved\":" << e.preserved << '}';
        }
        out << "],\"next_victim\":" << view.next_victim << '}';
        return out.str();
    }
    std::string translate_json(uint32_t address, std::string_view access,
                               std::string_view privilege) const {
        if (access != "read" && access != "write" && access != "fetch")
            throw std::invalid_argument("Unknown translation access");
        if (privilege != "current" && privilege != "user" && privilege != "privileged")
            throw std::invalid_argument("Unknown translation privilege");
        AspemArmState cpu{};
        aspem_machine_state(machine(), &cpu);
        bool user = privilege == "user" || (privilege == "current" && (cpu.cpsr & 31u) == 0x10);
        AspemDebugTranslation t{};
        if (!aspem_machine_inspect_translation(machine(), address,
                                               access == "fetch"   ? 2u
                                               : access == "write" ? 1u
                                                                   : 0u,
                                               user, &t))
            throw std::runtime_error("Translation inspection unavailable");
        std::ostringstream out;
        out << "{\"address\":" << t.address << ",\"mva\":" << t.mva
            << ",\"access\":" << quote(access)
            << ",\"privilege\":" << quote(user ? "user" : "privileged")
            << ",\"status\":" << quote(translation_status_name(t.status))
            << ",\"source\":" << quote(translation_source_name(t.source))
            << ",\"physical_address\":"
            << (t.status == ASPEM_TRANSLATION_OK ? std::to_string(t.physical) : "null")
            << ",\"fault_status\":"
            << (t.status == ASPEM_TRANSLATION_FAULT ? std::to_string(t.fault_status) : "null")
            << ",\"table_address\":"
            << (t.status == ASPEM_TRANSLATION_TABLE_UNAVAILABLE ? std::to_string(t.table_address)
                                                                : "null")
            << ",\"tlb_slot\":" << (t.tlb_slot >= 0 ? std::to_string(t.tlb_slot) : "null") << '}';
        return out.str();
    }
    std::string devices_json() const {
        std::array<AspemDebugDevice, 40> devices{};
        const auto n = aspem_machine_inspect_devices(machine(), devices.data(), devices.size());
        std::ostringstream out;
        out << '[';
        for (size_t i = 0; i < std::min(n, devices.size()); ++i) {
            const auto& d = devices[i];
            out << (i ? "," : "") << "{\"base\":" << d.base << ",\"size\":" << d.size
                << ",\"name\":" << quote(d.name) << ",\"field_count\":"
                << aspem_machine_inspect_fields(machine(), d.base, nullptr, 0) << '}';
        }
        out << ']';
        return out.str();
    }
    std::string device_fields_json(uint32_t base) const {
        std::array<AspemDebugDevice, 40> devices{};
        const auto n = aspem_machine_inspect_devices(machine(), devices.data(), devices.size());
        const auto end = devices.begin() + std::min(n, devices.size());
        const auto d =
            std::find_if(devices.begin(), end, [base](const auto& v) { return v.base == base; });
        if (d == end)
            throw std::invalid_argument("Unknown peripheral base");
        std::array<AspemDebugField, 64> fields{};
        const auto count =
            aspem_machine_inspect_fields(machine(), base, fields.data(), fields.size());
        std::ostringstream out;
        out << "{\"base\":" << base << ",\"name\":" << quote(d->name) << ",\"fields\":{";
        for (size_t i = 0; i < std::min(count, fields.size()); ++i)
            out << (i ? "," : "") << quote(fields[i].name) << ':' << fields[i].value;
        out << "}}";
        return out.str();
    }
    static std::string watch_hit_json(const AspemWatchHit& hit) {
        if (!hit.hit)
            return {};
        return ",\"watchpoint\":{\"index\":" + std::to_string(hit.index) +
               ",\"pc\":" + std::to_string(hit.pc) +
               ",\"virtual_address\":" + std::to_string(hit.virtual_address) +
               ",\"physical_address\":" + std::to_string(hit.physical_address) +
               ",\"width\":" + std::to_string(hit.width) +
               ",\"value\":" + std::to_string(hit.value) +
               ",\"access\":" + quote(hit.write ? "write" : "read") + '}';
    }
    std::string watchpoints_json() const {
        std::string result = "[";
        for (const auto& watch : watchpoints()) {
            if (result.size() > 1)
                result += ',';
            result += "{\"address\":" + std::to_string(watch.address) +
                      ",\"length\":" + std::to_string(watch.length) +
                      ",\"access\":" + quote(watch_access_name(watch.access)) +
                      ",\"space\":" + quote(watch.physical ? "physical" : "virtual") + '}';
        }
        return result + ']';
    }
    std::string trace_info_json() const {
        const auto info = trace_info();
        return "{\"active\":" + std::string(info.active ? "true" : "false") +
               ",\"capacity\":" + std::to_string(info.capacity) +
               ",\"count\":" + std::to_string(info.count) +
               ",\"dropped\":" + std::to_string(info.dropped) +
               (info.mode == TraceMode::Instruction
                    ? std::string{}
                    : ",\"mode\":" + quote(trace_mode_name(info.mode))) +
               '}';
    }
    std::string trace_json(size_t limit) const {
        std::string result = "{\"info\":" + trace_info_json() + ",\"rows\":[";
        bool first = true;
        for (const auto& entry : trace_read(limit)) {
            if (!first)
                result += ',';
            first = false;
            if (entry.data.width) {
                const auto& row = entry.data;
                result += "{\"kind\":\"data\",\"access\":" + quote(row.write ? "write" : "read") +
                          ",\"slot\":" + std::to_string(row.slot) +
                          ",\"time_ns\":" + std::to_string(row.time_ns) +
                          ",\"pc\":" + std::to_string(row.pc) +
                          ",\"thumb\":" + (row.thumb ? "true" : "false") +
                          ",\"virtual\":" + std::to_string(row.virtual_address) +
                          ",\"physical\":" + std::to_string(row.physical_address) +
                          ",\"width\":" + std::to_string(row.width) +
                          ",\"value\":" + std::to_string(row.value) + '}';
                continue;
            }
            if (entry.is_exception) {
                const auto& row = entry.exception;
                result += "{\"kind\":\"exception\",\"exception\":" +
                          quote(exception_name(row.vector_offset)) +
                          ",\"slot\":" + std::to_string(row.slot) +
                          ",\"time_ns\":" + std::to_string(row.time_ns) +
                          ",\"pc\":" + std::to_string(row.pc) +
                          ",\"vector\":" + std::to_string(row.vector) +
                          ",\"link\":" + std::to_string(row.link) +
                          ",\"cpsr\":" + std::to_string(row.cpsr) +
                          ",\"next_cpsr\":" + std::to_string(row.next_cpsr);
                if (row.vector_offset == 0xc || row.vector_offset == 0x10)
                    result += ",\"fault_status\":" + std::to_string(row.fault_status) +
                              ",\"fault_address\":" + std::to_string(row.fault_address);
                result += '}';
                continue;
            }
            const auto& row = entry.instruction;
            result += trace_info().mode == TraceMode::Mixed ? "{\"kind\":\"instruction\"," : "{";
            result += "\"slot\":" + std::to_string(row.slot) +
                      ",\"time_ns\":" + std::to_string(row.time_ns) +
                      ",\"pc\":" + std::to_string(row.pc) +
                      ",\"physical\":" + std::to_string(row.physical) +
                      ",\"opcode\":" + std::to_string(row.opcode) +
                      ",\"cpsr\":" + std::to_string(row.cpsr) +
                      ",\"next_pc\":" + std::to_string(row.next_pc) +
                      ",\"width\":" + std::to_string(row.width) +
                      ",\"step_ok\":" + (row.step_ok ? "true" : "false") + '}';
        }
        return result + "]}";
    }
    std::string run_result(uint64_t requested, RunResult r) const {
        return "{\"requested_slots\":" + std::to_string(requested) +
               ",\"completed_slots\":" + std::to_string(r.used) +
               ",\"reason\":" + quote(r.reason()) + watch_hit_json(r.watch) +
               ",\"state\":" + status() + '}';
    }
    static std::string checkpoint_json(CheckpointInfo info) {
        return "{\"id\":" + std::to_string(info.id) +
               ",\"slots\":" + std::to_string(info.elapsed_slots) + '}';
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
            const auto& options = boot_.options();
            return "{\"machine\":\"hp39gii\",\"soc\":\"stmp3770\",\"boot_kind\":" +
                   quote(kinds[static_cast<size_t>(options.kind)]) +
                   ",\"nand_profile\":" + quote(options.profile) +
                   ",\"nand_format\":" + quote(options.nand_format) + ",\"chip_id\":" +
                   std::to_string(options.chip_id ? options.chip_id : 0x37b00000u) +
                   ",\"baseline_sha256\":" + quote(boot_.identity()) +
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
        if (op == "run-until") {
            arity(3);
            RunCondition condition;
            if (args[1] == "display_changed")
                condition = RunCondition::DisplayChanged;
            else if (args[1] == "powered_off")
                condition = RunCondition::PoweredOff;
            else
                throw std::invalid_argument("Unknown run condition");
            const auto budget = number(args[2], max_run_slots);
            const auto result = run_until(budget, number(args[3], max_run_slots), condition);
            return "{\"requested_slots\":" + std::to_string(budget) +
                   ",\"completed_slots\":" + std::to_string(result.used) +
                   ",\"reason\":" + quote(result.reason) + watch_hit_json(result.watch) +
                   ",\"state\":" + status() + '}';
        }
        if (op == "restart") {
            arity(0);
            restart();
            return status();
        }
        if (op == "checkpoint-create") {
            arity(0);
            const auto info = checkpoint_create();
            return checkpoint_json(info);
        }
        if (op == "checkpoint-list") {
            arity(0);
            std::string result = "[";
            for (const auto& info : checkpoints()) {
                if (result.size() > 1)
                    result += ',';
                result += checkpoint_json(info);
            }
            return result + ']';
        }
        if (op == "checkpoint-restore" || op == "checkpoint-drop") {
            arity(1);
            const auto id = static_cast<unsigned>(number(args[1], UINT32_MAX));
            if (op == "checkpoint-restore") {
                checkpoint_restore(id);
                return status();
            }
            checkpoint_drop(id);
            return "{\"dropped\":" + std::to_string(id) + '}';
        }
        if (op == "snapshot-save" || op == "snapshot-restore") {
            arity(1);
            if (op == "snapshot-save")
                save_portable(boot_, path(args[1]));
            else
                restore_portable(boot_, path(args[1]));
            return status();
        }
        if (op == "inspect-hp") {
            arity(0);
            const auto view =
                boot_.options().kind == ImageKind::Nand ? hp::inspect(machine()) : hp::View{};
            auto values = [](const auto& items) {
                std::string rows = "[";
                for (const auto& v : items) {
                    if (rows.size() > 1)
                        rows += ',';
                    rows += "{\"name\":" + quote(v.name) + ",\"value\":" + quote(v.text) +
                            ",\"address\":" + std::to_string(v.address) + "}";
                }
                return rows + "]";
            };
            std::string result =
                "{\"available\":" + std::string(view.globals.empty() ? "false" : "true") +
                ",\"globals\":" + values(view.globals) + ",\"frames\":[";
            for (size_t i = 0; i < view.frames.size(); ++i) {
                const auto& frame = view.frames[i];
                if (i)
                    result += ',';
                result += "{\"function\":" + quote(frame.function) +
                          ",\"statement\":" + std::to_string(frame.statement) +
                          ",\"locals\":" + values(frame.locals) + "}";
            }
            return result +
                   "],\"source_utf16le\":" + quote(hex(view.source.data(), view.source.size())) +
                   "}";
        }
        if (op == "home-plan") {
            if (args.size() < 2 || args.size() > 4 || boot_.options().kind != ImageKind::Nand)
                throw std::invalid_argument("HOME input requires a stock NAND calculator");
            const auto plan =
                home_keys(args[1], args.size() > 2 ? args[2] : "", args.size() > 3 ? args[3] : "");
            std::string keys;
            for (const auto key : plan) {
                if (!keys.empty())
                    keys += ',';
                keys += quote(key);
            }
            return "{\"hold\":" + std::to_string(home_hold) +
                   ",\"settle\":" + std::to_string(home_settle) + ",\"keys\":[" + keys + "]}";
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
            release_all();
            return status();
        }
        if (op == "tap" || op == "sequence") {
            const auto count = (args.size() - 1) / 3;
            if (!count || count > max_taps || (args.size() - 1) % 3 || (op == "tap" && count != 1))
                throw std::invalid_argument("Invalid tap sequence");
            std::vector<Tap> taps;
            taps.reserve(count);
            for (size_t i = 1; i < args.size(); i += 3)
                taps.push_back({key_code(args[i]), number(args[i + 1], max_run_slots),
                                number(args[i + 2], max_run_slots)});
            const auto result = sequence(taps);
            if (op == "tap")
                return run_result(result.requested, {result.used, result.hit, result.watch});
            return "{\"requested_slots\":" + std::to_string(result.requested) +
                   ",\"completed_slots\":" + std::to_string(result.used) +
                   ",\"completed_taps\":" + std::to_string(result.completed) + ",\"reason\":" +
                   quote(result.watch.hit ? "watchpoint"
                         : result.hit     ? "breakpoint"
                                          : "budget") +
                   watch_hit_json(result.watch) + ",\"state\":" + status() + '}';
        }
        if (op == "annunciators") {
            arity(0);
            return annunciator_json(aspem_machine_annunciators(machine()));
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
        if (op == "disassemble") {
            arity(4);
            AspemArmState cpu{};
            aspem_machine_state(machine(), &cpu);
            if (args[3] != "auto" && args[3] != "arm" && args[3] != "thumb")
                throw std::invalid_argument("Unknown instruction mode");
            if (args[4] != "virtual" && args[4] != "physical")
                throw std::invalid_argument("Unknown instruction address space");
            const bool virt = args[4] == "virtual";
            const bool thumb = args[3] == "thumb" || (args[3] == "auto" && (cpu.cpsr & 32u));
            if (args[1] == "pc" && !virt)
                throw std::invalid_argument("Physical instruction view requires an address");
            const uint32_t address = args[1] == "pc"
                                         ? cpu.registers[15]
                                         : static_cast<uint32_t>(number(args[1], UINT32_MAX));
            const auto view = inspect_instructions(machine(), address, number(args[2], 128), thumb,
                                                   virt, breakpoints());
            std::string result = "{\"mode\":" + quote(thumb ? "thumb" : "arm") +
                                 ",\"space\":" + quote(virt ? "virtual" : "physical") +
                                 ",\"width\":" + std::to_string(thumb ? 2 : 4) + ",\"rows\":[";
            for (size_t i = 0; i < view.rows.size(); ++i) {
                const auto& row = view.rows[i];
                if (i)
                    result += ',';
                result += "{\"address\":" + std::to_string(row.address) + ",\"physical_address\":" +
                          (row.readable ? std::to_string(row.physical) : "null") +
                          ",\"opcode\":" + (row.readable ? std::to_string(row.opcode) : "null") +
                          ",\"mnemonic\":" + (row.readable ? quote(row.mnemonic) : "null") +
                          ",\"pc\":" + (row.pc ? "true" : "false") +
                          ",\"breakpoint\":" + (row.breakpoint ? "true" : "false") + '}';
            }
            return result + "]}";
        }
        if (op == "inspect-cpu") {
            arity(0);
            return cpu_inspection_json();
        }
        if (op == "translate") {
            arity(3);
            return translate_json(static_cast<uint32_t>(number(args[1], UINT32_MAX)), args[2],
                                  args[3]);
        }
        if (op == "freeze-set" || op == "freeze-list" || op == "freeze-clear" ||
            op == "freeze-remove") {
            arity(op == "freeze-set" ? 2 : op == "freeze-remove" ? 1 : 0);
            if (op == "freeze-set") {
                require_running();
                arm.set(machine(), args[1], uint32_t(number(args[2], UINT32_MAX)));
            } else if (op == "freeze-clear")
                arm.frozen.clear();
            else if (op == "freeze-remove")
                arm.remove(number(args[1], 127));
            std::ostringstream out;
            out << '[';
            for (size_t i = 0; i < arm.frozen.size(); i++) {
                const auto& f = arm.frozen[i];
                out << (i ? "," : "") << "{\"index\":" << i
                    << ",\"target\":" << quote(ArmDebug::name(f)) << ",\"value\":" << f.value
                    << '}';
            }
            return out.str() + "]";
        }
        if (op == "port-list" || op == "port-write") {
            arity(op == "port-list" ? 0 : 3);
            if (op == "port-write")
                port_write(uint32_t(number(args[1], UINT32_MAX)), uint32_t(number(args[2], 4)),
                           uint32_t(number(args[3], UINT32_MAX)));
            std::ostringstream out;
            out << '[';
            bool first = true;
            for (const auto& r : ArmDebug::ports(machine())) {
                out << (first ? "" : ",") << "{\"name\":" << quote(r.name)
                    << ",\"address\":" << r.address << ",\"width\":4,\"value\":" << r.value << '}';
                first = false;
            }
            return out.str() + "]";
        }
        if (op == "call-stack-list" || op == "call-stack-clear" || op == "call-stack-capture") {
            arity(op == "call-stack-capture" ? 1 : 0);
            if (op == "call-stack-capture") {
                if (args[1] != "on" && args[1] != "off")
                    throw std::invalid_argument("Expected on or off");
                arm.recording(args[1] == "on");
            } else if (op == "call-stack-clear")
                arm.clear_stack();
            std::ostringstream out;
            out << "{\"enabled\":" << (arm.capture ? "true" : "false")
                << ",\"dropped\":" << arm.dropped << ",\"frames\":[";
            for (size_t i = 0; i < arm.frames.size(); i++) {
                const auto& f = arm.frames[i];
                out << (i ? "," : "") << "{\"pc\":" << f.pc << ",\"target\":" << f.target
                    << ",\"return_address\":" << f.resume << ",\"mode\":" << f.mode
                    << ",\"thumb\":" << (f.thumb ? "true" : "false") << '}';
            }
            return out.str() + "]}";
        }
        if (op == "devices") {
            arity(0);
            return devices_json();
        }
        if (op == "device-fields") {
            arity(1);
            return device_fields_json(static_cast<uint32_t>(number(args[1], UINT32_MAX)));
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
        if (op == "trace-start") {
            if (args.size() != 2 && args.size() != 3)
                throw std::invalid_argument("Wrong number of arguments");
            trace_start(number(args[1], max_trace_capacity),
                        args.size() == 3 ? parse_trace_mode(args[2]) : TraceMode::Instruction);
            return trace_info_json();
        }
        if (op == "trace-read") {
            arity(1);
            return trace_json(number(args[1], max_trace_read));
        }
        if (op == "trace-stop" || op == "trace-clear" || op == "trace-info") {
            arity(0);
            if (op == "trace-stop")
                trace_stop();
            else if (op == "trace-clear")
                trace_clear();
            return trace_info_json();
        }
        if (op == "wp-list" || op == "wp-clear") {
            arity(0);
            if (op == "wp-clear")
                clear_watchpoints();
            return watchpoints_json();
        }
        if (op == "wp-add" || op == "wp-remove") {
            bool add = op == "wp-add";
            arity(add ? 4 : 2);
            auto address = static_cast<uint32_t>(number(args[1], UINT32_MAX));
            if (args[2] != "virtual" && args[2] != "physical")
                throw std::invalid_argument("Unknown watchpoint address space");
            AspemWatchpoint watch{address, 0, 0, args[2] == "physical"};
            if (add) {
                watch.length = static_cast<uint32_t>(number(args[3], UINT32_MAX));
                if (args[4] == "read")
                    watch.access = 1;
                else if (args[4] == "write")
                    watch.access = 2;
                else if (args[4] == "read_write")
                    watch.access = 3;
                else
                    throw std::invalid_argument("Unknown watchpoint access");
            }
            change_watchpoint(watch, add);
            return watchpoints_json();
        }
        if (op == "bp-details") {
            arity(0);
            std::string result = "[";
            for (const auto& bp : breakpoint_details()) {
                if (result.size() > 1)
                    result += ',';
                result += "{\"address\":" + std::to_string(bp.address) + ",\"condition\":";
                if (!bp.mask)
                    result += "null";
                else
                    result +=
                        "{\"register\":" + quote(breakpoint_register_name(bp.register_index)) +
                        ",\"mask\":" + std::to_string(bp.mask) +
                        ",\"equals\":" + std::to_string(bp.value) + '}';
                result += '}';
            }
            return result + ']';
        }
        if (op == "breakpoints" || op == "bp-add" || op == "bp-add-if" || op == "bp-remove" ||
            op == "bp-clear") {
            const bool has_address = op == "bp-add" || op == "bp-remove";
            arity(op == "bp-add-if" ? 4 : has_address ? 1 : 0);
            if (op == "bp-add-if") {
                auto address = static_cast<uint32_t>(number(args[1], UINT32_MAX));
                auto reg = static_cast<uint32_t>(number(args[2], 16));
                auto mask = static_cast<uint32_t>(number(args[3], UINT32_MAX));
                auto value = static_cast<uint32_t>(number(args[4], UINT32_MAX));
                if (!mask)
                    throw std::invalid_argument("Conditional breakpoint requires a nonzero mask");
                change_breakpoint(address, true, reg, mask, value);
            } else if (has_address) {
                auto address = static_cast<uint32_t>(number(args[1], UINT32_MAX));
                change_breakpoint(address, op == "bp-add");
            } else if (op == "bp-clear") {
                clear_breakpoints();
            }
            std::string result = "[";
            for (auto address : breakpoints()) {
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
            set_usb(args[1] == "on");
            return status();
        }
        if (op == "battery") {
            arity(1);
            auto code = static_cast<unsigned>(number(args[1], 4095));
            set_battery(code);
            return status();
        }
        if (op == "program-import-batch") {
            if (boot_.options().kind != ImageKind::Nand || args.size() < 3 || args.size() > 33 ||
                args.size() % 2 != 1)
                throw std::invalid_argument("Expected NAND boot and 1..16 Program sources");
            require_stock_storage();
            std::vector<StockObject> items;
            std::set<std::string> names;
            for (size_t i = 1; i < args.size(); i += 2) {
                if (!names.insert(args[i]).second)
                    throw std::invalid_argument("Duplicate Program name");
                items.push_back(
                    new_stock_program(args[i], read_image(path(args[i + 1]), max_program_import)));
            }
            // Keep the original machine untouched until *every* upload has
            // been disconnected and verified through the stock protocol.
            Machine staged{nullptr, &aspem_machine_destroy};
            std::string result = "{\"keys\":[";
            for (const auto& item : items) {
                if (staged)
                    result += ',';
                staged = StockStorage(staged ? staged.get() : machine()).import_new_program(item);
                result += quote(item.key());
            }
            machine_ = std::move(staged);
            arm = {};
            last_watch_ = {};
            trace_stop();
            trace_clear();
            ++generation_;
            return result + "],\"guest_shutdown_required\":true,\"state\":" + status() + '}';
        }
        if (op == "program-import") {
            arity(2);
            if (boot_.options().kind != ImageKind::Nand)
                throw std::invalid_argument("Stock storage requires NAND boot and normal OS HOME");
            const auto bytes = read_image(path(args[2]), max_program_import);
            const auto key = import_stock_program(args[1], bytes);
            return "{\"key\":" + quote(key) + ",\"bytes\":" + std::to_string(bytes.size()) +
                   ",\"guest_shutdown_required\":true,\"state\":" + status() + '}';
        }
        if (op == "storage-list" || op == "program-read" || op == "program-export" ||
            op == "object-read" || op == "object-export") {
            const bool raw = op.starts_with("object-");
            const bool save = op.ends_with("-export");
            arity(op == "storage-list" ? 0 : save ? 2 : 1);
            if (boot_.options().kind != ImageKind::Nand)
                throw std::invalid_argument("Stock storage requires NAND boot and normal OS HOME");
            if (op == "storage-list") {
                const auto objects = stock_objects();
                std::string result = "{\"entries\":[";
                bool first = true;
                for (const auto& item : objects) {
                    if (!first)
                        result += ',';
                    first = false;
                    result += "{\"key\":" + quote(item.key()) +
                              ",\"kind\":" + std::to_string(item.kind) +
                              ",\"index\":" + std::to_string(item.index) +
                              ",\"metadata_bytes\":" + std::to_string(item.payload.size()) + '}';
                    if (result.size() > 240000)
                        throw std::runtime_error("Stock directory exceeds inline response limit");
                }
                return result + "]}";
            }
            // Resolve/validate the caller-selected output path before the fork.
            const auto output = save ? path(args[2]) : std::filesystem::path{};
            const auto bytes = raw ? stock_object(args[1]) : stock_program(args[1]);
            if (save) {
                write_new_file(output, bytes);
                return "{\"bytes\":" + std::to_string(bytes.size()) + '}';
            }
            if (bytes.size() > 65536)
                throw std::runtime_error("Object exceeds inline response limit; use export");
            return "{\"bytes\":" + std::to_string(bytes.size()) +
                   ",\"encoding\":" + quote(raw ? "hex" : "utf-16le-hex") +
                   ",\"data\":" + quote(hex(bytes.data(), bytes.size())) + '}';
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
