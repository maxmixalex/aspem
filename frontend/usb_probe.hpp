// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <aspem/machine.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace aspem {
struct UsbProbeResult {
    bool enumerated{}, resumed{};
    std::vector<uint8_t> device, configuration;
    std::vector<std::vector<uint8_t>> hid_reports;
};

// A host-side standard control-transfer sequence. All bytes come from guest
// DMA transactions; the host does not populate or patch guest descriptors.
// The caller owns the execution-slot budget and advances guest execution.
template <typename Run> class UsbProbe {
  public:
    UsbProbe(AspemMachine* machine, Run& run) : machine_(machine), run_(run) {}

    void enumerate(UsbProbeResult& result) {
        retry([&] { return aspem_machine_usb_reset(machine_, true, true); }, "bus reset");
        step(750000); // 15 ms reset at 20 ns per functional slot.
        retry([&] { return aspem_machine_usb_reset(machine_, false, true); }, "reset release");
        step(500000); // 10 ms recovery.
        result.device = get_descriptor(0x100, 0, 18);
        if (result.device.size() != 18 || result.device[0] != 18 || result.device[1] != 1)
            throw std::runtime_error("Invalid USB device descriptor");
        max_packet_ = result.device[7];
        if (max_packet_ != 8 && max_packet_ != 16 && max_packet_ != 32 && max_packet_ != 64)
            throw std::runtime_error("Invalid EP0 maximum packet size");
        control_out(5, 1);
        address_ = 1;
        step(250000); // address recovery.
        const auto header = get_descriptor(0x200, 0, 9);
        if (header.size() != 9 || header[0] != 9 || header[1] != 2)
            throw std::runtime_error("Invalid USB configuration header");
        const unsigned length = word(header, 2);
        if (length < 9 || length > 4096 || !header[5])
            throw std::runtime_error("Unsupported USB configuration size or value");
        result.configuration = get_descriptor(0x200, 0, length);
        if (result.configuration.size() != length ||
            !std::equal(header.begin(), header.end(), result.configuration.begin()))
            throw std::runtime_error("Incomplete or inconsistent USB configuration");
        control_out(9, header[5]);
        const auto configured = control_in(0x80, 8, 0, 0, 1);
        if (configured.size() != 1 || configured[0] != header[5])
            throw std::runtime_error("USB device did not confirm configuration");
        read_hid_reports(result);
        result.enumerated = true;
    }

    // Submit one host-to-device control request (at most one EP0 packet).
    // The guest may reuse the receive buffer after posting its status stage.
    // Do not advance by milliseconds between SETUP, data and status: service
    // a primed descriptor immediately, and advance only on NAK.
    void control_write(uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                       std::span<const uint8_t> data = {}) {
        if ((type & 0x80) || data.size() > max_packet_)
            throw std::invalid_argument("Unsupported single-packet USB control write");
        constexpr uint64_t poll_slots = 100; // 2 us of functional guest time.
        submit_setup(type, request, value, index, static_cast<unsigned>(data.size()), poll_slots);
        size_t actual = 0;
        if (!data.empty()) {
            retry(
                [&] {
                    return aspem_machine_usb_out(machine_, address_, 0, data.data(), data.size(),
                                                 &actual);
                },
                "control data OUT", poll_slots);
            if (actual != data.size())
                throw std::runtime_error("Incomplete USB control write");
        }
        retry([&] { return aspem_machine_usb_in(machine_, address_, 0, nullptr, 0, &actual); },
              "control status IN", poll_slots);
        if (actual != 0)
            throw std::runtime_error("Nonempty USB control status");
    }

    void suspend_resume(UsbProbeResult& result) {
        if (!result.enumerated)
            throw std::runtime_error("USB suspend probe requires enumeration");
        retry([&] { return aspem_machine_usb_idle(machine_, true); }, "suspend");
        step(1150000); // 23 ms with no SOF, including suspend detection.
        retry([&] { return aspem_machine_usb_idle(machine_, false); }, "resume");
        step(1250000); // 20 ms resume and 5 ms recovery.
        const auto configured = control_in(0x80, 8, 0, 0, 1);
        if (configured.size() != 1 || configured[0] != result.configuration[5])
            throw std::runtime_error("USB configuration changed after resume");
        UsbProbeResult after;
        after.configuration = result.configuration;
        read_hid_reports(after);
        if (after.hid_reports != result.hid_reports)
            throw std::runtime_error("HID report descriptors changed after resume");
        result.resumed = true;
    }

  private:
    AspemMachine* machine_;
    Run& run_;
    unsigned address_{};
    unsigned max_packet_{64};
    static unsigned word(const std::vector<uint8_t>& b, size_t offset) {
        return b.at(offset) | (static_cast<unsigned>(b.at(offset + 1)) << 8);
    }
    void step(uint64_t slots) {
        if (!run_(slots))
            throw std::runtime_error("USB probe execution budget exhausted or guest stopped");
    }
    template <typename Action>
    void retry(Action action, const char* stage, uint64_t poll_slots = 250000) {
        for (;;) {
            const auto rc = action();
            if (rc == ASPEM_USB_OK)
                return;
            if (rc != ASPEM_USB_NAK)
                throw std::runtime_error(std::string("USB ") + stage +
                                         " failed: " + std::to_string(static_cast<int>(rc)));
            step(poll_slots); // NAK polling is bounded by the caller.
        }
    }
    void submit_setup(uint8_t type, uint8_t request, unsigned value, unsigned index,
                      unsigned length, uint64_t poll_slots) {
        const std::array<uint8_t, 8> packet{type,
                                            request,
                                            static_cast<uint8_t>(value),
                                            static_cast<uint8_t>(value >> 8),
                                            static_cast<uint8_t>(index),
                                            static_cast<uint8_t>(index >> 8),
                                            static_cast<uint8_t>(length),
                                            static_cast<uint8_t>(length >> 8)};
        retry([&] { return aspem_machine_usb_setup(machine_, address_, packet.data()); }, "SETUP",
              poll_slots);
    }
    void setup(uint8_t type, uint8_t request, unsigned value, unsigned index, unsigned length) {
        submit_setup(type, request, value, index, length, 250000);
        step(250000);
    }
    std::vector<uint8_t> control_in(uint8_t type, uint8_t request, unsigned value, unsigned index,
                                    unsigned length) {
        setup(type, request, value, index, length);
        std::vector<uint8_t> data;
        std::array<uint8_t, 4096> buffer{};
        while (data.size() < length) {
            size_t actual = 0;
            retry(
                [&] {
                    return aspem_machine_usb_in(machine_, address_, 0, buffer.data(),
                                                length - data.size(), &actual);
                },
                "IN");
            if (actual > length - data.size())
                throw std::runtime_error("USB device exceeded control request length");
            data.insert(data.end(), buffer.begin(),
                        buffer.begin() + static_cast<std::ptrdiff_t>(actual));
            step(250000);
            if (actual == 0 || actual % max_packet_ != 0)
                break;
        }
        size_t actual = 0;
        retry([&] { return aspem_machine_usb_out(machine_, address_, 0, nullptr, 0, &actual); },
              "status OUT");
        step(250000);
        return data;
    }
    void control_out(uint8_t request, unsigned value) {
        setup(0, request, value, 0, 0);
        size_t actual = 0;
        retry([&] { return aspem_machine_usb_in(machine_, address_, 0, nullptr, 0, &actual); },
              "status IN");
        step(250000);
    }
    std::vector<uint8_t> get_descriptor(unsigned value, unsigned index, unsigned length,
                                        uint8_t recipient = 0x80) {
        return control_in(recipient, 6, value, index, length);
    }
    void read_hid_reports(UsbProbeResult& result) {
        const auto& config = result.configuration;
        unsigned interface = 0;
        bool hid = false;
        for (size_t offset = 0; offset < config.size();) {
            const size_t size = config[offset];
            if (size < 2 || size > config.size() - offset)
                throw std::runtime_error("Malformed USB configuration descriptor");
            const unsigned type = config[offset + 1];
            if (type == 4) {
                if (size < 9)
                    throw std::runtime_error("Invalid USB interface descriptor");
                interface = config[offset + 2];
                hid = config[offset + 3] == 0 && config[offset + 5] == 3;
            } else if (type == 0x21 && hid) {
                if (size < 6 || size < 6U + 3U * config[offset + 5])
                    throw std::runtime_error("Invalid HID class descriptor");
                for (unsigned i = 0; i < config[offset + 5]; ++i) {
                    const auto pos = offset + 6 + 3 * i;
                    if (config[pos] != 0x22)
                        continue;
                    const auto length = word(config, pos + 1);
                    if (!length || length > 4096)
                        throw std::runtime_error("Unsupported HID report descriptor length");
                    auto report = get_descriptor(0x2200, interface, length, 0x81);
                    if (report.size() != length)
                        throw std::runtime_error("Incomplete HID report descriptor");
                    result.hid_reports.push_back(std::move(report));
                }
            }
            offset += size;
        }
    }
};
} // namespace aspem
