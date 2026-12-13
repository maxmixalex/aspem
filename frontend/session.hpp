// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <aspem/machine.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace aspem {
enum class ImageKind : std::uint8_t { Sram, Rom, Sb, Nand };
using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;

inline std::vector<uint8_t> read_image(const std::filesystem::path& path, size_t maximum) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("Cannot open input image");
    const auto size = input.tellg();
    if (size <= 0 || static_cast<uint64_t>(size) > maximum)
        throw std::runtime_error("Image has unsupported size");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("Cannot read input image");
    return bytes;
}

inline Machine open_machine(ImageKind kind, const std::filesystem::path& path) {
    const auto bytes =
        read_image(path, kind == ImageKind::Nand ? 256ULL * 1024 * 1024 : 16ULL * 1024 * 1024);
    AspemMachineConfig config{};
    config.nand_profile = "legacy";
    if (kind == ImageKind::Nand) {
        config.nand_image = bytes.data();
        config.nand_size = bytes.size();
    }
    Machine machine(aspem_machine_create(&config), &aspem_machine_destroy);
    if (!machine)
        throw std::runtime_error("Cannot create virtual calculator");
    bool loaded = false;
    AspemBootInfo info{};
    switch (kind) {
    case ImageKind::Sram:
        loaded = aspem_machine_load_sram(machine.get(), bytes.data(), bytes.size(), 0);
        break;
    case ImageKind::Rom:
        loaded = aspem_machine_load_rom(machine.get(), bytes.data(), bytes.size());
        break;
    case ImageKind::Sb:
        loaded = aspem_machine_load_sb(machine.get(), bytes.data(), bytes.size(), &info);
        break;
    case ImageKind::Nand:
        loaded = aspem_machine_boot_nand(machine.get(), &info);
        break;
    }
    if (!loaded)
        throw std::runtime_error("Image could not be loaded by this model");
    return machine;
}

inline void export_nand(AspemMachine* machine, const std::filesystem::path& path) {
    if (std::filesystem::exists(path))
        throw std::runtime_error("Output already exists");
    const auto size = aspem_machine_nand_size(machine);
    std::vector<uint8_t> bytes(size);
    if (!aspem_machine_copy_nand(machine, bytes.data(), bytes.size()))
        throw std::runtime_error("Cannot copy virtual NAND");
    std::ofstream output(path, std::ios::binary);
    if (!output || !output.write(reinterpret_cast<const char*>(bytes.data()),
                                 static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Cannot export NAND");
}
} // namespace aspem
