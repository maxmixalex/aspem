// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "keyboard.hpp"
#include "arm_debug.hpp"
#include "session.hpp"
#include "stock_storage.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <vector>

namespace aspem {
// Native execution policy shared by the local Agent transport and Qt.
class SessionControls {
  public:
    static constexpr uint64_t max_run_slots = 50000000;
    SessionControls(Machine& machine, std::function<void()> restart)
        : machine_(machine), restart_(std::move(restart)) {}
    const std::string& fault() const {
        return fault_;
    }
    bool usb_connected() const {
        return usb_connected_;
    }
    bool key_pressed(unsigned code) const {
        return code < keys_.size() && keys_[code];
    }
    std::vector<uint32_t> breakpoints() const {
        std::vector<uint32_t> result;
        result.reserve(breakpoints_.size());
        for (const auto& bp : breakpoints_)
            result.push_back(bp.address);
        return result;
    }
    const std::vector<AspemBreakpoint>& breakpoint_details() const {
        return breakpoints_;
    }
    static std::string breakpoint_register_name(uint32_t index) {
        return index == 16 ? "cpsr" : "r" + std::to_string(index);
    }
    const std::vector<AspemWatchpoint>& watchpoints() const {
        return watchpoints_;
    }
    const AspemWatchHit& last_watch_hit() const {
        return last_watch_;
    }
    static const char* watch_access_name(uint32_t access) {
        return access == 1 ? "read" : access == 2 ? "write" : "read_write";
    }
    void change_watchpoint(AspemWatchpoint watch, bool add) {
        const auto it =
            std::find_if(watchpoints_.begin(), watchpoints_.end(), [&](const auto& entry) {
                return entry.address == watch.address && entry.physical == watch.physical;
            });
        if (!add) {
            if (it != watchpoints_.end())
                watchpoints_.erase(it);
            last_watch_ = {};
            return;
        }
        if (!watch.length || !watch.access || watch.access > 3 ||
            uint64_t{watch.address} + watch.length > UINT64_C(0x100000000))
            throw std::invalid_argument("Invalid watchpoint range or access");
        if (it != watchpoints_.end())
            *it = watch;
        else {
            if (watchpoints_.size() == 128)
                throw std::invalid_argument("Watchpoint limit reached");
            watchpoints_.push_back(watch);
        }
        last_watch_ = {};
    }
    void clear_watchpoints() {
        watchpoints_.clear();
        last_watch_ = {};
    }
    static const char* cpu_mode_name(uint32_t mode) {
        switch (mode & 31u) {
        case 0x10:
            return "usr";
        case 0x11:
            return "fiq";
        case 0x12:
            return "irq";
        case 0x13:
            return "svc";
        case 0x17:
            return "abt";
        case 0x1b:
            return "und";
        case 0x1f:
            return "sys";
        default:
            return "unknown";
        }
    }
    static const char* translation_status_name(AspemTranslationStatus status) {
        switch (status) {
        case ASPEM_TRANSLATION_OK:
            return "ok";
        case ASPEM_TRANSLATION_FAULT:
            return "fault";
        case ASPEM_TRANSLATION_TABLE_UNAVAILABLE:
            return "table_unavailable";
        default:
            return "unsupported_endian";
        }
    }
    static const char* translation_source_name(AspemTranslationSource source) {
        switch (source) {
        case ASPEM_TRANSLATION_IDENTITY:
            return "identity";
        case ASPEM_TRANSLATION_TLB:
            return "tlb";
        default:
            return "walk";
        }
    }
    static constexpr size_t max_trace_capacity = 1024;
    static constexpr size_t max_trace_read = 512;
    enum class TraceMode : uint8_t { Instruction, Exception, Mixed, Data };
    static const char* trace_mode_name(TraceMode mode) {
        switch (mode) {
        case TraceMode::Exception:
            return "exception";
        case TraceMode::Data:
            return "data";
        case TraceMode::Mixed:
            return "mixed";
        default:
            return "instruction";
        }
    }
    static TraceMode parse_trace_mode(std::string_view mode) {
        if (mode == "instruction")
            return TraceMode::Instruction;
        if (mode == "exception")
            return TraceMode::Exception;
        if (mode == "data")
            return TraceMode::Data;
        if (mode == "mixed")
            return TraceMode::Mixed;
        throw std::invalid_argument("Unknown trace mode");
    }
    static const char* exception_name(uint32_t offset) {
        switch (offset) {
        case 4:
            return "undefined";
        case 8:
            return "svc";
        case 0xc:
            return "prefetch_abort";
        case 0x10:
            return "data_abort";
        case 0x18:
            return "irq";
        case 0x1c:
            return "fiq";
        default:
            return "unknown";
        }
    }
    struct TraceRow {
        bool is_exception{};
        AspemTraceEntry instruction{};
        AspemExceptionTraceEntry exception{};
        AspemDataTraceEntry data{};
    };
    struct TraceInfo {
        bool active;
        size_t capacity, count;
        uint64_t dropped;
        TraceMode mode;
    };
    TraceInfo trace_info() const {
        return {trace_active_, trace_buffer_.size(), trace_count_, trace_dropped_, trace_mode_};
    }
    void trace_start(size_t capacity, TraceMode mode = TraceMode::Instruction) {
        if (!capacity || capacity > max_trace_capacity)
            throw std::invalid_argument("Trace capacity must be between 1 and 1024");
        trace_buffer_.assign(capacity, {});
        trace_mode_ = mode;
        trace_clear();
        trace_active_ = true;
    }
    void trace_stop() {
        trace_active_ = false;
    }
    void trace_clear() {
        trace_next_ = trace_count_ = 0;
        trace_dropped_ = 0;
    }
    std::vector<TraceRow> trace_read(size_t limit) const {
        if (!limit || limit > max_trace_read)
            throw std::invalid_argument("Trace read limit must be between 1 and 512");
        const size_t count = std::min(limit, trace_count_);
        std::vector<TraceRow> rows;
        rows.reserve(count);
        if (count) {
            const size_t capacity = trace_buffer_.size();
            const size_t start = (trace_next_ + capacity - count) % capacity;
            for (size_t i = 0; i < count; ++i)
                rows.push_back(trace_buffer_[(start + i) % capacity]);
        }
        return rows;
    }
    unsigned generation() const {
        return generation_;
    }
    // Retained checkpoints own independent native machines. A restore forks
    // the stored machine again so subsequent changes cannot alter its baseline.
    static constexpr size_t max_checkpoints = 2;
    struct CheckpointInfo {
        unsigned id;
        uint64_t elapsed_slots;
    };
    std::vector<CheckpointInfo> checkpoints() const {
        std::vector<CheckpointInfo> result;
        result.reserve(checkpoints_.size());
        for (const auto& entry : checkpoints_)
            result.push_back({entry.id, aspem_machine_slots(entry.state.get())});
        return result;
    }
    CheckpointInfo checkpoint_create() {
        if (checkpoints_.size() >= max_checkpoints)
            throw std::invalid_argument("Checkpoint limit reached; discard one first");
        if (next_checkpoint_ == UINT32_MAX)
            throw std::runtime_error("Checkpoint ID space exhausted");
        Machine copy(aspem_machine_fork(machine()), &aspem_machine_destroy);
        if (!copy)
            throw std::runtime_error("Native machine fork failed");
        const auto id = next_checkpoint_;
        const auto elapsed_slots = aspem_machine_slots(copy.get());
        checkpoints_.push_back({id, std::move(copy), keys_, breakpoints_, watchpoints_, fault_,
                                usb_connected_, battery_adc_, battery_set_});
        ++next_checkpoint_;
        return {id, elapsed_slots};
    }
    void checkpoint_restore(unsigned id) {
        const auto& entry = find_checkpoint(id);
        Machine copy(aspem_machine_fork(entry.state.get()), &aspem_machine_destroy);
        if (!copy)
            throw std::runtime_error("Native checkpoint restore failed");
        // Allocate host metadata before replacing the current machine.
        auto breakpoints = entry.breakpoints;
        auto watchpoints = entry.watchpoints;
        auto fault = entry.fault;
        machine_ = std::move(copy);
        keys_ = entry.keys;
        breakpoints_ = std::move(breakpoints);
        watchpoints_ = std::move(watchpoints);
        last_watch_ = {};
        arm = {};
        trace_stop();
        trace_clear();
        fault_ = std::move(fault);
        usb_connected_ = entry.usb_connected;
        battery_adc_ = entry.battery_adc;
        battery_set_ = entry.battery_set;
        ++generation_;
    }
    // Disk files carry guest machine state, not session-local debugger settings.
    // Reading inputs is passive: replaying them could wake a powered-off
    // machine or perturb pending peripheral events.
    void save_portable(const BootInputs& boot, const std::filesystem::path& path) const {
        require_running();
        if (aspem_machine_faulted(machine()))
            throw std::runtime_error("Cannot save a faulted machine");
        save_state(machine(), boot, path);
    }
    void restore_portable(const BootInputs& boot, const std::filesystem::path& path) {
        auto replacement = restore_state(boot, path);
        const auto inputs = restored_inputs(replacement.get());
        machine_ = std::move(replacement);
        apply_restored_inputs(inputs);
        fault_.clear();
        last_watch_ = {};
        arm = {};
        trace_stop();
        trace_clear();
        ++generation_;
    }
    // Used only for a freshly constructed session launched from a disk state.
    void initialize_restored_inputs() {
        apply_restored_inputs(restored_inputs(machine()));
    }
    // Create an independent live session; checkpoints are not recursively copied.
    // The destination is a fresh, unloaded session with the same immutable boot inputs.
    void fork_into(SessionControls& target) const {
        if (!machine() || target.machine())
            throw std::invalid_argument("Fork requires a loaded source and an empty destination");
        Machine copy(aspem_machine_fork(machine()), &aspem_machine_destroy);
        if (!copy)
            throw std::runtime_error("Native machine fork failed");
        auto breakpoints = breakpoints_;
        auto watchpoints = watchpoints_;
        auto fault = fault_;
        target.machine_ = std::move(copy);
        target.keys_ = keys_;
        target.breakpoints_ = std::move(breakpoints);
        target.watchpoints_ = std::move(watchpoints);
        target.last_watch_ = {};
        target.fault_ = std::move(fault);
        target.usb_connected_ = usb_connected_;
        target.battery_adc_ = battery_adc_;
        target.battery_set_ = battery_set_;
    }
    void checkpoint_drop(unsigned id) {
        const auto it = std::find_if(checkpoints_.begin(), checkpoints_.end(),
                                     [id](const auto& entry) { return entry.id == id; });
        if (it == checkpoints_.end())
            throw std::invalid_argument("Unknown checkpoint ID");
        checkpoints_.erase(it);
    }
    void restart() {
        restart_();
        fault_.clear();
        keys_.fill(false);
        breakpoints_.clear();
        clear_watchpoints();
        arm = {};
        trace_stop();
        trace_clear();
        usb_connected_ = battery_set_ = false;
        ++generation_;
    }
    void release_all() {
        require_running();
        for (const auto& [name, code] : key_codes) {
            (void)name;
            if (keys_[code])
                key(code, false);
        }
    }
    // Rev 17818 HOME entry. Send real matrix transitions, never alter guest RAM.
    // The caller must start at an empty HOME line or the debugger softkey menu.
    static constexpr uint64_t home_hold = 8500000, home_settle = 17500000;
    using HomeKeys = std::vector<std::string_view>;
    HomeKeys home_keys(std::string_view action, std::string_view name = {},
                       std::string_view value = {}) const {
        require_running();
        if (usb_connected_ || aspem_machine_powered_off(machine()) ||
            std::any_of(keys_.begin(), keys_.end(), [](bool down) { return down; }) ||
            (aspem_machine_annunciators(machine()) &
             (ASPEM_ANN_LEFT | ASPEM_ANN_RIGHT | ASPEM_ANN_UPPER | ASPEM_ANN_LOWER)))
            throw std::invalid_argument("Release keys, clear modifiers and disconnect USB first");
        constexpr std::array<std::string_view, 26> letters{
            "vars",   "math",  "fraction", "variable", "sin", "cos", "tan", "ln", "log",
            "square", "power", "(",        ")",        "/",   ",",   "7",   "8",  "9",
            "*",      "4",     "5",        "6",        "-",   "1",   "2",   "3"};
        constexpr std::array<std::string_view, 10> digits{"0", "1", "2", "3", "4",
                                                          "5", "6", "7", "8", "9"};
        constexpr std::array<std::string_view, 5> actions{"over", "step", "variables", "stop",
                                                          "contents"};
        if (name.empty() && value.empty()) {
            for (size_t i = 0; i < actions.size(); ++i)
                if (action == actions[i])
                    return {key_codes[i].first};
        }
        const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
        if (name.empty() || name.size() > 8 || !upper(name.front()) ||
            name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") !=
                std::string_view::npos)
            throw std::invalid_argument(
                "Use a name starting with A-Z, followed by up to seven letters or digits");
        HomeKeys plan;
        if (action == "store" || action == "recall") {
            if (name.size() != 1 || (action == "recall" && !value.empty()))
                throw std::invalid_argument("A HOME variable must be A-Z");
            if (action == "store") {
                if (value.starts_with('-')) {
                    plan.push_back("neg");
                    value.remove_prefix(1);
                }
                if (value.empty() || value.size() > 12 ||
                    value.find_first_not_of("0123456789") != std::string_view::npos)
                    throw std::invalid_argument("Use a signed integer of up to 12 digits");
                for (char c : value)
                    plan.push_back(digits[c - '0']);
                plan.emplace_back("f1");
            }
            plan.insert(plan.end(), {"alpha", letters[name.front() - 'A'], "enter"});
            return plan;
        }
        if (!value.empty() || (action != "run" && action != "debug"))
            throw std::invalid_argument("Unknown HOME action");
        // debug is case sensitive. Shift, Alpha toggles the locked alphabet.
        if (action == "debug")
            plan = {"alpha", "alpha", "shift", "alpha", "variable", "sin",
                    "math",  "5",     "tan",   "alpha", "("};
        bool locked = false;
        for (const char c : name) {
            if (upper(c) != locked) {
                if (!locked)
                    plan.emplace_back("alpha");
                plan.emplace_back("alpha");
                locked = !locked;
            }
            plan.push_back(locked ? letters[c - 'A'] : digits[c - '0']);
        }
        if (locked)
            plan.emplace_back("alpha");
        plan.insert(plan.end(), {"(", ")"});
        if (action == "debug")
            plan.emplace_back(")");
        plan.emplace_back("enter");
        return plan;
    }
    ArmDebug arm;
    void port_write(uint32_t address, uint32_t width, uint32_t value) {
        require_running();
        const auto regs = ArmDebug::ports(machine());
        if (usb_connected_ || width != 4 ||
            std::none_of(regs.begin(), regs.end(),
                         [&](const auto& r) { return r.address == address; }))
            throw std::invalid_argument(
                "Expected disconnected USB and an editable 32-bit GPIO register");
        check_execution(aspem_machine_write(machine(), address, width, value));
    }
    void require_stock_storage() const {
        if (!arm.frozen.empty())
            throw std::invalid_argument("Clear frozen values before storage transfers");
        require_running();
        if (!machine() || usb_connected_ || aspem_machine_powered_off(machine()) ||
            std::any_of(keys_.begin(), keys_.end(), [](bool down) { return down; }))
            throw std::invalid_argument(
                "Stock storage requires a running, disconnected guest with released keys");
    }
    std::vector<StockObject> stock_objects() const {
        require_stock_storage();
        return StockStorage(machine()).list();
    }
    std::vector<uint8_t> stock_program(std::string_view key) const {
        if (!key.starts_with("06"))
            throw std::invalid_argument("Expected a Program identity");
        return stock_object(key);
    }
    std::vector<uint8_t> stock_object(std::string_view key) const {
        if (key.size() < 4 || key.size() > 512 || key.size() % 4 ||
            key.find_first_not_of("0123456789abcdef") != std::string_view::npos)
            throw std::invalid_argument("Invalid stock object identity");
        require_stock_storage();
        return StockStorage(machine()).object(key);
    }
    std::string import_stock_program(std::string_view name, std::span<const uint8_t> bytes) {
        const auto item = new_stock_program(name, bytes);
        require_stock_storage();
        auto key = item.key();
        auto next = StockStorage(machine()).import_new_program(item);
        machine_ = std::move(next);
        last_watch_ = {};
        arm = {};
        trace_stop();
        trace_clear();
        ++generation_;
        return key;
    }
    void set_usb(bool connected) {
        require_running();
        check_execution(aspem_machine_set_usb_connected(machine(), connected));
        usb_connected_ = connected;
    }
    void set_battery(unsigned code) {
        if (code > 4095)
            throw std::invalid_argument("Battery ADC out of range");
        require_running();
        check_execution(aspem_machine_set_battery_adc(machine(), code));
        battery_adc_ = code;
        battery_set_ = true;
    }
    void change_breakpoint(uint32_t address, bool add, uint32_t reg = 0, uint32_t mask = 0,
                           uint32_t value = 0) {
        if (address & 1)
            throw std::invalid_argument("Breakpoint address must be halfword aligned");
        if (reg > 16 || (value & ~mask))
            throw std::invalid_argument("Invalid breakpoint register, mask or value");
        const auto it =
            std::lower_bound(breakpoints_.begin(), breakpoints_.end(), address,
                             [](const auto& bp, uint32_t addr) { return bp.address < addr; });
        const bool exists = it != breakpoints_.end() && it->address == address;
        if (add) {
            const AspemBreakpoint bp{address, reg, mask, value};
            if (exists)
                *it = bp;
            else {
                if (breakpoints_.size() == 128)
                    throw std::invalid_argument("Breakpoint limit reached");
                breakpoints_.insert(it, bp);
            }
        } else if (exists) {
            breakpoints_.erase(it);
        }
    }
    void clear_breakpoints() {
        breakpoints_.clear();
    }
    void require_running() const {
        if (!fault_.empty())
            throw std::runtime_error(
                "Guest fault is latched; restore a healthy checkpoint or cold restart");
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
        AspemWatchHit watch{};
        const char* reason() const {
            return watch.hit ? "watchpoint" : hit ? "breakpoint" : "budget";
        }
    };
    RunResult run(uint64_t slots, bool honor_breakpoints) {
        if (slots > max_run_slots)
            throw std::invalid_argument("Execution budget exceeds session limit");
        require_running();
        const auto before = aspem_machine_slots(machine());
        AspemOcromStatus rom{};
        aspem_machine_ocrom_status(machine(), &rom);
        bool hit = false;
        last_watch_ = {};
        while (aspem_machine_slots(machine()) - before < slots && !hit) {
            const auto remaining = slots - (aspem_machine_slots(machine()) - before);
            const auto budget = std::min(remaining, rom.backed ? max_run_slots : UINT64_C(1000000));
            const auto old = aspem_machine_slots(machine());
            bool pc_hit = false;
            const bool debug =
                honor_breakpoints && (!breakpoints_.empty() || !watchpoints_.empty());
            const bool ok =
                (trace_active_ || arm.capture || !arm.frozen.empty())
                    ? aspem_machine_run_frozen(
                          machine(), budget, breakpoints_.data(), debug ? breakpoints_.size() : 0,
                          &pc_hit, watchpoints_.data(), debug ? watchpoints_.size() : 0,
                          &last_watch_,
                          arm.capture || (trace_active_ && (trace_mode_ == TraceMode::Instruction ||
                                                            trace_mode_ == TraceMode::Mixed))
                              ? trace_sink
                              : nullptr,
                          trace_active_ && (trace_mode_ == TraceMode::Exception ||
                                            trace_mode_ == TraceMode::Mixed)
                              ? exception_sink
                              : nullptr,
                          trace_active_ && trace_mode_ == TraceMode::Data ? data_sink : nullptr,
                          this, arm.frozen.data(), arm.frozen.size())
                : debug ? aspem_machine_run_debug(machine(), budget, breakpoints_.data(),
                                                  breakpoints_.size(), &pc_hit, watchpoints_.data(),
                                                  watchpoints_.size(), &last_watch_)
                        : aspem_machine_run(machine(), budget);
            check_execution(ok);
            hit = pc_hit || last_watch_.hit;
            if (!hit && aspem_machine_slots(machine()) == old) {
                fault_ = "Native execution made no progress";
                throw std::runtime_error(fault_);
            }
        }
        return {aspem_machine_slots(machine()) - before, hit, last_watch_};
    }
    static constexpr size_t max_taps = 32;
    struct Tap {
        unsigned code;
        uint64_t hold, settle;
    };
    struct SequenceResult {
        uint64_t requested{}, used{};
        size_t completed{};
        bool hit{};
        AspemWatchHit watch{};
    };
    SequenceResult sequence(std::span<const Tap> taps) {
        require_running();
        if (taps.empty() || taps.size() > max_taps)
            throw std::invalid_argument("Invalid tap sequence length");
        SequenceResult result;
        // Validate the entire plan before touching guest input or time.
        for (const auto& tap : taps) {
            if (tap.code >= keys_.size() || keys_[tap.code] ||
                std::none_of(key_codes.begin(), key_codes.end(),
                             [&](const auto& item) { return item.second == tap.code; }) ||
                !tap.hold || tap.hold > max_run_slots - result.requested ||
                tap.settle > max_run_slots - result.requested - tap.hold)
                throw std::invalid_argument(
                    "Tap requires a released key and a bounded positive hold");
            result.requested += tap.hold + tap.settle;
        }
        for (const auto& tap : taps) {
            key(tap.code, true);
            try {
                const auto held = run(tap.hold, true);
                key(tap.code, false);
                const auto settled = held.hit ? RunResult{} : run(tap.settle, true);
                result.used += held.used + settled.used;
                if (held.hit || settled.hit) {
                    result.hit = true;
                    result.watch = held.hit ? held.watch : settled.watch;
                    break;
                }
                ++result.completed;
            } catch (...) {
                // A failed guest must not retain a synthetic tap.
                aspem_machine_key(machine(), tap.code, false);
                keys_[tap.code] = false;
                throw;
            }
        }
        return result;
    }
    enum class RunCondition : uint8_t { DisplayChanged, PoweredOff };
    struct ConditionalResult {
        uint64_t used{};
        const char* reason = "budget";
        AspemWatchHit watch{};
    };
    ConditionalResult run_until(uint64_t budget, uint64_t poll, RunCondition condition) {
        require_running();
        if (budget > max_run_slots || poll < 50000 || poll > max_run_slots)
            throw std::invalid_argument("Invalid conditional execution budget or polling interval");
        using Frame = std::array<uint8_t, ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT>;
        Frame baseline{}, current{};
        const auto initial_segments = aspem_machine_annunciators(machine());
        if (condition == RunCondition::DisplayChanged &&
            !aspem_machine_frame(machine(), baseline.data(), baseline.size()))
            throw std::runtime_error("Cannot capture initial display");
        ConditionalResult result;
        const auto matched = [&] {
            if (condition == RunCondition::PoweredOff)
                return aspem_machine_powered_off(machine());
            if (!aspem_machine_frame(machine(), current.data(), current.size()))
                throw std::runtime_error("Cannot observe display");
            return current != baseline || initial_segments != aspem_machine_annunciators(machine());
        };
        while (true) {
            if (matched()) {
                result.reason =
                    condition == RunCondition::PoweredOff ? "powered_off" : "display_changed";
                break;
            }
            if (result.used == budget)
                break;
            const auto part = run(std::min(poll, budget - result.used), true);
            result.used += part.used;
            if (part.hit) {
                result.reason = part.reason();
                result.watch = part.watch;
                break;
            }
        }
        return result;
    }
    void key(unsigned code, bool down) {
        if (code >= keys_.size() ||
            std::none_of(key_codes.begin(), key_codes.end(),
                         [code](const auto& item) { return item.second == code; }))
            throw std::invalid_argument("Unknown key code");
        require_running();
        if (keys_[code] == down)
            return;
        check_execution(aspem_machine_key(machine(), code, down));
        keys_[code] = down;
    }

  private:
    static AspemBoardInputs restored_inputs(const AspemMachine* source) {
        AspemBoardInputs inputs{};
        if (aspem_machine_faulted(source) || !aspem_machine_board_inputs(source, &inputs))
            throw std::runtime_error("State contains a faulted or invalid machine");
        return inputs;
    }
    void apply_restored_inputs(const AspemBoardInputs& inputs) {
        keys_.fill(false);
        for (const auto& [name, code] : key_codes) {
            (void)name;
            keys_[code] = (inputs.keys[code / 64] & (UINT64_C(1) << (code % 64))) != 0;
        }
        usb_connected_ = inputs.usb_connected;
        battery_adc_ = inputs.battery_adc;
        battery_set_ = true; // A restored ADC is known, even if it equals the default.
    }
    std::vector<TraceRow> trace_buffer_;
    TraceMode trace_mode_ = TraceMode::Instruction;
    size_t trace_next_{}, trace_count_{};
    uint64_t trace_dropped_{};
    bool trace_active_{};
    void append_trace(const TraceRow& row) {
        trace_buffer_[trace_next_] = row;
        trace_next_ = (trace_next_ + 1) % trace_buffer_.size();
        if (trace_count_ < trace_buffer_.size())
            ++trace_count_;
        else if (trace_dropped_ != UINT64_MAX)
            ++trace_dropped_;
    }
    static void data_sink(void* opaque, const AspemDataTraceEntry* entry) {
        static_cast<SessionControls*>(opaque)->append_trace({false, {}, {}, *entry});
    }
    static void trace_sink(void* opaque, const AspemTraceEntry* entry) {
        auto& controls = *static_cast<SessionControls*>(opaque);
        controls.arm.observe(*entry);
        if (controls.trace_active_ && (controls.trace_mode_ == TraceMode::Instruction ||
                                       controls.trace_mode_ == TraceMode::Mixed))
            controls.append_trace({false, *entry, {}});
    }
    static void exception_sink(void* opaque, const AspemExceptionTraceEntry* entry) {
        static_cast<SessionControls*>(opaque)->append_trace({true, {}, *entry});
    }
    struct Checkpoint {
        unsigned id;
        Machine state;
        std::array<bool, 81> keys;
        std::vector<AspemBreakpoint> breakpoints;
        std::vector<AspemWatchpoint> watchpoints;
        std::string fault;
        bool usb_connected;
        unsigned battery_adc;
        bool battery_set;
    };
    std::vector<Checkpoint> checkpoints_;
    unsigned next_checkpoint_ = 1;
    const Checkpoint& find_checkpoint(unsigned id) const {
        const auto it = std::find_if(checkpoints_.begin(), checkpoints_.end(),
                                     [id](const auto& entry) { return entry.id == id; });
        if (it == checkpoints_.end())
            throw std::invalid_argument("Unknown checkpoint ID");
        return *it;
    }

  protected:
    Machine& machine_;
    std::function<void()> restart_;
    std::array<bool, 81> keys_{};
    std::vector<AspemBreakpoint> breakpoints_;
    std::vector<AspemWatchpoint> watchpoints_;
    AspemWatchHit last_watch_{};
    std::string fault_;
    bool usb_connected_{};
    unsigned generation_{};
    unsigned battery_adc_ = 0;
    bool battery_set_{};

    AspemMachine* machine() const {
        return machine_.get();
    }
};
} // namespace aspem
