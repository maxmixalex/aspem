// SPDX-License-Identifier: GPL-2.0-or-later
#include "session.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>

namespace {
constexpr uint64_t max_steps = 1000000000;
constexpr uint64_t max_batch = 100000000;
constexpr size_t max_nand = 256ULL * 1024 * 1024;

void usage(std::ostream& out) {
    out << "Aspem native CLI\n"
           "Usage: aspem-cli --sram|--rom|--sb|--nand IMAGE STEPS [FRAME.pgm] [OPTIONS]\n"
           "  --json                   Emit structured boot and CPU results\n"
           "  --nand-image FILE        Attach an independent NAND working copy\n"
           "  --nand-profile NAME      legacy, k9f1g08u0d-cs0, h27u1g8f2b-cs0\n"
           "  --chip-id NUMBER         Override the modeled DIGCTL chip identity\n"
           "  --entry NUMBER           SRAM entry address (bit 0 selects Thumb)\n"
           "  --frame FILE             Export LCD PGM (also on a diagnostic stop)\n"
           "  --export-nand FILE       Export virtual NAND to a new file\n"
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

struct Options {
    aspem::ImageKind kind{};
    std::filesystem::path image, nand, frame, export_nand;
    std::string profile = "legacy";
    uint64_t steps{};
    uint32_t chip_id{}, entry{};
    bool entry_given{}, json{};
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
        else if (flag == "--nand-image")
            options.nand = argument();
        else if (flag == "--nand-profile")
            options.profile = argument();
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
    if (options.entry_given && options.kind != aspem::ImageKind::Sram)
        throw std::invalid_argument("--entry requires --sram");
    if (!options.nand.empty() && options.kind == aspem::ImageKind::Nand)
        throw std::invalid_argument("--nand-image cannot accompany --nand");
    if (options.profile != "legacy" && options.profile != "k9f1g08u0d-cs0" &&
        options.profile != "h27u1g8f2b-cs0")
        throw std::invalid_argument("Unknown NAND profile");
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
    bool loaded{}, completed{};
    uint64_t slots_requested{}, slots_completed{}, time_ns{};
    AspemBootInfo boot{};
    AspemBootProgress progress{};
    AspemArmState state{};
    unsigned frame_levels{};
    std::string error;
};

void report(const Options& options, const Result& result) {
    const auto& s = result.state;
    if (!options.json) {
        if (result.completed)
            std::cout << "Completed " << result.slots_completed << " execution slots; "
                      << s.instructions << " guest instructions (including boot)\n";
        else
            std::cerr << result.error << " (PC=0x" << std::hex << s.registers[15] << std::dec
                      << ", instructions=" << s.instructions << ", stop=" << s.stop.status << ")\n";
        return;
    }
    std::cout << std::boolalpha
              << "{\"schema\":\"aspem.cli.result.v1\",\"loaded\":" << result.loaded
              << ",\"completed\":" << result.completed
              << ",\"requested_slots\":" << result.slots_requested
              << ",\"completed_slots\":" << result.slots_completed
              << ",\"virtual_time_ns\":" << result.time_ns
              << ",\"boot\":{\"entry\":" << result.boot.entry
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
              << ",\"error\":";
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
        const auto bytes = aspem::read_image(
            options.image, options.kind == aspem::ImageKind::Nand ? max_nand : 16ULL * 1024 * 1024);
        auto nand = options.nand.empty() ? std::vector<uint8_t>{}
                                         : aspem::read_image(options.nand, max_nand);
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
        machine.reset(aspem_machine_create(&config));
        if (!machine)
            throw std::runtime_error("Cannot create virtual calculator");
        switch (options.kind) {
        case aspem::ImageKind::Sram:
            result.loaded =
                aspem_machine_load_sram(machine.get(), bytes.data(), bytes.size(), options.entry);
            break;
        case aspem::ImageKind::Rom:
            result.loaded = aspem_machine_load_rom(machine.get(), bytes.data(), bytes.size());
            break;
        case aspem::ImageKind::Sb:
            result.loaded =
                aspem_machine_load_sb(machine.get(), bytes.data(), bytes.size(), &result.boot);
            break;
        case aspem::ImageKind::Nand:
            result.loaded = aspem_machine_boot_nand(machine.get(), &result.boot);
            break;
        }
        aspem_machine_boot_progress(machine.get(), &result.progress);
        if (!result.loaded)
            result.error =
                result.progress.message[0] ? result.progress.message : "Image load failed";
        else {
            while (result.slots_completed < options.steps) {
                uint64_t batch = std::min(max_batch, options.steps - result.slots_completed);
                const auto before = aspem_machine_slots(machine.get());
                if (!aspem_machine_run(machine.get(), batch)) {
                    result.slots_completed += aspem_machine_slots(machine.get()) - before;
                    result.error = "Execution stopped before budget completed";
                    break;
                }
                result.slots_completed += batch;
            }
            result.completed = result.slots_completed == options.steps && result.error.empty();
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
        report(options, result);
        return result.completed ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        usage(std::cerr);
        return 2;
    }
}
