// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "session.hpp"
#include "usb_probe.hpp"
#include <functional>
#include <initializer_list>
#include <set>
#include <span>

namespace aspem {
// Normal-mode HP HID objects. Keep binary payloads and original UTF-16LE
// names; object identity is never interpreted as a host path.
struct StockObject {
    uint8_t kind{}, index{};
    std::vector<uint8_t> name, payload;
    std::string key() const {
        constexpr std::string_view digits = "0123456789abcdef";
        std::string result;
        result.reserve(4 + name.size() * 2);
        const auto append = [&](uint8_t byte) {
            result += digits[byte >> 4];
            result += digits[byte & 15];
        };
        append(kind);
        append(index);
        for (auto byte : name)
            append(byte);
        return result;
    }
};

inline constexpr size_t max_stock_object = 1024 * 1024;
inline constexpr size_t max_stock_objects = 512;
inline constexpr size_t max_stock_reply = 2 * 1024 * 1024;

inline uint32_t stock_length(std::span<const uint8_t> message) {
    if (message.size() < 6)
        throw std::runtime_error("Incomplete stock object header");
    return (uint32_t(message[2]) << 24) | (uint32_t(message[3]) << 16) |
           (uint32_t(message[4]) << 8) | message[5];
}

inline StockObject parse_stock_object(std::span<const uint8_t> message) {
    if (message.size() < 10 || message.size() > max_stock_object || message[0] != 0xf7 ||
        message[1] != 1 || stock_length(message) != message.size() - 6)
        throw std::runtime_error("Invalid stock object extent");
    const size_t name_bytes = message[7];
    if (name_bytes % 2 || name_bytes > message.size() - 10)
        throw std::runtime_error("Invalid stock object name extent");
    const auto name = message.subspan(10, name_bytes);
    const auto payload = message.subspan(10 + name_bytes);
    return {message[6], message[8], {name.begin(), name.end()}, {payload.begin(), payload.end()}};
}

// Framing only, independent of guest execution. Never trust lengths in HID
// reports, including lengths in reports with otherwise valid checksums/headers.
class StockReply {
  public:
    explicit StockReply(uint8_t opcode, bool directory = false)
        : opcode_(opcode), directory_(directory) {}
    bool add(std::span<const uint8_t> report) {
        if (done_ || report.size() != 64 || report[0] != 1 || ++reports_ > 40000)
            throw std::runtime_error("Invalid stock HID response");
        const auto data = report.subspan(2);
        if (report[1] == 0xff && data[0] == 0) {
            if (!pending_.empty() || (directory_ && !ended_))
                throw std::runtime_error("Incomplete stock HID response");
            done_ = true;
            return true;
        }
        if (pending_.empty()) {
            if (report[1] == 0xff && data[0] == 0xff)
                return false;
            if (directory_ && report[1] == 0xff && data[0] == 0xf9 &&
                std::all_of(data.begin() + 1, data.begin() + 10,
                            [](uint8_t byte) { return byte == 0; })) {
                if (ended_)
                    throw std::runtime_error("Duplicate stock directory end");
                ended_ = true;
                return false;
            }
            if (ended_ || data[0] != opcode_ || data[1] != 1 ||
                (report[1] != 0xff && !(opcode_ == 0xfa && report[1] == 1)))
                throw std::runtime_error("Unexpected stock reply header");
            const auto length = stock_length(data);
            if (length > max_stock_object - 6 || messages_.size() >= max_stock_objects ||
                length + 6 > max_stock_reply - total_)
                throw std::runtime_error("Stock reply exceeds limits");
            needed_ = size_t(length) + 6;
            pending_.reserve(needed_);
            next_ = 1;
        } else {
            if (report[1] != next_)
                throw std::runtime_error("Invalid stock reply continuation");
            next_ = uint8_t(1 + next_ % 254);
        }
        const auto take = std::min(data.size(), needed_ - pending_.size());
        pending_.insert(pending_.end(), data.begin(), data.begin() + static_cast<ptrdiff_t>(take));
        if (pending_.size() == needed_) {
            total_ += needed_;
            messages_.push_back(std::move(pending_));
            pending_.clear();
        }
        return false;
    }
    std::vector<std::vector<uint8_t>> finish() {
        if (!done_)
            throw std::runtime_error("Missing stock completion report");
        return std::move(messages_);
    }

  private:
    uint8_t opcode_, next_{};
    bool directory_{}, ended_{}, done_{};
    size_t reports_{}, needed_{}, total_{};
    std::vector<uint8_t> pending_;
    std::vector<std::vector<uint8_t>> messages_;
};

inline constexpr size_t max_program_import = 16384;

inline StockObject new_stock_program(std::string_view name, std::span<const uint8_t> source) {
    const auto upper = [](char ch) { return ch >= 'A' && ch <= 'Z'; };
    if (name.empty() || name.size() > 8 || !upper(name.front()) ||
        !std::all_of(name.begin(), name.end(),
                     [&](char ch) { return upper(ch) || (ch >= '0' && ch <= '9'); }))
        throw std::invalid_argument(
            "Program name must be 1-8 uppercase letters/digits, starting with a letter");
    if (source.empty() || source.size() > max_program_import || source.size() % 2)
        throw std::invalid_argument("Program source must contain 2-16384 UTF-16LE bytes");
    bool high = false;
    for (size_t i = 0; i < source.size(); i += 2) {
        const unsigned unit = source[i] | (unsigned(source[i + 1]) << 8);
        const bool low = unit >= 0xdc00 && unit <= 0xdfff;
        if (high != low || !unit || (i == 0 && unit == 0xfeff))
            throw std::invalid_argument("Program source must be valid UTF-16LE without BOM or NUL");
        high = unit >= 0xd800 && unit <= 0xdbff;
    }
    if (high)
        throw std::invalid_argument("Incomplete UTF-16 surrogate pair");
    StockObject result{6, 0, {}, {source.begin(), source.end()}};
    result.name.reserve(name.size() * 2);
    for (char ch : name) {
        result.name.push_back(static_cast<uint8_t>(ch));
        result.name.push_back(0);
    }
    return result;
}

// All transactions operate on an independent machine fork. No physical USB,
// guest-side filesystem patching, or source-image writes are involved.
class StockStorage {
  public:
    static constexpr uint64_t budget = 500000000; // ten functional guest seconds
    explicit StockStorage(AspemMachine* source)
        : machine_(aspem_machine_fork(source), &aspem_machine_destroy),
          runner_([this](uint64_t amount) { return advance(amount); }),
          probe_(machine_.get(), runner_) {
        if (!machine_)
            throw std::runtime_error("Cannot fork machine for stock storage");
        if (!aspem_machine_set_usb_connected(machine_.get(), true))
            throw std::runtime_error("Cannot attach virtual storage host");
        UsbProbeResult result;
        probe_.enumerate(result);
        const auto& dev = result.device;
        if (dev.size() != 18 || dev[2] != 0x10 || dev[3] != 1 || dev[7] != 64 || dev[8] != 0xf0 ||
            dev[9] != 3 || dev[10] != 7 || dev[11] != 0xd5)
            throw std::runtime_error("Expected HP 39gII normal-OS USB 1.10 device");
        const auto& config = result.configuration;
        bool hid = false, endpoint = false;
        for (size_t i = 0; i < config.size(); i += config[i]) {
            const auto len = config[i];
            if (len < 2 || len > config.size() - i)
                throw std::runtime_error("Invalid stock USB configuration");
            if (config[i + 1] == 4) {
                hid = len >= 9 && config[i + 2] == 0 && config[i + 3] == 0 && config[i + 5] == 3;
            } else if (hid && config[i + 1] == 5 && len >= 7 && config[i + 2] == 0x82 &&
                       (config[i + 3] & 3) == 3 && config[i + 4] == 64 && !config[i + 5]) {
                endpoint = true;
            }
        }
        if (!endpoint || result.hid_reports.size() != 1)
            throw std::runtime_error("Unsupported stock HID interface");
        probe_.control_write(0x21, 0x0a, 0, 0);
        handshake({0xfe, 0xaa});
        handshake({0xff});
        const auto identity = request({0xfa}, 0xfa, false);
        if (identity.size() != 1 || identity[0].size() != 18)
            throw std::runtime_error("Unexpected HP identity response");
    }
    StockStorage(const StockStorage&) = delete;
    StockStorage& operator=(const StockStorage&) = delete;

    std::vector<StockObject> list() {
        const auto replies = request({0xf9}, 0xf7, true);
        std::vector<StockObject> objects;
        objects.reserve(replies.size());
        std::set<std::string> keys;
        for (const auto& reply : replies) {
            auto item = parse_stock_object(reply);
            if (!keys.insert(item.key()).second)
                throw std::runtime_error("Duplicate stock object identity");
            objects.push_back(std::move(item));
        }
        return objects;
    }
    std::vector<uint8_t> program(std::string_view key) {
        if (!key.starts_with("06"))
            throw std::invalid_argument("Expected a Program identity");
        return object(key);
    }
    std::vector<uint8_t> object(std::string_view key) {
        const auto objects = list();
        const auto it = std::find_if(objects.begin(), objects.end(),
                                     [&](const auto& item) { return item.key() == key; });
        if (it == objects.end())
            throw std::invalid_argument("Object identity is absent from stock directory");
        const auto len = it->name.size();
        std::vector<uint8_t> message{0xf8,         1,         0, 0, 0, uint8_t(4 + len), it->kind,
                                     uint8_t(len), it->index, 0};
        // The name length is one byte; the F8 body can be up to 258 bytes.
        message[4] = uint8_t((4 + len) >> 8);
        message.insert(message.end(), it->name.begin(), it->name.end());
        const auto replies = request(message, 0xf7, false);
        if (replies.size() != 1)
            throw std::runtime_error("Expected exactly one stock object");
        auto item = parse_stock_object(replies[0]);
        if (item.key() != key || (item.kind == 6 && item.payload.size() % 2))
            throw std::runtime_error("Mismatched or incomplete stock object");
        return std::move(item.payload);
    }

    // The caller commits the returned independent machine only after exact
    // stock readback and a successful cable disconnect.
    Machine import_new_program(const StockObject& item) {
        const auto before = list();
        const auto key = item.key();
        const auto folded = [](std::vector<uint8_t> name) {
            for (size_t i = 0; i < name.size(); i += 2)
                if (!name[i + 1] && name[i] >= 'a' && name[i] <= 'z')
                    name[i] = uint8_t(name[i] - 'a' + 'A');
            return name;
        };
        for (const auto& existing : before)
            if (existing.kind == 6 && folded(existing.name) == item.name)
                throw std::invalid_argument("Program already exists; no overwrite allowed");
        const auto length = 4 + item.name.size() + item.payload.size();
        std::vector<uint8_t> message{0xf7,
                                     1,
                                     uint8_t(length >> 24),
                                     uint8_t(length >> 16),
                                     uint8_t(length >> 8),
                                     uint8_t(length),
                                     6,
                                     uint8_t(item.name.size()),
                                     0,
                                     0x3c};
        message.insert(message.end(), item.name.begin(), item.name.end());
        message.insert(message.end(), item.payload.begin(), item.payload.end());
        if (!request(message, 0xf7, false).empty())
            throw std::runtime_error("Unexpected Program upload response");
        const auto after = list();
        std::set<std::string> expected, actual;
        for (const auto& old : before)
            expected.insert(old.key());
        expected.insert(key);
        for (const auto& current : after)
            actual.insert(current.key());
        if (expected != actual || program(key) != item.payload)
            throw std::runtime_error("Program upload did not verify; discarded virtual copy");
        if (!aspem_machine_set_usb_connected(machine_.get(), false) || !advance(5000000))
            throw std::runtime_error("Could not settle the detached stock session");
        return std::move(machine_);
    }

  private:
    Machine machine_;
    uint64_t used_{};
    std::function<bool(uint64_t)> runner_;
    UsbProbe<std::function<bool(uint64_t)>> probe_;
    bool advance(uint64_t amount) {
        if (!amount || amount > budget - used_)
            return false;
        const auto before = aspem_machine_slots(machine_.get());
        if (!aspem_machine_run(machine_.get(), amount) ||
            aspem_machine_slots(machine_.get()) - before != amount)
            return false;
        AspemOcromStatus status{};
        aspem_machine_ocrom_status(machine_.get(), &status);
        used_ += amount;
        return !status.unbacked_reads;
    }
    std::array<uint8_t, 64> receive() {
        std::array<uint8_t, 64> report{};
        for (;;) {
            size_t actual = 0;
            const auto rc =
                aspem_machine_usb_in(machine_.get(), 1, 2, report.data(), report.size(), &actual);
            if (rc == ASPEM_USB_OK) {
                if (actual != report.size() || report[0] != 1)
                    throw std::runtime_error("Incomplete stock HID report");
                return report;
            }
            if (rc != ASPEM_USB_NAK || !advance(5000))
                throw std::runtime_error("Stock USB reply failed or execution budget exhausted");
        }
    }
    void send(std::span<const uint8_t> message) {
        if (message.empty() || message.size() > max_stock_object)
            throw std::invalid_argument("Invalid stock request size");
        uint8_t sequence = 0;
        while (!message.empty()) {
            std::array<uint8_t, 64> report{};
            report[0] = 1;
            report[1] = sequence;
            const auto size = std::min(message.size(), size_t(62));
            std::copy_n(message.begin(), size, report.begin() + 2);
            probe_.control_write(0x21, 9, 0x0201, 0, report);
            message = message.subspan(size);
            if (!message.empty()) {
                const auto ack = receive();
                if (ack[1] != 0xff || ack[2] != 0xff)
                    throw std::runtime_error("Missing stock continuation acknowledgement");
            }
            sequence = uint8_t(1 + sequence % 254);
        }
    }
    void handshake(std::initializer_list<uint8_t> message) {
        send(std::span<const uint8_t>(message.begin(), message.size()));
        for (unsigned i = 0; i < 8; ++i) {
            const auto report = receive();
            if (report[1] != 0xff)
                break;
            if (report[2] == 0)
                return;
            if (report[2] != 0xff && report[2] != 0x58)
                break;
        }
        throw std::runtime_error("Invalid stock handshake");
    }
    std::vector<std::vector<uint8_t>> request(std::span<const uint8_t> message, uint8_t opcode,
                                              bool directory) {
        send(std::span<const uint8_t>(message.begin(), message.size()));
        StockReply reply(opcode, directory);
        while (!reply.add(receive())) {
        }
        return reply.finish();
    }
    std::vector<std::vector<uint8_t>> request(std::initializer_list<uint8_t> message,
                                              uint8_t opcode, bool directory) {
        return request(std::span<const uint8_t>(message.begin(), message.size()), opcode,
                       directory);
    }
};
} // namespace aspem
