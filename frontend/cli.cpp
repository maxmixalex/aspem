// SPDX-License-Identifier: GPL-2.0-or-later
#include "session.hpp"

#include <array>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    try {
        if (argc < 4 || argc > 5) {
            std::cerr << "Usage: aspem-cli --sram|--rom|--sb|--nand IMAGE STEPS [FRAME.pgm]\n";
            return 2;
        }
        const std::string_view mode(argv[1]);
        aspem::ImageKind kind;
        if (mode == "--sram")
            kind = aspem::ImageKind::Sram;
        else if (mode == "--rom")
            kind = aspem::ImageKind::Rom;
        else if (mode == "--sb")
            kind = aspem::ImageKind::Sb;
        else if (mode == "--nand")
            kind = aspem::ImageKind::Nand;
        else
            throw std::runtime_error("Unknown image type");
        const std::string count(argv[3]);
        size_t parsed = 0;
        const auto steps = std::stoull(count, &parsed);
        if (parsed != count.size() || steps > 1000000000ULL)
            throw std::runtime_error("Invalid execution budget");
        auto machine = aspem::open_machine(kind, argv[2]);
        if (!aspem_machine_run(machine.get(), steps))
            throw std::runtime_error("Execution stopped before budget completed");
        if (argc == 5) {
            if (std::filesystem::exists(argv[4]))
                throw std::runtime_error("Output already exists");
            std::array<uint8_t, 256 * 128> pixels{};
            if (!aspem_machine_frame(machine.get(), pixels.data(), pixels.size()))
                throw std::runtime_error("Cannot read LCD");
            std::ofstream out(argv[4], std::ios::binary);
            out << "P5\n256 128\n255\n";
            if (!out.write(reinterpret_cast<const char*>(pixels.data()), pixels.size()))
                throw std::runtime_error("Cannot export LCD");
        }
        std::cout << "Completed " << steps << " execution steps\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
