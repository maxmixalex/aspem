// SPDX-License-Identifier: GPL-2.0-or-later
#include "session.hpp"
#include "agent_session.hpp"
#include "keyboard.hpp"
#include "usb_probe.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr uint64_t max_steps = UINT64_C(10000000000);
constexpr uint64_t max_batch = 100000000;
constexpr size_t max_nand = 256ULL * 1024 * 1024;

void usage(std::ostream& out) {
    out << "Aspem native CLI\n"
           "Usage: aspem-cli --sram|--rom|--sb|--nand IMAGE STEPS [FRAME.pgm] [OPTIONS]\n"
           "  --json                   Emit structured boot and CPU results\n"
           "  --session                Persistent native line protocol (STEPS must be 0)\n"
           "  --nand-image FILE        Attach an independent NAND working copy\n"
           "  --ocrom FILE             Attach 64 KiB OCROM without executing its reset vector\n"
           "  --nand-profile NAME      legacy, k9f1g08u0d-cs0, h27u1g8f2b-cs0\n"
           "  --nand-format NAME       normalized (default), stmp3770-ecc4 (raw 132 MiB)\n"
           "  --key SLOT:NAME:HOLD     Schedule a key tap; different keys may overlap\n"
           "  --usb SLOT:on|off        Connect/disconnect the virtual USB host cable\n"
           "  --usb-enumerate          Probe cold-attached USB within STEPS (no timed inputs)\n"
           "  --usb-enumerate-at SLOT   Attach and probe USB after scheduled guest inputs\n"
           "  --usb-suspend-resume     Enumerate, suspend, resume and verify EP0/HID\n"
           "  --battery-adc SLOT:CODE  Set raw battery ADC input (0..4095)\n"
           "  --chip-id NUMBER         Override the modeled DIGCTL chip identity\n"
           "  --entry NUMBER           SRAM entry address (bit 0 selects Thumb)\n"
           "  --frame FILE             Export LCD PGM (also on a diagnostic stop)\n"
           "  --export-nand FILE       Export virtual NAND in its selected layout\n"
           "  --help / --version\n"
           "All source images are read-only; STEPS counts functional execution slots.\n";
}

uint64_t number(std::string_view text, uint64_t limit) {
    int base = 10;
    if (text.starts_with("0x") || text.starts_with("0X")) {
        base = 16;
        text.remove_prefix(2);
    }
    uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        value > limit)
        throw std::invalid_argument("Invalid numeric argument");
    return value;
}

struct KeyTap {
    uint64_t slot{}, hold{};
    unsigned code{};
};
KeyTap parse_key(std::string_view value) {
    const auto first = value.find(':');
    const auto second = first == value.npos ? value.npos : value.find(':', first + 1);
    if (second == value.npos)
        throw std::invalid_argument("Key tap requires SLOT:NAME:HOLD");
    return {number(value.substr(0, first), max_steps), number(value.substr(second + 1), max_steps),
            aspem::key_code(value.substr(first + 1, second - first - 1))};
}

enum class InputKind : std::uint8_t { KeyRelease, KeyPress, Usb, BatteryAdc };
struct InputEvent {
    uint64_t slot{};
    InputKind kind{};
    unsigned value{};
};
InputEvent parse_input(std::string_view value, InputKind kind) {
    const auto sep = value.find(':');
    if (sep == value.npos)
        throw std::invalid_argument("Input event requires SLOT:VALUE");
    const auto slot = number(value.substr(0, sep), max_steps);
    const auto setting = value.substr(sep + 1);
    if (kind == InputKind::Usb) {
        if (setting != "on" && setting != "off")
            throw std::invalid_argument("USB event requires on or off");
        return {slot, kind, setting == "on" ? 1u : 0u};
    }
    return {slot, kind, static_cast<unsigned>(number(setting, 0xfff))};
}

struct Options {
    aspem::ImageKind kind{};
    std::filesystem::path image, nand, ocrom, frame, export_nand;
    std::string profile = "legacy", nand_format = "normalized";
    std::vector<KeyTap> keys;
    std::vector<InputEvent> events;
    uint64_t steps{};
    std::optional<uint64_t> usb_attach_slot;
    uint32_t chip_id{}, entry{};
    bool entry_given{}, json{}, usb_enumerate{}, usb_suspend_resume{}, session{};
};

Options parse(int argc, char** argv) {
    if (argc < 4)
        throw std::invalid_argument("Missing image or execution budget");
    Options options;
    const std::string_view mode(argv[1]);
    if (mode == "--sram")
        options.kind = aspem::ImageKind::Sram;
    else if (mode == "--rom")
        options.kind = aspem::ImageKind::Rom;
    else if (mode == "--sb")
        options.kind = aspem::ImageKind::Sb;
    else if (mode == "--nand")
        options.kind = aspem::ImageKind::Nand;
    else
        throw std::invalid_argument("Unknown image type");
    options.image = argv[2];
    options.steps = number(argv[3], max_steps);
    for (int i = 4; i < argc; ++i) {
        const std::string_view flag(argv[i]);
        auto argument = [&]() -> std::string_view {
            if (++i >= argc)
                throw std::invalid_argument("Missing option value");
            return argv[i];
        };
        if (flag == "--json")
            options.json = true;
        else if (flag == "--session")
            options.session = true;
        else if (flag == "--usb-enumerate")
            options.usb_enumerate = true;
        else if (flag == "--usb-enumerate-at") {
            if (options.usb_attach_slot)
                throw std::invalid_argument("Duplicate USB attach slot");
            options.usb_enumerate = true;
            options.usb_attach_slot = number(argument(), max_steps);
        } else if (flag == "--usb-suspend-resume")
            options.usb_enumerate = options.usb_suspend_resume = true;
        else if (flag == "--nand-image")
            options.nand = argument();
        else if (flag == "--ocrom") {
            if (!options.ocrom.empty())
                throw std::invalid_argument("Duplicate OCROM input");
            options.ocrom = argument();
        } else if (flag == "--nand-profile")
            options.profile = argument();
        else if (flag == "--nand-format")
            options.nand_format = argument();
        else if (flag == "--key")
            options.keys.push_back(parse_key(argument()));
        else if (flag == "--usb")
            options.events.push_back(parse_input(argument(), InputKind::Usb));
        else if (flag == "--battery-adc")
            options.events.push_back(parse_input(argument(), InputKind::BatteryAdc));
        else if (flag == "--chip-id")
            options.chip_id = static_cast<uint32_t>(number(argument(), UINT32_MAX));
        else if (flag == "--entry") {
            options.entry = static_cast<uint32_t>(number(argument(), UINT32_MAX));
            options.entry_given = true;
        } else if (flag == "--frame") {
            if (!options.frame.empty())
                throw std::invalid_argument("Duplicate frame output");
            options.frame = argument();
        } else if (flag == "--export-nand")
            options.export_nand = argument();
        else if (!flag.starts_with("-") && options.frame.empty())
            options.frame = flag; // Original positional frame argument.
        else
            throw std::invalid_argument("Unknown or duplicate option");
    }
    if (options.session &&
        (options.steps || options.json || options.usb_enumerate || !options.keys.empty() ||
         !options.events.empty() || !options.frame.empty() || !options.export_nand.empty()))
        throw std::invalid_argument("Session requires zero steps and no one-shot actions");
    if (options.usb_enumerate && !options.usb_attach_slot &&
        (!options.keys.empty() || !options.events.empty()))
        throw std::invalid_argument(
            "Cold USB enumeration probe cannot be combined with timed inputs");
    if (options.usb_attach_slot && *options.usb_attach_slot >= options.steps)
        throw std::invalid_argument("USB attach slot must precede the execution budget");
    if (!options.ocrom.empty() && options.kind == aspem::ImageKind::Rom)
        throw std::invalid_argument("--ocrom cannot accompany direct --rom boot");
    if (options.entry_given && options.kind != aspem::ImageKind::Sram)
        throw std::invalid_argument("--entry requires --sram");
    if (!options.nand.empty() && options.kind == aspem::ImageKind::Nand)
        throw std::invalid_argument("--nand-image cannot accompany --nand");
    if (options.profile != "legacy" && options.profile != "k9f1g08u0d-cs0" &&
        options.profile != "h27u1g8f2b-cs0")
        throw std::invalid_argument("Unknown NAND profile");
    if (options.nand_format != "normalized" && options.nand_format != "stmp3770-ecc4")
        throw std::invalid_argument("Unknown NAND image format");
    if (options.nand_format != "normalized" && options.kind != aspem::ImageKind::Nand &&
        options.nand.empty())
        throw std::invalid_argument("NAND format requires a NAND image");
    std::stable_sort(options.keys.begin(), options.keys.end(),
                     [](const KeyTap& a, const KeyTap& b) { return a.slot < b.slot; });
    std::array<uint64_t, 81> last_end{};
    for (const auto& tap : options.keys) {
        if (!tap.hold || tap.slot < last_end[tap.code] || tap.slot > options.steps ||
            tap.hold > options.steps - tap.slot)
            throw std::invalid_argument(
                "Key taps must fit the budget and cannot overlap the same key");
        last_end[tap.code] = tap.slot + tap.hold;
        options.events.push_back({tap.slot, InputKind::KeyPress, tap.code});
        options.events.push_back({last_end[tap.code], InputKind::KeyRelease, tap.code});
    }
    for (const auto& event : options.events) {
        if (event.slot > options.steps)
            throw std::invalid_argument("Input event exceeds execution budget");
        if (options.usb_attach_slot &&
            (event.kind == InputKind::Usb || event.slot > *options.usb_attach_slot))
            throw std::invalid_argument(
                "Timed inputs must finish by the USB probe attach slot; no explicit cable events");
    }
    // At a shared boundary release old taps before pressing new ones.
    std::stable_sort(options.events.begin(), options.events.end(),
                     [](const InputEvent& a, const InputEvent& b) {
                         if (a.slot != b.slot)
                             return a.slot < b.slot;
                         return a.kind == InputKind::KeyRelease && b.kind != InputKind::KeyRelease;
                     });
    return options;
}

void json_string(std::ostream& out, std::string_view text) {
    constexpr std::string_view digits = "0123456789abcdef";
    out << '"';
    for (unsigned char ch : text) {
        if (ch == '"' || ch == '\\')
            out << '\\' << static_cast<char>(ch);
        else if (ch < 0x20)
            out << "\\u00" << digits[ch >> 4] << digits[ch & 15];
        else
            out << static_cast<char>(ch);
    }
    out << '"';
}

struct Result {
    bool loaded{}, completed{}, powered_off{};
    uint64_t slots_requested{}, slots_completed{}, time_ns{};
    AspemBootInfo boot{};
    AspemBootProgress progress{};
    AspemArmState state{};
    AspemActivity activity{};
    AspemOcromStatus ocrom{};
    std::array<size_t, 2> serial_bytes{};
    std::array<uint64_t, 2> serial_dropped{};
    unsigned frame_levels{}, keys_completed{}, input_events_completed{};
    std::string error;
    aspem::UsbProbeResult usb;
};

std::string hex_bytes(const std::vector<uint8_t>& data) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    for (auto byte : data) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

void report(const Options& options, const Result& result) {
    const auto& s = result.state;
    if (!options.json) {
        if (result.completed)
            std::cout << "Completed " << result.slots_completed << " execution slots; "
                      << s.instructions << " guest instructions (including boot)\n";
        else
            std::cerr << result.error << " (PC=0x" << std::hex << s.registers[15] << std::dec
                      << ", instructions=" << s.instructions << ", stop=" << s.stop.status << ")\n";
        if (options.usb_enumerate && result.usb.enumerated)
            std::cout << "USB device descriptor: " << hex_bytes(result.usb.device) << '\n'
                      << "USB configuration: " << hex_bytes(result.usb.configuration) << '\n';
        if (options.usb_suspend_resume && result.usb.resumed)
            std::cout << "USB suspend/resume verified\n";
        return;
    }
    std::cout << std::boolalpha
              << "{\"schema\":\"aspem.cli.result.v1\",\"loaded\":" << result.loaded
              << ",\"completed\":" << result.completed
              << ",\"requested_slots\":" << result.slots_requested
              << ",\"completed_slots\":" << result.slots_completed
              << ",\"virtual_time_ns\":" << result.time_ns
              << ",\"boot\":{\"entry\":" << result.boot.entry
              << ",\"ncb_block\":" << result.boot.ncb_block
              << ",\"ldlb_block\":" << result.boot.ldlb_block
              << ",\"commands\":" << result.progress.commands_executed
              << ",\"calls_returned\":" << result.progress.calls_returned
              << ",\"call_steps\":" << result.progress.call_steps << ",\"message\":";
    json_string(std::cout, result.progress.message);
    std::cout << "},\"cpu\":{\"pc\":" << s.registers[15] << ",\"cpsr\":" << s.cpsr
              << ",\"control\":" << s.control << ",\"ttb\":" << s.ttb << ",\"dfsr\":" << s.dfsr
              << ",\"ifsr\":" << s.ifsr << ",\"far\":" << s.far
              << ",\"instructions\":" << s.instructions << ",\"exceptions\":" << s.exceptions
              << ",\"sleeping\":" << s.sleeping << ",\"registers\":[";
    for (unsigned i = 0; i < 16; i++) {
        if (i)
            std::cout << ',';
        std::cout << s.registers[i];
    }
    std::cout << "],\"stop\":{\"status\":" << s.stop.status << ",\"pc\":" << s.stop.pc
              << ",\"instruction\":" << s.stop.instruction << ",\"address\":" << s.stop.address
              << ",\"detail\":" << s.stop.detail << "}},\"frame_levels\":" << result.frame_levels
              << ",\"activity\":{\"gated_slots\":" << result.activity.gated_slots
              << ",\"clock_running\":" << result.activity.clock_running
              << ",\"irq\":" << result.activity.irq << ",\"fiq\":" << result.activity.fiq
              << ",\"display_on\":" << result.activity.display_on
              << ",\"powered_off\":" << result.powered_off << "}"
              << ",\"serial\":{\"debug_bytes\":" << result.serial_bytes[0]
              << ",\"debug_dropped\":" << result.serial_dropped[0]
              << ",\"app_bytes\":" << result.serial_bytes[1]
              << ",\"app_dropped\":" << result.serial_dropped[1] << "}"
              << ",\"ocrom\":{\"backed\":" << result.ocrom.backed
              << ",\"unbacked_reads\":" << result.ocrom.unbacked_reads
              << ",\"first_unbacked_address\":" << result.ocrom.first_unbacked_address << "}"
              << ",\"keys_completed\":" << result.keys_completed
              << ",\"input_events_completed\":" << result.input_events_completed;
    if (options.usb_enumerate) {
        std::cout << ",\"usb\":{\"attach_slot\":";
        if (options.usb_attach_slot)
            std::cout << *options.usb_attach_slot;
        else
            std::cout << "null";
        std::cout << ",\"enumerated\":" << result.usb.enumerated << ",\"device_descriptor\":\""
                  << hex_bytes(result.usb.device) << "\",\"configuration_descriptor\":\""
                  << hex_bytes(result.usb.configuration) << "\",\"hid_report_descriptors\":[";
        for (size_t i = 0; i < result.usb.hid_reports.size(); ++i) {
            if (i)
                std::cout << ',';
            std::cout << '"' << hex_bytes(result.usb.hid_reports[i]) << '"';
        }
        std::cout << ']';
        if (options.usb_suspend_resume)
            std::cout << ",\"suspend_resume_verified\":" << result.usb.resumed;
        std::cout << '}';
    }
    std::cout << ",\"error\":";
    json_string(std::cout, result.error);
    std::cout << "}\n";
}

using Frame = std::array<uint8_t, ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT>;
void write_frame(const std::filesystem::path& path, const Frame& pixels) {
    if (std::filesystem::exists(path))
        throw std::runtime_error("Frame output already exists");
    std::ofstream out(path, std::ios::binary);
    out << "P5\n" << ASPEM_LCD_WIDTH << ' ' << ASPEM_LCD_HEIGHT << "\n255\n";
    if (!out.write(reinterpret_cast<const char*>(pixels.data()),
                   static_cast<std::streamsize>(pixels.size())))
        throw std::runtime_error("Cannot export LCD");
}

Result execute(const Options& options) {
    Result result;
    result.slots_requested = options.steps;
    aspem::Machine machine(nullptr, &aspem_machine_destroy);
    try {
        auto bytes = aspem::read_image(
            options.image, options.kind == aspem::ImageKind::Nand ? max_nand : 16ULL * 1024 * 1024);
        auto nand = options.nand.empty() ? std::vector<uint8_t>{}
                                         : aspem::read_image(options.nand, max_nand);
        const bool physical_ecc4 = options.nand_format == "stmp3770-ecc4";
        if (physical_ecc4 &&
            (options.kind == aspem::ImageKind::Nand ? bytes : nand).size() != size_t{65536} * 2112)
            throw std::invalid_argument("Raw STMP3770 NAND must contain exactly 65536 pages");
        AspemMachineConfig config{};
        config.nand_profile = options.profile.c_str();
        config.chip_id = options.chip_id;
        if (options.kind == aspem::ImageKind::Nand) {
            config.nand_image = bytes.data();
            config.nand_size = bytes.size();
        } else if (!nand.empty()) {
            config.nand_image = nand.data();
            config.nand_size = nand.size();
        }
        machine.reset(physical_ecc4 ? aspem_machine_create_ecc4(&config)
                                    : aspem_machine_create(&config));
        if (!machine)
            throw std::runtime_error("Cannot create virtual calculator");
        std::vector<uint8_t> rom;
        if (!options.ocrom.empty()) {
            rom = aspem::read_image(options.ocrom, 65536);
            if (rom.size() != 65536)
                throw std::runtime_error("OCROM must contain exactly 65536 bytes");
            if (std::all_of(rom.begin(), rom.end(), [](uint8_t b) { return b == 0; }) ||
                std::all_of(rom.begin(), rom.end(), [](uint8_t b) { return b == 0xff; }))
                throw std::runtime_error("OCROM input is blank");
            if (!aspem_machine_attach_ocrom(machine.get(), rom.data(), rom.size()))
                throw std::runtime_error("Cannot attach OCROM");
        }
        if (options.usb_enumerate && !options.usb_attach_slot &&
            !aspem_machine_set_usb_connected(machine.get(), true))
            throw std::runtime_error("Cannot attach virtual USB host");
        const auto load = [&](AspemMachine* target, AspemBootInfo* boot) {
            switch (options.kind) {
            case aspem::ImageKind::Sram:
                return aspem_machine_load_sram(target, bytes.data(), bytes.size(), options.entry);
            case aspem::ImageKind::Rom:
                return aspem_machine_load_rom(target, bytes.data(), bytes.size());
            case aspem::ImageKind::Sb:
                return aspem_machine_load_sb(target, bytes.data(), bytes.size(), boot);
            case aspem::ImageKind::Nand:
                return aspem_machine_boot_nand(target, boot);
            }
            return false;
        };
        result.loaded = load(machine.get(), &result.boot);
        aspem_machine_boot_progress(machine.get(), &result.progress);
        auto verify_ocrom = [&] {
            aspem_machine_ocrom_status(machine.get(), &result.ocrom);
            if (result.ocrom.unbacked_reads)
                throw std::runtime_error("Execution accessed unbacked OCROM; supply --ocrom");
        };
        verify_ocrom();
        if (options.session && result.loaded) {
            // Cold restart uses the current virtual NAND, never the input file.
            // Construct the replacement before disposing of the old machine.
            auto restart = [&] {
                std::vector<uint8_t> storage(aspem_machine_nand_size(machine.get()));
                if (!aspem_machine_copy_nand(machine.get(), storage.data(), storage.size()))
                    throw std::runtime_error("Cannot retain virtual NAND");
                auto fresh_config = config;
                fresh_config.nand_image = storage.data();
                fresh_config.nand_size = storage.size();
                aspem::Machine fresh(physical_ecc4 ? aspem_machine_create_ecc4(&fresh_config)
                                                   : aspem_machine_create(&fresh_config),
                                     &aspem_machine_destroy);
                if (!fresh ||
                    (!rom.empty() &&
                     !aspem_machine_attach_ocrom(fresh.get(), rom.data(), rom.size())) ||
                    !load(fresh.get(), nullptr))
                    throw std::runtime_error("Cold restart failed; previous machine retained");
                AspemOcromStatus status{};
                aspem_machine_ocrom_status(fresh.get(), &status);
                if (status.unbacked_reads)
                    throw std::runtime_error("Cold restart requires matching OCROM");
                machine = std::move(fresh);
            };
            aspem::AgentSession session(machine, options.kind, options.profile, options.nand_format,
                                        options.chip_id, restart);
            session.serve(std::cin, std::cout);
            result.completed = true;
            return result;
        }
        if (!result.loaded)
            result.error =
                result.progress.message[0] ? result.progress.message : "Image load failed";
        else {
            auto run_until = [&](uint64_t target) {
                while (result.slots_completed < target) {
                    // With no ROM attached, bound the work after the first
                    // unavailable ROM read rather than running an abort loop.
                    const uint64_t limit = result.ocrom.backed ? max_batch : 1000000;
                    const auto batch = std::min(limit, target - result.slots_completed);
                    const auto before = aspem_machine_slots(machine.get());
                    const bool ok = aspem_machine_run(machine.get(), batch);
                    result.slots_completed += aspem_machine_slots(machine.get()) - before;
                    verify_ocrom();
                    if (!ok) {
                        result.error = "Execution stopped before budget completed";
                        return false;
                    }
                }
                return true;
            };
            std::array<bool, 81> pressed{};
            for (const auto& event : options.events) {
                if (!run_until(event.slot))
                    break;
                bool ok = false;
                switch (event.kind) {
                case InputKind::KeyPress:
                case InputKind::KeyRelease: {
                    const bool down = event.kind == InputKind::KeyPress;
                    ok = aspem_machine_key(machine.get(), event.value, down);
                    if (ok) {
                        pressed[event.value] = down;
                        if (!down)
                            result.keys_completed++;
                    }
                    break;
                }
                case InputKind::Usb:
                    ok = aspem_machine_set_usb_connected(machine.get(), event.value != 0);
                    break;
                case InputKind::BatteryAdc:
                    ok = aspem_machine_set_battery_adc(machine.get(), event.value);
                    break;
                }
                if (!ok) {
                    result.error = "External input event failed";
                    break;
                }
                result.input_events_completed++;
            }
            // A diagnostic stop may interrupt a chord. Release every held key
            // without counting it as a successfully completed scheduled tap.
            for (unsigned code = 0; code < pressed.size(); code++)
                if (pressed[code])
                    aspem_machine_key(machine.get(), code, false);
            if (result.error.empty() && options.usb_attach_slot) {
                if (run_until(*options.usb_attach_slot) &&
                    !aspem_machine_set_usb_connected(machine.get(), true))
                    result.error = "Cannot attach virtual USB host";
            }
            if (result.error.empty() && options.usb_enumerate) {
                // Enumeration is a bounded probe. Stop at the configured device
                // (or verified resume); STEPS remains an overall maximum.
                auto usb_run = [&](uint64_t slots) {
                    const auto remaining = options.steps - result.slots_completed;
                    const auto used = std::min(slots, remaining);
                    return run_until(result.slots_completed + used) && used == slots;
                };
                aspem::UsbProbe probe(machine.get(), usb_run);
                probe.enumerate(result.usb);
                if (options.usb_suspend_resume)
                    probe.suspend_resume(result.usb);
                result.completed = true;
            } else if (result.error.empty()) {
                run_until(options.steps);
                result.completed = result.slots_completed == options.steps && result.error.empty();
            }
        }
        Frame frame{};
        if (aspem_machine_frame(machine.get(), frame.data(), frame.size())) {
            std::array<bool, 256> seen{};
            for (uint8_t pixel : frame)
                if (!seen[pixel]) {
                    seen[pixel] = true;
                    result.frame_levels++;
                }
            if (!options.frame.empty())
                write_frame(options.frame, frame);
        }
        if (!options.export_nand.empty())
            aspem::export_nand(machine.get(), options.export_nand);
    } catch (const std::exception& error) {
        result.completed = false;
        result.error = error.what();
    }
    if (machine) {
        aspem_machine_state(machine.get(), &result.state);
        aspem_machine_boot_progress(machine.get(), &result.progress);
        result.time_ns = aspem_machine_time(machine.get());
        aspem_machine_activity(machine.get(), &result.activity);
        aspem_machine_ocrom_status(machine.get(), &result.ocrom);
        result.powered_off = aspem_machine_powered_off(machine.get());
        for (unsigned i = 0; i < result.serial_bytes.size(); i++)
            result.serial_bytes[i] =
                aspem_machine_serial(machine.get(), i, nullptr, 0, &result.serial_dropped[i]);
    }
    return result;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        usage(std::cout);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::cout << "Aspem native CLI 0.1.0\n";
        return 0;
    }
    try {
        const Options options = parse(argc, argv);
        const Result result = execute(options);
        if (options.session) {
            if (!result.completed) {
                std::cout << "{\"ok\":false,\"error\":{\"code\":\"boot_failed\",\"message\":";
                json_string(std::cout, result.error);
                std::cout << "}}" << std::endl;
            }
        } else {
            report(options, result);
        }
        return result.completed ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        usage(std::cerr);
        return 2;
    }
}
