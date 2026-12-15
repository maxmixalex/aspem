// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <aspem/machine.h>
#include <openssl/evp.h>
#include <array>
#include <string_view>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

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

// All frontends use the same image validation, NAND geometry and ROM backing.
struct LaunchOptions {
    ImageKind kind = ImageKind::Nand;
    std::filesystem::path image, nand, ocrom;
    std::string profile = "legacy", nand_format = "normalized";
    uint32_t chip_id{}, entry{};
};

class BootInputs {
  public:
    static constexpr size_t max_nand = 256ULL * 1024 * 1024;
    explicit BootInputs(LaunchOptions options) : options_(std::move(options)) {
        if (options_.profile != "legacy" && options_.profile != "k9f1g08u0d-cs0" &&
            options_.profile != "h27u1g8f2b-cs0")
            throw std::invalid_argument("Unknown NAND profile");
        if (options_.nand_format != "normalized" && options_.nand_format != "stmp3770-ecc4")
            throw std::invalid_argument("Unknown NAND image format");
        if (options_.kind == ImageKind::Rom && !options_.ocrom.empty())
            throw std::invalid_argument("OCROM cannot accompany direct ROM boot");
        if (options_.kind == ImageKind::Nand && !options_.nand.empty())
            throw std::invalid_argument("Independent NAND cannot accompany NAND boot");
        bytes_ = read_image(options_.image,
                            options_.kind == ImageKind::Nand ? max_nand : 16ULL * 1024 * 1024);
        if (!options_.nand.empty())
            nand_ = read_image(options_.nand, max_nand);
        if (physical_ecc4() && nand_input().size() != size_t{65536} * 2112)
            throw std::invalid_argument("Raw STMP3770 NAND must contain exactly 65536 pages");
        if (!options_.ocrom.empty()) {
            rom_ = read_image(options_.ocrom, 65536);
            if (rom_.size() != 65536)
                throw std::runtime_error("OCROM must contain exactly 65536 bytes");
            if (std::all_of(rom_.begin(), rom_.end(), [](uint8_t b) { return b == 0; }) ||
                std::all_of(rom_.begin(), rom_.end(), [](uint8_t b) { return b == 0xff; }))
                throw std::runtime_error("OCROM input is blank");
        }
        identity_ = build_identity();
    }
    const LaunchOptions& options() const {
        return options_;
    }
    const std::string& identity() const {
        return identity_;
    }
    Machine create() const {
        return create_with_nand(nand_input());
    }
    bool load(AspemMachine* target, AspemBootInfo* info = nullptr) const {
        switch (options_.kind) {
        case ImageKind::Sram:
            return aspem_machine_load_sram(target, bytes_.data(), bytes_.size(), options_.entry);
        case ImageKind::Rom:
            return aspem_machine_load_rom(target, bytes_.data(), bytes_.size());
        case ImageKind::Sb:
            return aspem_machine_load_sb(target, bytes_.data(), bytes_.size(), info);
        case ImageKind::Nand:
            return aspem_machine_boot_nand(target, info);
        }
        return false;
    }
    Machine open() const {
        auto machine = create();
        if (!load(machine.get())) {
            AspemBootProgress progress{};
            aspem_machine_boot_progress(machine.get(), &progress);
            throw std::runtime_error(progress.message[0] ? progress.message : "Image load failed");
        }
        verify_rom(machine.get());
        return machine;
    }
    // Construct a replacement using the current virtual NAND, never the input file.
    void restart(Machine& machine) const {
        std::vector<uint8_t> storage(aspem_machine_nand_size(machine.get()));
        if (!aspem_machine_copy_nand(machine.get(), storage.data(), storage.size()))
            throw std::runtime_error("Cannot retain virtual NAND");
        auto fresh = create_with_nand(storage);
        if (!load(fresh.get()))
            throw std::runtime_error("Cold restart failed; previous machine retained");
        verify_rom(fresh.get());
        machine = std::move(fresh);
    }

  private:
    LaunchOptions options_;
    std::vector<uint8_t> bytes_, nand_, rom_;
    std::string identity_;
    std::string build_identity() const {
        // Versioned, unambiguous content binding. No host path or mutable
        // guest state enters the digest; it is not an authentication token.
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),
                                                                    &EVP_MD_CTX_free);
        if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
            throw std::runtime_error("Cannot initialize launch identity");
        const auto update = [&](const void* data, size_t size) {
            if (size && EVP_DigestUpdate(ctx.get(), data, size) != 1)
                throw std::runtime_error("Cannot hash launch identity");
        };
        const auto scalar = [&](uint64_t value) {
            std::array<uint8_t, 8> encoded{};
            for (unsigned i = 0; i < encoded.size(); ++i)
                encoded[i] = static_cast<uint8_t>(value >> (8u * i));
            update(encoded.data(), encoded.size());
        };
        const auto field = [&](const auto& value) {
            scalar(value.size());
            update(value.data(), value.size());
        };
        field(std::string_view("aspem.launch.v1"));
        scalar(static_cast<uint8_t>(options_.kind));
        scalar(options_.chip_id ? options_.chip_id : 0x37b00000u);
        scalar(options_.entry);
        field(options_.profile);
        field(options_.nand_format);
        field(bytes_);
        field(nand_);
        field(rom_);
        std::array<uint8_t, EVP_MAX_MD_SIZE> digest{};
        unsigned length = 0;
        if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &length) != 1 || length != 32)
            throw std::runtime_error("Cannot finalize launch identity");
        constexpr std::string_view digits = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for (unsigned i = 0; i < length; ++i) {
            result += digits[digest[i] >> 4];
            result += digits[digest[i] & 15];
        }
        return result;
    }
    bool physical_ecc4() const {
        return options_.nand_format == "stmp3770-ecc4";
    }
    const std::vector<uint8_t>& nand_input() const {
        return options_.kind == ImageKind::Nand ? bytes_ : nand_;
    }
    Machine create_with_nand(const std::vector<uint8_t>& storage) const {
        AspemMachineConfig config{};
        config.nand_profile = options_.profile.c_str();
        config.chip_id = options_.chip_id;
        if (!storage.empty()) {
            config.nand_image = storage.data();
            config.nand_size = storage.size();
        }
        Machine result(physical_ecc4() ? aspem_machine_create_ecc4(&config)
                                       : aspem_machine_create(&config),
                       &aspem_machine_destroy);
        if (!result)
            throw std::runtime_error("Cannot create virtual calculator");
        if (!rom_.empty() && !aspem_machine_attach_ocrom(result.get(), rom_.data(), rom_.size()))
            throw std::runtime_error("Cannot attach OCROM");
        return result;
    }
    static void verify_rom(const AspemMachine* machine) {
        AspemOcromStatus status{};
        aspem_machine_ocrom_status(machine, &status);
        if (status.unbacked_reads)
            throw std::runtime_error("Execution accessed unbacked OCROM; supply matching OCROM");
    }
};

// Exclusive create, not a check-then-truncate. Existing directory entries
// (including dangling symbolic links) are never replaced by an export.
inline void write_new_file(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    if (path.empty() || path.native().find(std::filesystem::path::value_type{}) !=
                            std::filesystem::path::string_type::npos)
        throw std::invalid_argument("Invalid output path");
#ifdef _WIN32
    const int descriptor =
        _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
               _S_IREAD | _S_IWRITE);
    if (descriptor < 0)
        throw std::runtime_error("Cannot create new output file (destination must not exist)");
    auto* output = _fdopen(descriptor, "wb");
    if (!output)
        _close(descriptor);
#else
    const int descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (descriptor < 0)
        throw std::runtime_error("Cannot create new output file (destination must not exist)");
    auto* output = fdopen(descriptor, "wb");
    if (!output)
        ::close(descriptor);
#endif
    if (!output)
        throw std::runtime_error("Cannot create new output file (destination must not exist)");
    const bool written =
        bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), output) == bytes.size();
    const bool closed = std::fclose(output) == 0;
    if (!written || !closed)
        throw std::runtime_error("Output write failed; incomplete new file may remain");
}

// Bind the native machine image to the immutable launch inputs so a
// resumed session retains the correct cold-restart baseline. The file
// contains private guest RAM, ROM and NAND; never share it implicitly.
inline constexpr std::string_view state_magic = "ASPFILE1";
inline constexpr size_t state_header_size = 8 + 64;
inline constexpr size_t max_state_size = 768ULL * 1024 * 1024 + state_header_size;

inline void save_state(const AspemMachine* machine, const BootInputs& boot,
                       const std::filesystem::path& path) {
    const auto size = aspem_machine_snapshot_size(machine);
    if (!size || size > max_state_size - state_header_size)
        throw std::runtime_error("Cannot determine machine state size");
    std::vector<uint8_t> bytes(state_header_size + size);
    std::copy(state_magic.begin(), state_magic.end(), bytes.begin());
    std::copy(boot.identity().begin(), boot.identity().end(), bytes.begin() + 8);
    if (!aspem_machine_snapshot_save(machine, bytes.data() + state_header_size, size))
        throw std::runtime_error("Cannot encode machine state");
    write_new_file(path, bytes);
}
inline Machine restore_state(const BootInputs& boot, const std::filesystem::path& path) {
    const auto bytes = read_image(path, max_state_size);
    if (bytes.size() <= state_header_size ||
        !std::equal(state_magic.begin(), state_magic.end(), bytes.begin()))
        throw std::runtime_error("Invalid Aspem state file");
    if (!std::equal(boot.identity().begin(), boot.identity().end(), bytes.begin() + 8))
        throw std::runtime_error("State file does not match launch inputs");
    Machine restored(aspem_machine_snapshot_restore(bytes.data() + state_header_size,
                                                    bytes.size() - state_header_size),
                     &aspem_machine_destroy);
    if (!restored)
        throw std::runtime_error("State file is corrupt or incompatible with this model");
    return restored;
}

inline void export_nand(AspemMachine* machine, const std::filesystem::path& path) {
    const auto size = aspem_machine_nand_size(machine);
    std::vector<uint8_t> bytes(size);
    if (!aspem_machine_copy_nand(machine, bytes.data(), bytes.size()))
        throw std::runtime_error("Cannot copy virtual NAND");
    write_new_file(path, bytes);
}
} // namespace aspem
