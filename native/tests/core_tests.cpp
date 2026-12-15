// SPDX-License-Identifier: GPL-2.0-or-later
#include "aspem/machine.h"
#include "aspem/ecc4.h"
#include "../../frontend/usb_probe.hpp"
#include "../../frontend/stock_storage.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>
static void check(bool value, const char* msg) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}
static void test_stock_reply() {
    // A synthetic directory record and an ordinary large Program reply. No
    // owner data, firmware, or captured report is embedded in these fixtures.
    const auto feed = [](aspem::StockReply& reply, const std::vector<uint8_t>& message) {
        uint8_t sequence = 0xff;
        for (size_t offset = 0; offset < message.size(); offset += 62) {
            std::array<uint8_t, 64> report{};
            report[0] = 1;
            report[1] = sequence;
            std::copy_n(message.begin() + static_cast<ptrdiff_t>(offset),
                        std::min(size_t(62), message.size() - offset), report.begin() + 2);
            check(!reply.add(report), "object data is not completion");
            sequence = sequence == 0xff ? 1 : uint8_t(1 + sequence % 254);
        }
    };
    std::array<uint8_t, 64> done{1, 0xff, 0};
    std::array<uint8_t, 64> end{1, 0xff, 0xf9};
    const std::vector<uint8_t> entry{0xf7, 1, 0, 0, 0, 8, 6, 2, 0, 0, 'A', 0, 1, 0};
    aspem::StockReply directory(0xf7, true);
    feed(directory, entry);
    check(!directory.add(end) && directory.add(done), "directory completion markers");
    const auto objects = directory.finish();
    check(objects.size() == 1 && aspem::parse_stock_object(objects[0]).key() == "06004100",
          "exact directory identity");
    std::vector<uint8_t> program(16396, 0x41);
    std::copy_n(entry.begin(), 12, program.begin());
    const auto length = program.size() - 6;
    for (unsigned i = 0; i < 4; ++i)
        program[2 + i] = uint8_t(length >> (24 - 8 * i));
    aspem::StockReply response(0xf7);
    feed(response, program);
    check(response.add(done) && response.finish() == std::vector<std::vector<uint8_t>>{program},
          "large Program continuation sequence wraps without losing bytes");
    const auto rejects = [](auto operation) {
        try {
            operation();
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    check(rejects([&] {
              aspem::StockReply incomplete(0xf7, true);
              incomplete.add(done);
          }),
          "directory must have its own end marker");
    check(rejects([&] {
              aspem::StockReply incomplete(0xf7);
              std::array<uint8_t, 64> first{1, 0xff, 0xf7, 1, 0, 0, 0, 100};
              incomplete.add(first);
              incomplete.add(done);
          }),
          "incomplete object cannot finish");
    check(rejects([&] {
              aspem::StockReply bounded(0xf7);
              std::array<uint8_t, 64> first{1, 0xff, 0xf7, 1, 0x01, 0, 0, 0};
              bounded.add(first);
          }),
          "oversized object is rejected before allocating");
    const std::array<uint8_t, 2> valid{'A', 0};
    check(aspem::new_stock_program("TEST", valid).key() == "06005400450053005400",
          "validated Program name and source");
    bool invalid = false;
    try {
        const std::array<uint8_t, 2> bom{0xff, 0xfe};
        aspem::new_stock_program("TEST", bom);
    } catch (const std::invalid_argument&) {
        invalid = true;
    }
    check(invalid, "Program import refuses unexpected BOM");
}
static void enable_usb_source(AspemMachine* m) {
    check(aspem_machine_write(m, 0x80040004, 4, 0x50000), "enable USB PLL outputs");
    check(aspem_machine_write(m, 0x8007c038, 4, 0xc0000000), "enable UTMI clocks");
    check(aspem_machine_write(m, 0x8007c000, 4, 0), "power USB PHY data path");
    check(aspem_machine_advance(m, 10000), "wait for USB PLL lock");
}
static void test_usb_control_write_pacing() {
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> machine(
        aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(machine != nullptr, "USB control fixture machine");
    auto* m = machine.get();
    constexpr uint32_t usb = 0x80080000, qh = 0x10000, rx = 0x12000, tx = 0x12020, buffer = 0x14000;
    auto wr = [&](uint32_t address, uint32_t value) {
        check(aspem_machine_write(m, address, 4, value), "USB fixture write");
    };
    auto rd = [&](uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(m, address, 4, &value), "USB fixture read");
        return value;
    };
    enable_usb_source(m);
    check(aspem_machine_write(m, 0x8001c008, 4, 4), "enable USB controller clock");
    check(aspem_machine_set_usb_connected(m, true), "control fixture attach");
    wr(usb + 0x140, 2);
    wr(usb + 0x1a8, 2);
    wr(usb + 0x140, 1);
    wr(usb + 0x158, qh);
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_OK &&
              aspem_machine_usb_reset(m, false, false) == ASPEM_USB_OK,
          "control fixture reset");
    std::array<uint8_t, 64> report{};
    for (size_t i = 0; i < report.size(); ++i)
        report[i] = static_cast<uint8_t>(i + 1);
    unsigned phase = 0;
    uint64_t slots = 0;
    // A synthetic device posts OUT on SETUP and posts the IN status only
    // after observing data completion. The fixture's receive window is
    // deliberately shorter than a millisecond, unlike the old probe delay.
    auto run = [&](uint64_t amount) {
        slots += amount;
        check(amount <= 100 && slots <= 1000, "no arbitrary control-stage delay");
        if (phase == 0) {
            check(rd(usb + 0x1ac) == 1, "control SETUP arrived");
            check(rd(qh + 0x28) == 0x02010921 && rd(qh + 0x2c) == 0x00400000,
                  "control SETUP fields");
            wr(usb + 0x1ac, 1);
            wr(qh + 8, rx);
            wr(rx, 1);
            wr(rx + 4, 0x00408080);
            wr(rx + 8, buffer);
            wr(usb + 0x1b0, 1);
            ++phase;
        } else if (phase == 1) {
            check(rd(rx + 4) == 0x8000, "OUT completed before next guest step");
            for (size_t i = 0; i < report.size(); i += 4) {
                uint32_t expected = 0;
                for (unsigned j = 0; j < 4; ++j)
                    expected |= static_cast<uint32_t>(report[i + j]) << (8 * j);
                check(rd(buffer + static_cast<uint32_t>(i)) == expected, "exact report DMA");
            }
            wr(qh + 64 + 8, tx);
            wr(tx, 1);
            wr(tx + 4, 0x8080);
            wr(usb + 0x1b0, 1U << 16);
            ++phase;
        }
        return true;
    };
    aspem::UsbProbe probe(m, run);
    probe.control_write(0x21, 9, 0x0201, 0, report);
    check(phase == 2 && slots == 200 && rd(tx + 4) == 0x8000,
          "control write completes data and status without coarse waiting");
    auto exhausted = [](uint64_t) { return false; };
    aspem::UsbProbe stalled(m, exhausted);
    try {
        stalled.control_write(0x21, 9, 0x0201, 0, report);
        check(false, "control write must respect guest execution budget");
    } catch (const std::runtime_error&) {
    }
}
static void test_timer_phase_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "timer phase fixture creation");
    constexpr uint32_t timer = 0x80068000;
    const auto write = [](AspemMachine* m, uint32_t off, uint32_t value) {
        check(aspem_machine_write(m, timer + off, 4, value), "timer phase register write");
    };
    const auto read = [](AspemMachine* m, uint32_t off) {
        uint32_t value = 0;
        check(aspem_machine_read(m, timer + off, 4, &value), "timer phase register read");
        return value;
    };
    auto* m = original.get();
    write(m, 8, 0xc0000000);
    write(m, 0x20, 0x88);
    write(m, 0x30, 4);
    check(aspem_machine_advance(m, 50000), "fractional input phase");
    write(m, 4, 0x40000000);
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork clock-gated fractional phase");
    for (auto* machine : {m, branch.get()}) {
        check(read(machine, 0x30) >> 16 == 3, "preserved gated counter");
        write(machine, 8, 0x40000000);
        check(aspem_machine_advance(machine, 74999), "advance before timer deadline");
        check(!(read(machine, 0x20) & 0x8000), "no early expiry after fork");
        check(aspem_machine_advance(machine, 1), "advance to timer deadline");
        check(read(machine, 0x20) & 0x8000, "exact deadline restored across fork");
    }
}
static void test_fixed_xtal_gates_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "fixed XTAL fork fixture");
    constexpr uint32_t clk = 0x80040000, tim = 0x80068000, dig = 0x8001c000;
    constexpr uint32_t gates = (1U << 26) | (1U << 27);
    const auto write = [](AspemMachine* m, uint32_t address, uint32_t value) {
        check(aspem_machine_write(m, address, 4, value), "fixed XTAL register write");
    };
    const auto read = [](AspemMachine* m, uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(m, address, 4, &value), "fixed XTAL register read");
        return value;
    };
    auto* m = original.get();
    write(m, tim + 8, 0xc0000000);
    write(m, tim + 0x20, 0x88);
    write(m, tim + 0x30, 4);
    write(m, dig + 0xc0, 0xffffffcd);
    check(aspem_machine_advance(m, 50400), "partial TIMROT and DIGCTL ticks");
    write(m, clk + 0x54, gates);
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork two stopped fixed clock domains");
    for (auto* machine : {m, branch.get()}) {
        check(aspem_machine_advance(machine, 1000000), "advance with fixed gates closed");
        check(read(machine, tim + 0x30) >> 16 == 3 && read(machine, dig + 0xc0) == UINT32_MAX,
              "both gated counters retain state");
        write(machine, clk + 0x58, gates);
        check(aspem_machine_advance(machine, 599) && read(machine, dig + 0xc0) == UINT32_MAX,
              "restored microsecond phase before wrap");
        check(aspem_machine_advance(machine, 1) && read(machine, dig + 0xc0) == 0,
              "restored microsecond wrap");
        check(aspem_machine_advance(machine, 73999) && !(read(machine, tim + 0x20) & 0x8000),
              "restored TIMROT phase before expiry");
        check(aspem_machine_advance(machine, 1) && (read(machine, tim + 0x20) & 0x8000),
              "restored TIMROT expiry");
    }
    write(branch.get(), clk + 0x54, gates);
    check(!(read(m, clk + 0x50) & gates) && (read(branch.get(), clk + 0x50) & gates) == gates,
          "independent fixed clock gates after fork");
}
static void test_xbus_phase_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "XBUS fork fixture");
    constexpr uint32_t clk = 0x80040000, tim = 0x80068000;
    const auto write = [](AspemMachine* m, uint32_t address, uint32_t value) {
        check(aspem_machine_write(m, address, 4, value), "XBUS register write");
    };
    const auto read = [](AspemMachine* m, uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(m, address, 4, &value), "XBUS register read");
        return value;
    };
    auto* m = original.get();
    write(m, tim + 8, 0xc0000000);
    write(m, tim + 0x20, 0x8c);
    write(m, tim + 0x30, 4);
    check(aspem_machine_advance(m, 50), "partial APBX input phase");
    write(m, tim + 4, 0x40000000);
    write(m, clk + 0x40, 7);
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork gated APBX counter");
    write(branch.get(), clk + 0x40, 4);
    for (auto* machine : {m, branch.get()}) {
        check(aspem_machine_advance(machine, 1000), "advance with TIMROT gated");
        check(read(machine, tim + 0x30) >> 16 == 3, "preserved APBX count");
        write(machine, tim + 8, 0x40000000);
        const uint64_t delay = machine == m ? 817 : 467;
        check(aspem_machine_advance(machine, delay - 1), "advance before APBX deadline");
        check(!(read(machine, tim + 0x20) & 0x8000), "no early APBX expiry");
        check(aspem_machine_advance(machine, 1), "advance to APBX deadline");
        check(read(machine, tim + 0x20) & 0x8000, "independent APBX deadline after fork");
    }
    check((read(m, clk + 0x40) & 0x3ff) == 7 && (read(branch.get(), clk + 0x40) & 0x3ff) == 4,
          "independent XBUS divisors after fork");
}
static void test_icoll_arbitration_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "ICOLL fork fixture");
    constexpr uint32_t icoll = 0x80000000, clk = 0x80040000;
    const auto write = [](AspemMachine* m, uint32_t address, uint32_t value) {
        check(aspem_machine_write(m, address, 4, value), "ICOLL register write");
    };
    const auto debug = [](AspemMachine* m) {
        uint32_t value = 0;
        check(aspem_machine_read(m, icoll + 0x170, 4, &value), "ICOLL debug read");
        return value;
    };
    auto* m = original.get();
    write(m, icoll + 0x28, 0xc0000000);
    write(m, icoll + 0x60, 0x900);
    check(aspem_machine_advance(m, 25), "ICOLL partial first HCLK");
    write(m, icoll + 0x24, 1U << 30);
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork in-flight gated ICOLL");
    write(branch.get(), clk + 0x30, 2);
    for (auto* machine : {m, branch.get()}) {
        check(aspem_machine_advance(machine, 10000) && (debug(machine) & 0x3ff) == 1,
              "gated ICOLL retains first arbitration stage");
        write(machine, icoll + 0x28, 1U << 30);
        const uint64_t delay = machine == m ? 59 : 117;
        check(aspem_machine_advance(machine, delay - 1) && !(debug(machine) & 0x10000),
              "no early interrupt after fork");
        check(aspem_machine_advance(machine, 1) && (debug(machine) & 0x10000),
              "independent arbitration deadline after fork");
        write(machine, icoll, 0);
        check((debug(machine) >> 28) == 2, "captured in-service priority");
    }
    write(branch.get(), icoll + 0x68, 0x800);
    write(branch.get(), icoll + 0x10, 2);
    check((debug(branch.get()) >> 28) == 0 && (debug(m) >> 28) == 2,
          "fork acknowledge remains local");
}
static void test_dma_deferred_completion_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "DMA fork fixture");
    constexpr uint32_t apbh = 0x80004000, gpmi = 0x8000c000, clk = 0x80040000;
    constexpr uint32_t cur = apbh + 0x200, nxt = apbh + 0x210, sema = apbh + 0x240;
    constexpr uint32_t first = 0x4400, second = 0x4440, freeze = 1U << 4;
    const auto wr = [](AspemMachine* m, uint32_t address, uint32_t value) {
        check(aspem_machine_write(m, address, 4, value), "DMA fork write");
    };
    const auto rd = [](AspemMachine* m, uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(m, address, 4, &value), "DMA fork read");
        return value;
    };
    auto* m = original.get();
    wr(m, clk + 0x80, 1);
    wr(m, gpmi, 0);
    wr(m, apbh + 8, 0xc0000000);
    for (unsigned cs = 0; cs < 4; ++cs)
        check(aspem_machine_input(m, gpmi, "rdy-busy", cs, false), "DMA wait input");
    wr(m, first, second);
    wr(m, first + 4, 0x10ec);
    wr(m, first + 8, 0);
    wr(m, first + 12, (3U << 24) | (1U << 23));
    wr(m, second, 0);
    wr(m, second + 4, 0x48);
    wr(m, second + 8, 0);
    wr(m, nxt, first);
    wr(m, sema, 1);
    check(rd(m, cur) == first && rd(m, sema) == 0x10000, "DMA wait pending");
    wr(m, apbh + 4, freeze);
    check(aspem_machine_input(m, gpmi, "rdy-busy", 0, true), "DMA END while frozen");
    check(rd(m, sema) == 0x10000 && !(rd(m, apbh + 0x10) & freeze), "DMA completion deferred");
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork latched DMA completion");
    auto* b = branch.get();
    wr(b, apbh + 8, freeze);
    check(rd(b, sema) == 0 && rd(b, cur) == first && rd(b, nxt) == second &&
              (rd(b, apbh + 0x10) & freeze),
          "branch retires DMA exactly once");
    check(rd(m, sema) == 0x10000 && !(rd(m, apbh + 0x10) & freeze), "original DMA remains frozen");
    wr(b, apbh + 0x18, freeze);
    wr(b, sema, 1);
    check(rd(b, cur) == second && rd(b, sema) == 0 && (rd(b, apbh + 0x10) & freeze),
          "branch runs separately admitted descriptor");
    wr(m, apbh + 8, freeze);
    check(rd(m, cur) == first && rd(m, sema) == 0 && (rd(m, apbh + 0x10) & freeze),
          "original retires its preserved END");
}
static void test_gpmi_wait_clock_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine a(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(a), "GPMI gated wait fixture");
    const auto wr = [](AspemMachine* m, uint32_t addr, uint32_t value) {
        check(aspem_machine_write(m, addr, 4, value), "GPMI wait register write");
    };
    const auto rd = [](AspemMachine* m, uint32_t addr) {
        uint32_t value = 0;
        check(aspem_machine_read(m, addr, 4, &value), "GPMI wait register read");
        return value;
    };
    constexpr uint32_t gpmi = 0x8000c000, apbh = 0x80004000, clk = 0x80040080;
    constexpr uint32_t wait = 0x6000, terminal = 0x6040;
    auto* m = a.get();
    wr(m, clk, 1);
    wr(m, gpmi, 0);
    check(aspem_machine_input(m, gpmi, "rdy-busy", 0, false), "external NAND busy");
    wr(m, gpmi + 0x80, 2u << 16);
    wr(m, apbh + 8, 0xc0000000);
    wr(m, wait, terminal);
    wr(m, wait + 4, 0x10a4);
    wr(m, wait + 8, 0);
    wr(m, wait + 12, (3u << 24) | (1u << 23) | (1u << 27));
    wr(m, terminal, 0);
    wr(m, terminal + 4, 0x48);
    wr(m, terminal + 8, 0);
    wr(m, apbh + 0x210, wait);
    wr(m, apbh + 0x240, 1);
    check(rd(m, apbh + 0x240) == 0x10000, "wait pending");
    check(aspem_machine_advance(m, 100020), "partially elapsed input cycles");
    wr(m, gpmi + 4, 1u << 30);
    Machine b(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(b), "fork gated GPMI wait and descriptor lifetime");
    for (auto* machine : {m, b.get()}) {
        wr(machine, clk, 2);
        check(aspem_machine_advance(machine, 1000000), "clock gated");
        check(rd(machine, apbh + 0x240) == 0x10000, "gate retains credit");
    }
    check(aspem_machine_input(b.get(), gpmi, "rdy-busy", 0, true), "branch-specific ready input");
    wr(b.get(), gpmi + 8, 1u << 30);
    check(rd(b.get(), apbh + 0x200) == terminal && rd(b.get(), apbh + 0x240) == 0 &&
              !(rd(b.get(), gpmi + 0x60) & (1u << 9)),
          "branch completes on ready");
    wr(m, gpmi + 8, 1u << 30);
    check(aspem_machine_advance(m, 482626), "before retimed timeout");
    check(rd(m, apbh + 0x240) == 0x10000, "source still pending before timeout");
    check(aspem_machine_advance(m, 1), "timeout boundary");
    check(rd(m, apbh + 0x200) == terminal && rd(m, apbh + 0x240) == 0 &&
              (rd(m, gpmi + 0x60) & (1u << 9)),
          "source retires on timeout");
    check(aspem_machine_advance(b.get(), 1000000) && !(rd(b.get(), gpmi + 0x60) & (1u << 9)),
          "old timer cancelled in branch");
}
static void test_dma_nand_lock_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "NAND lock fork fixture");
    constexpr uint32_t apbh = 0x80004000, first = 0x4900, last = 0x4940, other = 0x4980;
    const auto wr = [](AspemMachine* m, uint32_t a, uint32_t v) {
        check(aspem_machine_write(m, a, 4, v), "NAND lock fork write");
    };
    const auto rd = [](AspemMachine* m, uint32_t a) {
        uint32_t v = 0;
        check(aspem_machine_read(m, a, 4, &v), "NAND lock fork read");
        return v;
    };
    auto* m = original.get();
    wr(m, apbh + 8, 0xc0000000);
    wr(m, first, last);
    wr(m, first + 4, 0x5c);
    wr(m, first + 8, 0);
    for (auto desc : {last, other}) {
        wr(m, desc, 0);
        wr(m, desc + 4, 0x48);
        wr(m, desc + 8, 0);
    }
    wr(m, apbh + 0x210, first);
    wr(m, apbh + 0x240, 1);
    wr(m, apbh + 0x280, other);
    wr(m, apbh + 0x2b0, 1);
    check(rd(m, apbh + 0x250) & (1U << 25), "CH4 owns NAND grant");
    check(rd(m, apbh + 0x270) == 0, "CH5 queued behind grant");
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork locked NAND sub-arbiter");
    auto* b = branch.get();
    wr(b, apbh + 0x240, 1);
    check(rd(b, apbh + 0x200) == last && rd(b, apbh + 0x270) == other,
          "branch completes atomic chain and releases contender");
    check(rd(m, apbh + 0x250) & (1U << 25), "original retains grant");
    check(rd(m, apbh + 0x270) == 0 && rd(m, apbh + 0x2b0) == 0x10000,
          "original retains queued descriptor");
    wr(m, apbh + 4, 1U << 20);
    check(rd(m, apbh + 0x200) == 0 && rd(m, apbh + 0x270) == other,
          "owner reset releases original queue");
}
static void test_rtc_copy_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "RTC copy fork fixture");
    constexpr uint32_t rtc = 0x8005c000;
    const auto wr = [](AspemMachine* m, uint32_t a, uint32_t v) {
        check(aspem_machine_write(m, a, 4, v), "RTC write");
    };
    const auto rd = [](AspemMachine* m, uint32_t a) {
        uint32_t v = 0;
        check(aspem_machine_read(m, a, 4, &v), "RTC read");
        return v;
    };
    auto* m = original.get();
    wr(m, rtc + 8, 0xc0000000);
    check(aspem_machine_advance(m, 3000000), "RTC initial shadow refresh");
    wr(m, rtc + 0x70, 0x11223344);
    check(aspem_machine_advance(m, 250000), "partial P1 copy");
    wr(m, rtc + 0x60, 0x100);
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork active RTC copy with lower-index queued write");
    auto* b = branch.get();
    wr(b, rtc + 0x80, 0x12345678);
    for (auto* item : {m, b}) {
        check(aspem_machine_advance(item, 124999), "before RTC copy deadline");
        check(rd(item, rtc + 0x10) & (2U << 8), "P1 remains pending");
        check(aspem_machine_advance(item, 1), "RTC copy deadline");
        check(!(rd(item, rtc + 0x10) & (2U << 8)), "P1 completes first");
        check(rd(item, rtc + 0x10) & (1U << 8), "P0 still queued");
        check(aspem_machine_advance(item, 375000), "P0 copy deadline");
    }
    check(((rd(m, rtc + 0x10) >> 8) & 0xff) == 0, "original copy queue drained");
    check(((rd(b, rtc + 0x10) >> 8) & 0xff) == 4, "branch P2 remains pending");
    check(aspem_machine_advance(b, 375000), "branch-specific P2 copy");
    check(rd(m, rtc + 0x80) == 0 && rd(b, rtc + 0x80) == 0x12345678, "independent RTC shadow data");
}
static void test_rtc_seconds_power_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "RTC seconds source fork fixture");
    constexpr uint32_t rtc = 0x8005c000, power_reset = 0x800440e0;
    const std::array<uint8_t, 4> loop{0xfe, 0xff, 0xff, 0xea};
    const auto wr = [](AspemMachine* m, uint32_t a, uint32_t v) {
        check(aspem_machine_write(m, a, 4, v), "RTC source write");
    };
    const auto rd = [](AspemMachine* m, uint32_t a) {
        uint32_t v = 0;
        check(aspem_machine_read(m, a, 4, &v), "RTC source read");
        return v;
    };
    auto* m = original.get();
    check(aspem_machine_load_sram(m, loop.data(), loop.size(), 0), "RTC source boot");
    wr(m, rtc + 8, 0xc0000000);
    check(aspem_machine_advance(m, 400000000), "partial RTC seconds tick");
    Machine retained(aspem_machine_fork(m), &aspem_machine_destroy);
    Machine external(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(retained) && bool(external), "fork partial RTC source phase");
    wr(retained.get(), rtc + 0x64, 1U << 4);
    wr(external.get(), rtc + 0x64, (1U << 5) | 1);
    for (auto* item : {m, retained.get(), external.get()}) {
        check(aspem_machine_advance(item, 375000), "RTC source selection copied");
        wr(item, power_reset, 0x3e770003);
        check(aspem_machine_powered_off(item), "RTC source power down");
        check(aspem_machine_advance(item, 2000000000), "advance powered-down crystal domain");
        check(aspem_machine_load_sram(item, loop.data(), loop.size(), 0), "RTC source reboot");
        wr(item, rtc + 8, 0xc0000000);
        check(aspem_machine_advance(item, 3000000), "RTC seconds shadow refresh");
        check(rd(item, rtc + 0x30) == (item == m ? 0U : 2U),
              "seconds retention follows selected oscillator");
    }
}
static void test_i2c_dma_request_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "I2C DMA fork fixture");
    constexpr uint32_t dma = 0x80024000;
    constexpr uint32_t cur = dma + 0x190, nxt = dma + 0x1a0, sema = dma + 0x1d0;
    constexpr uint32_t debug2 = dma + 0x1f0, freeze = 1U << 3;
    constexpr uint32_t tx = 0x2000, txbuf = 0x2100, rx = 0x2200, rxbuf = 0x2300;
    constexpr uint32_t offset_desc = 0x2240, address_desc = 0x2280, address_buf = 0x2340;
    constexpr uint32_t common = (1U << 12) | (1U << 7), terminal = common | 0x48;
    constexpr uint32_t start_tx = (1U << 29) | (1U << 19) | (1U << 17) | (1U << 16);
    const auto wr = [](AspemMachine* m, uint32_t a, uint32_t v, unsigned width = 4) {
        check(aspem_machine_write(m, a, width, v), "I2C DMA fork write");
    };
    const auto rd = [](AspemMachine* m, uint32_t a, unsigned width = 4) {
        uint32_t v = 0;
        check(aspem_machine_read(m, a, width, &v), "I2C DMA fork read");
        return v;
    };
    const auto desc = [&](AspemMachine* m, uint32_t address, uint32_t next, uint32_t cmd,
                          uint32_t bar, uint32_t pio) {
        wr(m, address, next);
        wr(m, address + 4, cmd);
        wr(m, address + 8, bar);
        wr(m, address + 12, pio);
    };
    auto* m = original.get();
    wr(m, dma + 8, 0xc0000000);
    wr(m, txbuf, 0xa0, 1);
    wr(m, txbuf + 1, 0x20, 1);
    for (unsigned i = 0; i < 21; ++i)
        wr(m, txbuf + 2 + i, 0x40 + i, 1);
    desc(m, tx, 0, (23U << 16) | terminal | 2, txbuf, start_tx | (1U << 20) | 23);
    wr(m, nxt, tx);
    wr(m, sema, 1);
    uint32_t residue = rd(m, debug2);
    check(residue != 0 && rd(m, sema) == 0x10000, "I2C FIFO pending after initial burst");
    wr(m, dma + 4, freeze);
    check(aspem_machine_advance(m, 1000000), "drain TX FIFO while DMA frozen");
    check(rd(m, debug2) == residue, "DMA residue survives peripheral progress");
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork pending I2C DMA request");
    auto* b = branch.get();
    wr(b, txbuf + 15, 0xab, 1);
    for (auto* item : {m, b}) {
        wr(item, dma + 8, freeze);
        check(aspem_machine_advance(item, 5000000), "resume I2C DMA across FIFO");
        check(rd(item, sema) == 0 && rd(item, debug2) == 0, "I2C TX complete");
        wr(item, dma + 0x18, freeze);
        wr(item, address_buf, 0x00a120a0);
        desc(item, offset_desc, address_desc, (2U << 16) | common | 6, address_buf, start_tx | 2);
        desc(item, address_desc, rx, (1U << 16) | common | 6, address_buf + 2,
             start_tx | (1U << 21) | 1);
        desc(item, rx, 0, (21U << 16) | terminal | 1, rxbuf,
             (1U << 29) | (1U << 25) | (1U << 20) | (1U << 17) | 21);
        wr(item, nxt, offset_desc);
        wr(item, sema, 1);
        check(aspem_machine_advance(item, 5000000), "I2C DMA chained RX");
        check(rd(item, cur) == rx && rd(item, sema) == 0, "I2C RX complete");
        for (unsigned i = 0; i < 21; ++i) {
            uint32_t expected = item == b && i == 13 ? 0xab : 0x40 + i;
            check(rd(item, rxbuf + i, 1) == expected, "independent EEPROM and DMA continuation");
        }
    }
}
static void test_pwm_phase_fork() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "PWM phase fixture creation");
    const auto write = [](AspemMachine* m, uint32_t address, uint32_t value) {
        check(aspem_machine_write(m, address, 4, value), "PWM phase register write");
    };
    const auto level = [](AspemMachine* m) {
        uint32_t value = 0;
        check(aspem_machine_read(m, 0x80018520, 4, &value), "PWM phase pin read");
        return (value & 1) != 0;
    };
    auto* m = original.get();
    write(m, 0x80018140, 0);
    write(m, 0x80040058, 1U << 29);
    write(m, 0x80064008, 0xc0000000);
    write(m, 0x80064010, 0x00010000);
    write(m, 0x80064020, 0x004b0003);
    write(m, 0x80064004, 1);
    check(aspem_machine_advance(m, 500) && level(m), "PWM partial tick");
    write(m, 0x80064020, 0x000b0003); // stage a faster divider
    write(m, 0x80040054, 1U << 29);
    Machine branch(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(branch), "fork gated PWM with staged divider");
    check(aspem_machine_advance(branch.get(), 10000) && level(branch.get()),
          "fork retains gated output");
    for (auto* machine : {m, branch.get()}) {
        write(machine, 0x80040058, 1U << 29);
        check(aspem_machine_advance(machine, 833) && level(machine), "PWM phase before edge");
        check(aspem_machine_advance(machine, 1) && !level(machine), "PWM exact falling edge");
        check(aspem_machine_advance(machine, 1333) && level(machine), "PWM staged period boundary");
        check(aspem_machine_advance(machine, 82) && level(machine), "new divider before edge");
        check(aspem_machine_advance(machine, 1) && !level(machine), "new divider falling edge");
    }
}
static void test_native_fork() {
    AspemMachineConfig config{};
    config.dram_bytes = 1024 * 1024;
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> original(
        aspem_machine_create(&config), &aspem_machine_destroy);
    check(bool(original), "fork fixture creation");
    auto* m = original.get();
    const std::array<uint8_t, 12> program{7,    0,    0xa0, 0xe3, 1,    0,
                                          0x80, 0xe2, 0xfd, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(m, program.data(), program.size(), 0), "fork boot");
    check(aspem_machine_run(m, 3), "fork pre-run");
    check(aspem_machine_write(m, 0x40000000, 4, 0xaabbccdd), "fork DRAM write");
    check(aspem_machine_key(m, 64, true), "fork held key");
    enable_usb_source(m);
    check(aspem_machine_write(m, 0x8001c008, 4, 4), "enable USB controller clock");
    check(aspem_machine_set_usb_connected(m, true), "fork USB attach");
    constexpr uint32_t usb = 0x80080000;
    const auto wr = [&](uint32_t off, uint32_t value) {
        check(aspem_machine_write(m, usb + off, 4, value), "fork USB write");
    };
    wr(0x140, 2);
    wr(0x1a8, 2);
    wr(0x140, 1);
    check(aspem_machine_usb_reset(m, true, true) == ASPEM_USB_OK &&
              aspem_machine_usb_reset(m, false, true) == ASPEM_USB_OK,
          "fork USB reset");
    check(aspem_machine_advance(m, 2047990000), "fork near frame rollover");
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> branch(aspem_machine_fork(m),
                                                                           &aspem_machine_destroy);
    check(bool(branch), "native fork succeeds with active timers");
    auto* b = branch.get();
    const auto read = [](AspemMachine* target, uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(target, address, 4, &value), "fork fixture read");
        return value;
    };
    check(aspem_machine_time(m) == aspem_machine_time(b) &&
              aspem_machine_slots(m) == aspem_machine_slots(b),
          "fork time and slots");
    check(read(b, 0x40000000) == 0xaabbccdd, "fork copied DRAM");
    check(aspem_machine_run(m, 1000) && aspem_machine_run(b, 1000), "fork continuation");
    AspemArmState a{}, c{};
    aspem_machine_state(m, &a);
    aspem_machine_state(b, &c);
    check(std::equal(std::begin(a.registers), std::end(a.registers), std::begin(c.registers)) &&
              a.instructions == c.instructions && a.cpsr == c.cpsr && a.exceptions == c.exceptions,
          "fork deterministic CPU continuation");
    check(read(m, usb + 0x14c) == read(b, usb + 0x14c) &&
              read(m, usb + 0x144) == read(b, usb + 0x144),
          "fork USB timer continuation");
    check(aspem_machine_write(b, 0x40000000, 4, 0x12345678) && read(m, 0x40000000) == 0xaabbccdd,
          "fork DRAM is independent");
    check(aspem_machine_set_usb_connected(b, false), "fork branch detach");
    check(aspem_machine_advance(m, 1000000) && aspem_machine_advance(b, 1000000) &&
              read(m, usb + 0x14c) != read(b, usb + 0x14c),
          "fork timers are independent");
    original.reset();
    check(aspem_machine_run(b, 10), "fork survives destruction of source");
}
static void test_usb_device_frame_rollover() {
    for (bool high_speed : {false, true}) {
        std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> machine(
            aspem_machine_create(nullptr), &aspem_machine_destroy);
        check(machine != nullptr, "USB frame fixture machine");
        auto* m = machine.get();
        constexpr uint32_t usb = 0x80080000;
        const auto wr = [&](uint32_t offset, uint32_t value) {
            check(aspem_machine_write(m, usb + offset, 4, value), "USB frame register write");
        };
        const auto rd = [&](uint32_t offset) {
            uint32_t value = 0;
            check(aspem_machine_read(m, usb + offset, 4, &value), "USB frame register read");
            return value;
        };
        enable_usb_source(m);
        check(aspem_machine_write(m, 0x8001c008, 4, 4), "enable USB controller clock");
        check(aspem_machine_set_usb_connected(m, true), "attach USB frame fixture");
        wr(0x140, 2);
        wr(0x1a8, 2);
        wr(0x140, 1);
        check(aspem_machine_usb_reset(m, true, high_speed) == ASPEM_USB_OK &&
                  aspem_machine_usb_reset(m, false, high_speed) == ASPEM_USB_OK,
              "reset USB frame fixture");
        wr(0x144, 0xffffffff);
        wr(0x148, 8); // FRI alone must not assert an interrupt in device mode.
        const uint64_t period = high_speed ? 125000 : 1000000;
        check(aspem_machine_advance(m, 2048000000 - period), "advance to last USB frame");
        check(rd(0x14c) == (high_speed ? 0x3fff : 0x3ff8), "last frame before wrap");
        wr(0x144, 0xffffffff);
        check(aspem_machine_advance(m, period), "advance through USB frame rollover");
        check(rd(0x14c) == 0 && rd(0x144) == 0x80,
              "device rollover reports SOF, not host frame-list rollover");
        uint32_t raw = 0;
        check(aspem_machine_read(m, 0x80000040, 4, &raw) && !(raw & (1U << 11)),
              "device rollover does not assert frame-list IRQ");
        wr(0x144, 0xffffffff);
        check(aspem_machine_advance(m, period) && rd(0x14c) == (high_speed ? 1U : 8U) &&
                  rd(0x144) == 0x80,
              "device frame reception continues after rollover");
    }
}
static void test_ocrom_backing() {
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> m(aspem_machine_create(nullptr),
                                                                      &aspem_machine_destroy);
    check(m != nullptr, "OCROM test machine");
    AspemOcromStatus status{};
    aspem_machine_ocrom_status(m.get(), &status);
    check(!status.backed && !status.unbacked_reads, "OCROM initially absent");
    uint32_t word = 0;
    check(aspem_machine_read(m.get(), 0xffff0020, 4, &word) && word == 0,
          "unbacked OCROM placeholder");
    aspem_machine_ocrom_status(m.get(), &status);
    check(status.unbacked_reads == 1 && status.first_unbacked_address == 0xffff0020,
          "unbacked bus read recorded");
    std::array<uint8_t, 65536> rom{};
    const auto put = [](auto& bytes, size_t offset, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    // Synthetic fixture only: VA 0x12345024 maps to a test word in OCROM.
    // The first-level descriptor resides in DFLPT, and the second in ROM.
    put(rom, 0x1000 + 0x45 * 4, 0xffff2ff2);
    put(rom, 0x2024, 0x12345678);
    check(!aspem_machine_attach_ocrom(m.get(), rom.data(), rom.size() - 1),
          "reject truncated OCROM");
    check(aspem_machine_attach_ocrom(m.get(), rom.data(), rom.size()), "attach OCROM");
    rom[0x2024] = 0;
    check(!aspem_machine_attach_ocrom(m.get(), rom.data(), rom.size()),
          "no implicit ROM replacement");
    check(aspem_machine_read(m.get(), 0xffff2024, 4, &word) && word == 0x12345678,
          "OCROM backing owns a copy");
    check(!aspem_machine_write(m.get(), 0xffff2024, 4, 0), "backed OCROM remains read-only");
    constexpr std::array<uint32_t, 12> instructions{0xe59f0020, 0xee020f10, 0xe3a00003, 0xee030f10,
                                                    0xe3a00079, 0xee010f10, 0xe59f000c, 0xe5901000,
                                                    0xeafffffe, 0,          0x800c0000, 0x12345024};
    std::array<uint8_t, instructions.size() * 4> ram{};
    for (size_t i = 0; i < instructions.size(); ++i)
        put(ram, i * 4, instructions[i]);
    check(aspem_machine_load_sram(m.get(), ram.data(), ram.size(), 0),
          "SRAM boot with OCROM backing");
    check(aspem_machine_write(m.get(), 0x800c0000, 4, 0x00000c12), "DFLPT identity section");
    check(aspem_machine_write(m.get(), 0x8001c410, 4, 0x123), "DFLPT movable slot");
    check(aspem_machine_write(m.get(), 0x800c0000 + 0x123 * 4, 4, 0xffff1001),
          "DFLPT coarse descriptor in OCROM");
    check(!aspem_machine_write(m.get(), 0x800c0000 + 0x124 * 4, 4, 0),
          "unbound DFLPT write is a bus error");
    check(aspem_machine_run(m.get(), 6), "enable MMU for debugger inspection");
    const uint64_t before = aspem_machine_slots(m.get());
    AspemArmState before_cpu{}, after_cpu{};
    aspem_machine_state(m.get(), &before_cpu);
    uint32_t physical = 0, opcode = 0;
    check(aspem_machine_inspect_instruction(m.get(), 0x12345024, true, false, &physical, &opcode) &&
              physical == 0xffff2024 && opcode == 0x12345678,
          "readonly virtual DFLPT/OCROM instruction");
    check(!aspem_machine_inspect_instruction(m.get(), 0x12400000, true, false, &physical, &opcode),
          "unmapped virtual instruction refused");
    check(!aspem_machine_inspect_instruction(m.get(), 0x80080000, false, false, &physical, &opcode),
          "physical MMIO inspection refused");
    aspem_machine_state(m.get(), &after_cpu);
    check(aspem_machine_slots(m.get()) == before && before_cpu.ifsr == after_cpu.ifsr &&
              before_cpu.dfsr == after_cpu.dfsr && before_cpu.exceptions == after_cpu.exceptions &&
              before_cpu.registers[15] == after_cpu.registers[15],
          "debugger observation is nonmutating");
    // A debug walk must not populate the live TLB: a fork with a changed
    // descriptor sees the new mapping on its first actual guest access.
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> fork(
        aspem_machine_fork(m.get()), &aspem_machine_destroy);
    check(fork != nullptr, "fork after read-only instruction inspection");
    check(aspem_machine_write(fork.get(), 0x800c0000 + 0x123 * 4, 4, 0x00000c12) &&
              aspem_machine_write(fork.get(), 0x45024, 4, 0x11223344),
          "change fork page table");
    check(aspem_machine_run(fork.get(), 2), "execute first real access after debugger walk");
    AspemArmState fork_cpu{};
    aspem_machine_state(fork.get(), &fork_cpu);
    check(fork_cpu.registers[1] == 0x11223344, "debugger did not fill the live TLB");
    fork.reset();
    check(aspem_machine_run(m.get(), 2), "execute real two-level MMU walk");
    AspemArmState state{};
    aspem_machine_state(m.get(), &state);
    check(state.registers[1] == 0x12345678 && !state.exceptions && state.ttb == 0x800c0000,
          "ARM load resolves supplied ROM coarse table");
    aspem_machine_ocrom_status(m.get(), &status);
    check(status.backed && status.unbacked_reads == 1, "no further unbacked accesses");
    // An explicit new direct ROM boot is still distinct from backing-only attachment.
    put(rom, 0, 0xe3a0002a);
    put(rom, 4, 0xeafffffe);
    check(aspem_machine_load_rom(m.get(), rom.data(), rom.size()), "direct ROM reset boot");
    check(aspem_machine_run(m.get(), 1), "execute ROM reset instruction");
    aspem_machine_state(m.get(), &state);
    check(state.registers[0] == 42 && state.registers[15] == 0xffff0004, "direct ROM reset entry");
}
static void test_ecc4_codec() {
    // Deterministic fixture vectors; no proprietary NAND bytes.
    for (size_t size : {size_t{19}, size_t{512}}) {
        std::vector<uint8_t> data(size);
        for (size_t i = 0; i < size; ++i)
            data[i] = static_cast<uint8_t>(i * 37 + 0xa5);
        const auto original = data;
        const std::array<uint8_t, 9> expected =
            size == 19
                ? std::array<uint8_t, 9>{0x4b, 0x28, 0xe0, 0x3d, 0x95, 0x39, 0x14, 0x85, 0x83}
                : std::array<uint8_t, 9>{0x60, 0xb3, 0x49, 0x96, 0x4b, 0x24, 0x5e, 0x14, 0xd8};
        std::array<uint8_t, 9> parity{};
        check(aspem_ecc4_encode(data.data(), size, parity.data()) && parity == expected,
              "ECC4 known parity vector");
        check(aspem_ecc4_decode(data.data(), size, parity.data()) == 0, "ECC4 clean word");
        for (unsigned errors = 1; errors <= 4; ++errors) {
            data = original;
            parity = expected;
            // Distinct symbols including one parity symbol.
            parity[0] ^= 1;
            for (unsigned i = 1; i < errors; ++i)
                data[i * 2] ^= 1;
            check(aspem_ecc4_decode(data.data(), size, parity.data()) == errors &&
                      data == original && parity == expected,
                  "ECC4 corrects data and parity");
        }
        for (unsigned i = 0; i < 5; ++i)
            data[i * 2] ^= 1;
        const auto corrupt = data;
        check(aspem_ecc4_decode(data.data(), size, parity.data()) == ASPEM_ECC4_UNCORRECTABLE &&
                  data == corrupt && parity == expected,
              "ECC4 uncorrectable leaves bytes intact");
        data.assign(size, 0xff);
        parity.fill(0xff);
        check(aspem_ecc4_decode(data.data(), size, parity.data()) == ASPEM_ECC4_ERASED,
              "ECC4 erased word distinguished from correct data");
    }
}
static void test_physical_nand() {
    constexpr uint32_t gpmi = 0x8000c000, ecc8 = 0x80008000;
    constexpr uint32_t run = 1U << 29, byte = 1U << 23;
    constexpr uint32_t payload = 0x10000, aux = 0x11000;
    std::array<uint8_t, ASPEM_ECC4_LOGICAL_PAGE> logical{};
    for (size_t i = 0; i < logical.size(); ++i)
        logical[i] = static_cast<uint8_t>(i * 37 + 0xa5);
    std::array<uint8_t, ASPEM_ECC4_RAW_PAGE> raw{};
    aspem_ecc4_encode_page(logical.data(), raw.data());
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> m(nullptr,
                                                                      &aspem_machine_destroy);
    {
        std::vector<uint8_t> backing(65536ULL * ASPEM_ECC4_RAW_PAGE, 0xff);
        std::copy(raw.begin(), raw.end(), backing.begin());
        backing[0] ^= 1;
        std::copy(raw.begin(), raw.end(), backing.begin() + ASPEM_ECC4_RAW_PAGE);
        for (unsigned i = 0; i < 5; ++i)
            backing[ASPEM_ECC4_RAW_PAGE + i * 2] ^= 1;
        AspemMachineConfig config{};
        config.nand_profile = "h27u1g8f2b-cs0";
        config.nand_image = backing.data();
        config.nand_size = backing.size();
        m.reset(aspem_machine_create_ecc4(&config));
    }
    check(bool(m), "physical NAND creation");
    auto wr = [&](uint32_t addr, uint32_t value, unsigned width = 4) {
        check(aspem_machine_write(m.get(), addr, width, value), "physical NAND write");
    };
    auto rd = [&](uint32_t addr, unsigned width = 4) {
        uint32_t value = 0;
        check(aspem_machine_read(m.get(), addr, width, &value), "physical NAND read");
        return value;
    };
    auto send = [&](const uint8_t* bytes, size_t size, unsigned address) {
        for (size_t i = 0; i < size; ++i)
            wr(gpmi + 0xa0, bytes[i], 1);
        wr(gpmi, run | byte | (address << 17) | (1U << 16) | static_cast<uint32_t>(size));
    };
    auto command = [&](uint8_t cmd) { send(&cmd, 1, 1); };
    auto row_command = [&](uint8_t cmd, unsigned row, unsigned col = 0) {
        const std::array<uint8_t, 5> cmd_addr{
            cmd, static_cast<uint8_t>(col), static_cast<uint8_t>(col >> 8),
            static_cast<uint8_t>(row), static_cast<uint8_t>(row >> 8)};
        send(cmd_addr.data(), cmd_addr.size(), 1);
    };
    auto ecc_read = [&](unsigned row, uint32_t control = 0x110f) {
        wr(ecc8 + 8, 1);
        row_command(0, row);
        command(0x30);
        check(aspem_machine_advance(m.get(), 25000), "NAND read latency");
        wr(gpmi + 0x40, payload);
        wr(gpmi + 0x50, aux);
        wr(gpmi + 0x20, control);
        wr(gpmi, run | byte | (1U << 24) | ASPEM_ECC4_RAW_PAGE);
    };
    wr(gpmi, byte);
    wr(ecc8, 0);
    ecc_read(0);
    check(rd(ecc8 + 0x20) == 0xcccc0001 && (rd(ecc8 + 0x10) & 0x1c) == 8,
          "physical ECC reports correction in selected sector");
    for (unsigned i = 0; i < 2048; ++i)
        check(rd(payload + i, 1) == logical[i], "physical ECC corrected payload");
    for (unsigned i = 0; i < 19; ++i)
        check(rd(aux + i, 1) == logical[2048 + i], "physical ECC preserves auxiliary bytes");
    std::array<uint8_t, ASPEM_ECC4_RAW_PAGE> readback{};
    check(aspem_machine_read_nand(m.get(), 0, readback.data(), readback.size()) &&
              readback[0] == (raw[0] ^ 1),
          "read correction does not rewrite raw NAND");
    ecc_read(1);
    check((rd(ecc8 + 0x20) & 15) == 14 && (rd(ecc8 + 0x10) & 4),
          "physical ECC reports uncorrectable sector");
    ecc_read(2);
    check(rd(ecc8 + 0x20) == 0xccccffff && (rd(ecc8 + 0x10) & 0xf10) == 0xf10,
          "physical ECC reports erased data and auxiliary");
    ecc_read(0, 0x510f);
    check((rd(ecc8 + 0x20) & 15) == 14 && (rd(ecc8 + 0x10) & 4),
          "ECC8 request cannot silently decode an ECC4 physical page");
    // Program a complete data+aux stream; parity must be generated by GPMI.
    wr(gpmi + 0x20, 0);
    row_command(0x80, 2);
    wr(gpmi + 0x20, 0x3000);
    for (size_t i = 0; i < logical.size(); i += 64)
        send(logical.data() + i, std::min(size_t{64}, logical.size() - i), 0);
    wr(gpmi + 0x20, 0);
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> forked(
        aspem_machine_fork(m.get()), &aspem_machine_destroy);
    check(bool(forked), "fork physical NAND during page program");
    check(aspem_machine_read_nand(forked.get(), 2 * ASPEM_ECC4_RAW_PAGE, readback.data(),
                                  readback.size()) &&
              std::all_of(readback.begin(), readback.end(), [](uint8_t v) { return v == 0xff; }),
          "fork retains uncommitted NAND program");
    command(0x10);
    check(aspem_machine_advance(m.get(), 200000), "NAND program latency");
    check(aspem_machine_read_nand(forked.get(), 2 * ASPEM_ECC4_RAW_PAGE, readback.data(),
                                  readback.size()) &&
              std::all_of(readback.begin(), readback.end(), [](uint8_t v) { return v == 0xff; }),
          "fork physical NAND storage is independent");
    // Finish the same pending NAND command in the other machine.
    auto branch_write = [&](uint32_t addr, uint32_t value, unsigned width) {
        check(aspem_machine_write(forked.get(), addr, width, value), "fork GPMI write");
    };
    branch_write(gpmi + 0xa0, 0x10, 1);
    branch_write(gpmi, run | byte | (1U << 17) | (1U << 16) | 1U, 4);
    check(aspem_machine_advance(forked.get(), 200000), "branch NAND program latency");
    check(aspem_machine_read_nand(forked.get(), 2 * ASPEM_ECC4_RAW_PAGE, readback.data(),
                                  readback.size()) &&
              readback == raw,
          "fork retained physical NAND program buffer");
    forked.reset();
    check(aspem_machine_read_nand(m.get(), 2 * ASPEM_ECC4_RAW_PAGE, readback.data(),
                                  readback.size()) &&
              readback == raw,
          "GPMI generates physical ECC4 on programming");
    row_command(0x80, 3);
    wr(gpmi + 0x20, 0x7000);
    for (size_t i = 0; i < logical.size(); i += 64)
        send(logical.data() + i, std::min(size_t{64}, logical.size() - i), 0);
    wr(gpmi + 0x20, 0);
    command(0x10);
    check(aspem_machine_advance(m.get(), 200000), "NAND program latency");
    check(aspem_machine_read_nand(m.get(), 3 * ASPEM_ECC4_RAW_PAGE, readback.data(),
                                  readback.size()) &&
              std::all_of(readback.begin(), readback.end(), [](uint8_t v) { return v == 0xff; }),
          "unsupported ECC8 program cannot alter physical ECC4 storage");
    // Serial column accesses include spare/parity bytes; raw programming
    // clears bits at the selected column without regenerating ECC.
    row_command(0x80, 2, 2110);
    const std::array<uint8_t, 2> mask{0x00, 0x55};
    send(mask.data(), mask.size(), 0);
    command(0x10);
    check(aspem_machine_advance(m.get(), 200000), "NAND program latency");
    row_command(0, 2, 2110);
    command(0x30);
    check(aspem_machine_advance(m.get(), 25000), "NAND read latency");
    wr(gpmi, run | byte | (1U << 24) | 2);
    check(rd(gpmi + 0xa0, 1) == 0 && rd(gpmi + 0xa0, 1) == (raw[2111] & 0x55),
          "serial NAND column accesses include physical spare bytes");
    const std::array<uint8_t, 3> erase{0x60, 2, 0};
    send(erase.data(), erase.size(), 1);
    command(0xd0);
    check(aspem_machine_advance(m.get(), 2000000), "NAND erase latency");
    ecc_read(2);
    check(rd(ecc8 + 0x20) == 0xccccffff, "physical erase restores ECC erased state");
}
static void test_usb_host(AspemMachine* m) {
    enable_usb_source(m);
    check(aspem_machine_write(m, 0x8001c008, 4, 4), "enable USB controller clock");
    constexpr uint32_t usb = 0x80080000;
    auto wr = [&](uint32_t addr, uint32_t value) {
        check(aspem_machine_write(m, addr, 4, value), "USB register/memory write");
    };
    auto rd = [&](uint32_t addr) {
        uint32_t value = 0;
        check(aspem_machine_read(m, addr, 4, &value), "USB register/memory read");
        return value;
    };
    check(rd(usb + 0x100) == 0x01000040, "combined host capability word");
    check(rd(usb + 0x120) == 1, "combined device capability word");
    check(aspem_machine_write(m, usb + 0x160, 1, 8), "RX burst byte write");
    check(aspem_machine_write(m, usb + 0x161, 1, 4), "TX burst byte write");
    check(rd(usb + 0x160) == 0x0408, "burst lanes preserve one another");
    uint32_t tx_burst = 0;
    check(aspem_machine_read(m, usb + 0x161, 1, &tx_burst) && tx_burst == 4, "TX burst byte read");
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_DISCONNECTED,
          "no host reset on detached cable");
    check(aspem_machine_set_usb_connected(m, false), "select absent upstream cable");
    wr(0x80044014, 2);
    wr(0x800440f8, 0xf);
    wr(0x8007c038, 0xc0000000);
    wr(0x8007c034, 0x10);
    wr(0x8007c058, 0x0c);
    wr(0x8007c054, 0x30);
    check((rd(usb + 0x184) & 0xc00) == 0xc00, "weak pullups with no cable give SE1");
    check(aspem_machine_set_usb_connected(m, true), "attach upstream host");
    check((rd(usb + 0x184) & 0xc00) == 0, "external pulldowns give SE0 during detection");
    check((rd(usb + 0x1a4) & 0xf00) != 0xf00, "OTG inputs are debounced");
    check(aspem_machine_advance(m, 2000000), "allow OTG comparator sampling");
    check((rd(usb + 0x1a4) & 0x1f00) == 0xf00, "OTG cable voltage and ID inputs");
    // POWER software comparator outputs feed OTG, without changing the
    // external cable. Lock BVALID and force it low; other states survive.
    wr(0x800440f4, 2);
    wr(0x800440b8, 4);
    check(aspem_machine_advance(m, 2000000), "sample forced BVALID");
    check((rd(usb + 0x1a4) & 0x1f00) == 0x700, "OTG uses PMU BVALID output");
    check((rd(0x800440b0) & (1U << 16)) != 0, "physical BVALID remains high");
    wr(0x800440f8, 2);
    check(aspem_machine_advance(m, 2000000), "sample unlocked BVALID");
    check((rd(usb + 0x1a4) & 0x1f00) == 0xf00, "unlock restores physical BVALID");
    wr(0x8007c038, 0x10);
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_NAK,
          "device not running must not accept a host reset");
    wr(usb + 0x140, 2);
    check((rd(usb + 0x1a4) & 0x1f00) == 0xf00, "OTG cable inputs survive controller reset");
    wr(usb + 0x1a8, 2);
    wr(usb + 0x140, 1);
    wr(usb + 0x148, 0x45);
    constexpr uint32_t qh = 0x10000, tx = 0x12000, rx = 0x12020, buffer = 0x14000;
    wr(usb + 0x158, qh);
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_OK, "host bus reset begin");
    check((rd(usb + 0x184) & 0x100) && (rd(usb + 0x144) & 0x40), "reset state and URI");
    wr(usb + 0x184, 0);
    check((rd(usb + 0x184) & 0x100) != 0, "guest write cannot end upstream reset");
    check((rd(0x80000040) & (1U << 11)) != 0, "USB bus-reset interrupt reaches ICOLL");
    const std::array<uint8_t, 8> setup{0, 5, 7, 0, 0, 0, 0, 0};
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_NAK,
          "no SETUP while reset held");
    check(aspem_machine_usb_reset(m, false, false) == ASPEM_USB_OK, "host bus reset release");
    check(!(rd(usb + 0x184) & 0x100) && (rd(usb + 0x144) & 4), "port change after reset");
    check((rd(usb + 0x184) & 0xc00) == 0x800, "full-speed idle J");
    check(aspem_machine_advance(m, 999000) && rd(usb + 0x14c) == 0,
          "full-speed SOF waits one millisecond");
    check(aspem_machine_advance(m, 1000) && rd(usb + 0x14c) == 8 && (rd(usb + 0x144) & 0x80),
          "full-speed SOF raises SRI and increments frame number");
    check(aspem_machine_usb_setup(m, 1, setup.data()) == ASPEM_USB_NAK, "wrong address ignored");
    wr(qh + 0x30, 0x12345678);
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_OK, "SET_ADDRESS SETUP");
    check(rd(qh + 0x28) == 0x00070500 && rd(qh + 0x2c) == 0 && rd(qh + 0x30) == 0x12345678,
          "SETUP DMA preserves adjacent word");
    check(rd(usb + 0x1ac) == 1, "guest receives setup status");
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_NAK,
          "pending SETUP not overwritten");
    wr(usb + 0x1ac, 1);
    // Guest stages address and posts the zero-length IN status descriptor.
    wr(usb + 0x154, (7U << 25) | (1U << 24));
    wr(qh + 64 + 8, tx);
    wr(tx, 1);
    wr(tx + 4, 0x8080);
    wr(usb + 0x1b0, 1U << 16);
    size_t actual = 99;
    check(aspem_machine_usb_in(m, 7, 0, nullptr, 0, &actual) == ASPEM_USB_NAK && actual == 0,
          "staged address not active before ACK");
    check(aspem_machine_usb_in(m, 0, 0, nullptr, 0, &actual) == ASPEM_USB_OK && actual == 0,
          "zero-length status ACK");
    check(rd(usb + 0x154) == (7U << 25), "address activates after status stage");
    // EP1 bulk transfers use the original dTD and its DMA buffer, never a
    // host-injected guest-memory sink. Exercise bounds and stall/NAK.
    wr(usb + 0x1c4, 0x00880088);
    wr(qh + 3 * 64 + 8, tx);
    wr(tx, 1);
    wr(tx + 4, 0x00048080);
    wr(tx + 8, buffer);
    wr(buffer, 0x44332211);
    wr(usb + 0x1b0, 1U << 17);
    std::array<uint8_t, 4> data{};
    check(aspem_machine_usb_in(m, 7, 1, data.data(), 3, &actual) == ASPEM_USB_BUFFER_SIZE,
          "undersized host buffer does not consume descriptor");
    check(rd(tx + 4) == 0x00048080, "buffer error leaves descriptor active");
    check(aspem_machine_usb_in(m, 7, 1, data.data(), data.size(), &actual) == ASPEM_USB_OK &&
              actual == 4 && data == std::array<uint8_t, 4>{0x11, 0x22, 0x33, 0x44},
          "IN data returned directly to host");
    check(rd(tx + 4) == 0x8000 && (rd(usb + 0x1bc) & (1U << 17)), "IN dTD writeback");
    check(aspem_machine_usb_in(m, 7, 1, data.data(), data.size(), &actual) == ASPEM_USB_NAK,
          "completed endpoint NAKs until re-primed");
    constexpr uint32_t nak = 1U << 17;
    check((rd(usb + 0x178) & nak) != 0, "unready IN latches endpoint NAK");
    check(!(rd(usb + 0x144) & (1U << 16)), "masked endpoint NAK does not raise NAKI");
    wr(usb + 0x144, 0xffffffff);
    wr(usb + 0x17c, nak);
    check((rd(usb + 0x144) & (1U << 16)) != 0, "pending NAK enabled raises NAKI");
    check(!(rd(0x80000040) & (1U << 11)), "NAKI needs USBINTR.NAKE");
    wr(usb + 0x148, 1U << 16);
    check((rd(0x80000040) & (1U << 11)) != 0, "enabled NAKI reaches ICOLL");
    wr(usb + 0x144, 1U << 16);
    check((rd(usb + 0x144) & (1U << 16)) != 0, "NAKI is not W1C");
    wr(usb + 0x178, nak);
    check(!(rd(usb + 0x144) & (1U << 16)) && !(rd(0x80000040) & (1U << 11)),
          "clearing ENDPTNAK lowers NAKI and IRQ");
    check(aspem_machine_usb_in(m, 6, 1, data.data(), data.size(), &actual) == ASPEM_USB_NAK &&
              !(rd(usb + 0x178) & nak),
          "wrong-address token does not latch NAK");
    // Two queued IN descriptors. The first completion fetches the next
    // active dTD; the host still consumes exactly one descriptor per call.
    constexpr uint32_t tx_next = 0x12040;
    wr(qh + 3 * 64 + 8, tx);
    wr(tx, tx_next);
    wr(tx + 4, 0x00048080);
    wr(tx + 8, buffer);
    wr(tx_next, 1);
    wr(tx_next + 4, 0x00048080);
    wr(tx_next + 8, buffer + 4);
    wr(buffer + 4, 0x88776655);
    wr(usb + 0x1b0, 1U << 17);
    check(aspem_machine_usb_in(m, 7, 1, data.data(), data.size(), &actual) == ASPEM_USB_OK &&
              actual == 4 && data == std::array<uint8_t, 4>{0x11, 0x22, 0x33, 0x44},
          "first chained IN descriptor");
    check(rd(tx + 4) == 0x8000 && (rd(usb + 0x1b8) & nak) && rd(qh + 3 * 64 + 4) == tx_next,
          "completion fetches next active dTD");
    check(aspem_machine_usb_in(m, 7, 1, data.data(), data.size(), &actual) == ASPEM_USB_OK &&
              actual == 4 && data == std::array<uint8_t, 4>{0x55, 0x66, 0x77, 0x88},
          "second chained IN descriptor without reprime");
    check(rd(tx_next + 4) == 0x8000 && !(rd(usb + 0x1b8) & nak), "end of chain");
    wr(qh + 2 * 64 + 8, rx);
    wr(rx, tx_next);
    wr(tx_next, 1);
    wr(tx_next + 4, 0x00048080);
    wr(tx_next + 8, buffer + 4);
    wr(rx + 4, 0x00048080);
    wr(rx + 8, buffer);
    wr(usb + 0x1b0, 2);
    wr(usb + 0x1c4, 0x00880089);
    check(aspem_machine_usb_out(m, 7, 1, data.data(), data.size(), &actual) == ASPEM_USB_STALL,
          "halted RX endpoint returns STALL without consuming descriptor");
    wr(usb + 0x1c4, 0x00880088);
    const std::array<uint8_t, 2> short_out{0x99, 0xaa};
    check(aspem_machine_usb_out(m, 7, 1, short_out.data(), short_out.size(), &actual) ==
                  ASPEM_USB_OK &&
              actual == 2,
          "short OUT transfer");
    check(rd(buffer) == 0x4433aa99 && rd(rx + 4) == 0x00028000,
          "short OUT preserves tail and reports remaining bytes");
    check((rd(usb + 0x1b8) & 2) && rd(tx_next + 4) == 0x00048080 && rd(qh + 2 * 64 + 4) == tx_next,
          "short OUT leaves next original dTD untouched but fetches it");
    wr(usb + 0x1b4, 2);
    wr(usb + 0x178, 0xffffffff);
    wr(usb + 0x17c, 2);
    check(aspem_machine_usb_out(m, 7, 1, short_out.data(), short_out.size(), &actual) ==
                  ASPEM_USB_NAK &&
              (rd(usb + 0x178) & 2),
          "unready OUT latches RX NAK");
    wr(usb + 0x17c, 0);
    check(!(rd(usb + 0x144) & (1U << 16)) && (rd(usb + 0x178) & 2),
          "masking NAK clears derived status, not latch");
    check(aspem_machine_usb_reset(m, true, true) == ASPEM_USB_OK, "second host bus reset");
    check(aspem_machine_advance(m, 1000000) && rd(usb + 0x14c) == 0, "no SOF during bus reset");
    check(aspem_machine_usb_reset(m, false, true) == ASPEM_USB_OK, "high-speed reset release");
    check(aspem_machine_advance(m, 124000) && rd(usb + 0x14c) == 0, "high-speed SOF interval");
    check(aspem_machine_advance(m, 1000) && rd(usb + 0x14c) == 1, "high-speed microframe");
    check((rd(usb + 0x184) & 0xc00) == 0, "high-speed idle SE0");
    wr(usb + 0x144, 0xffffffff);
    wr(usb + 0x148, 0x104);
    check(aspem_machine_usb_idle(m, true) == ASPEM_USB_OK, "stop upstream traffic");
    check(aspem_machine_advance(m, 2999000) && !(rd(usb + 0x184) & 0x80) && rd(usb + 0x14c) == 1,
          "no premature suspend or SOF");
    check(aspem_machine_usb_idle(m, false) == ASPEM_USB_OK, "cancel pending suspend");
    check(aspem_machine_advance(m, 1000) && !(rd(usb + 0x184) & 0x80), "idle timer canceled");
    check(aspem_machine_usb_idle(m, true) == ASPEM_USB_OK, "stop upstream traffic again");
    check(aspem_machine_advance(m, 3000000) && (rd(usb + 0x184) & 0xc80) == 0x880 &&
              (rd(usb + 0x144) & 0x100),
          "three ms suspend and full-speed J");
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_NAK, "no SETUP during suspend");
    wr(0x8007c034, 0x210); // arm PHY resume and resistive detection
    check((rd(usb + 0x184) & 0xc00) == 0x800, "detector does not override suspended J");
    wr(0x8007c034, 0x40000000); // gate UTMI clock
    check(aspem_machine_usb_idle(m, false) == ASPEM_USB_OK, "host resume begins");
    check((rd(usb + 0x184) & 0xcc0) == 0x480 && !(rd(usb + 0x144) & 4),
          "resume K is visible but FPR and PCI wait for UTMI clock");
    check((rd(0x8007c030) & 0x400) && (rd(0x8007c040) & 0x400) && (rd(0x80000040) & (1U << 12)),
          "PHY wake while gated reaches ICOLL");
    wr(0x8007c030, 0x201);
    check((rd(usb + 0x184) & 0xcc0) == 0x4c0 && (rd(usb + 0x144) & 4),
          "ungated controller receives resume FPR and PCI");
    check((rd(0x8007c030) & 0x400) != 0, "general CTRL write preserves resume IRQ");
    wr(0x8007c03c, 0x400);
    check((rd(0x8007c030) & 0x400) != 0, "TOG cannot acknowledge resume IRQ");
    wr(0x8007c038, 0x400);
    check(!(rd(0x8007c030) & 0x400) && !(rd(0x8007c040) & 0x400) && !(rd(0x80000040) & (1U << 12)),
          "CLR acknowledges resume and releases IRQ");
    wr(usb + 0x184, 0);
    check(aspem_machine_advance(m, 19999000) && (rd(usb + 0x184) & 0xc0) == 0xc0,
          "host resume lasts twenty ms");
    check(aspem_machine_advance(m, 1000) && !(rd(usb + 0x184) & 0xc0), "resume completed");
    check(aspem_machine_advance(m, 125000) && rd(usb + 0x14c) == 2, "SOF resumes");
    check(aspem_machine_usb_idle(m, true) == ASPEM_USB_OK && aspem_machine_advance(m, 3000000),
          "suspend before reset");
    check(aspem_machine_usb_reset(m, true, true) == ASPEM_USB_OK && (rd(0x8007c030) & 0x400) &&
              !(rd(usb + 0x184) & 0xc0),
          "reset while suspended wakes PHY and cancels idle");
    check(aspem_machine_usb_reset(m, false, true) == ASPEM_USB_OK, "release wake reset");
    check(aspem_machine_usb_idle(m, true) == ASPEM_USB_OK, "idle before detach");
    check(aspem_machine_set_usb_connected(m, false), "detach upstream host");
    check(aspem_machine_advance(m, 4000000) && rd(usb + 0x14c) == 0 && !(rd(usb + 0x184) & 0xc0),
          "detach cancels idle and SOF");
    check(aspem_machine_usb_idle(m, false) == ASPEM_USB_DISCONNECTED, "no resume after detach");
    check(aspem_machine_usb_in(m, 7, 1, data.data(), data.size(), &actual) ==
              ASPEM_USB_DISCONNECTED,
          "no host transfer after detach");
    check(aspem_machine_advance(m, 1000000), "sample detached cable");
    check((rd(usb + 0x1a4) & 0x1f00) == 0x1100, "B-session end on detach");
}

static void test_usb_pll_and_phy_clock() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "USB PLL fixture");
    auto* m = original.get();
    constexpr uint32_t clk = 0x80040000, dig = 0x8001c000, usb = 0x80080000, phy = 0x8007c000;
    const auto wr = [](AspemMachine* target, uint32_t address, uint32_t value) {
        check(aspem_machine_write(target, address, 4, value), "USB PLL register write");
    };
    const auto rd = [](AspemMachine* target, uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(target, address, 4, &value), "USB PLL register read");
        return value;
    };
    constexpr uint32_t timer_irq = 1u << 24;
    wr(m, phy + 0x38, 0xc0000000);
    wr(m, phy, 0);
    wr(m, dig + 8, 4);
    wr(m, usb + 0x80, 3);
    wr(m, usb + 0x84, 0xc0000000);
    wr(m, clk + 4, 0x50000);
    check(aspem_machine_advance(m, 4000), "partially locked PLL");
    Machine forked(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(forked), "PLL lock event fork");
    for (auto* target : {m, forked.get()}) {
        // No LOCK register read: the clock becomes ready from a scheduler event.
        check(aspem_machine_advance(target, 9999) && !(rd(target, usb + 0x144) & timer_irq),
              "USB timer cannot expire before lock plus four ticks");
        check(aspem_machine_advance(target, 1) && (rd(target, usb + 0x144) & timer_irq),
              "PLL lock autonomously starts USB clock");
        check(rd(target, clk + 0x10) & 0x80000000, "lock status after autonomous event");
    }
    forked.reset();

    wr(m, usb + 0x144, timer_irq);
    wr(m, usb + 0x84, 0xc0000000);
    check(aspem_machine_advance(m, 1500), "partial timer phase");
    wr(m, clk + 8, 1u << 18);
    wr(m, phy + 0x34, 1u << 30);
    wr(m, clk + 4, 1u << 18);
    check(aspem_machine_advance(m, 50000) && !(rd(m, usb + 0x144) & timer_irq),
          "PLL output alone cannot override a gated UTMI clock");
    wr(m, phy + 0x38, 1u << 30);
    check(aspem_machine_advance(m, 2499) && !(rd(m, usb + 0x144) & timer_irq),
          "UTMI gate retains fractional phase");
    check(aspem_machine_advance(m, 1) && (rd(m, usb + 0x144) & timer_irq),
          "UTMI ungate resumes exact timer deadline");

    check(aspem_machine_set_usb_connected(m, true), "attach USB PLL fixture");
    wr(m, usb + 0x140, 2);
    wr(m, usb + 0x1a8, 2);
    wr(m, usb + 0x140, 1);
    wr(m, usb + 0x158, 0x10000);
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_OK &&
              aspem_machine_usb_reset(m, false, false) == ASPEM_USB_OK,
          "full-speed reset with active source");
    const std::array<uint8_t, 8> setup{0, 5, 7, 0, 0, 0, 0, 0};
    wr(m, phy + 4, 1u << 18);
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_NAK,
          "powered-down FS receiver cannot admit traffic");
    wr(m, phy + 8, 1u << 18);
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_OK,
          "powered FS receiver admits traffic");
    wr(m, usb + 0x1ac, 1);
    wr(m, phy + 4, 0x6000); // unused TX power controls, not data path gates
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_OK,
          "unused PHY power bits do not suppress packets");

    wr(m, clk + 8, 1u << 16);
    check(!(rd(m, clk + 0x10) & 0x80000000), "PLL off clears lock");
    wr(m, clk + 4, 1u << 16);
    check(aspem_machine_advance(m, 9999) && !(rd(m, clk + 0x10) & 0x80000000),
          "power cycling restarts PLL lock deadline");
    check(aspem_machine_advance(m, 1) && (rd(m, clk + 0x10) & 0x80000000), "relocked PLL");
}

static void test_usb_controller_clock_gate() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine original(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(original), "USB clock fixture");
    auto* m = original.get();
    constexpr uint32_t dig = 0x8001c000, usb = 0x80080000, phy = 0x8007c000;
    const auto wr = [](AspemMachine* target, uint32_t address, uint32_t value) {
        check(aspem_machine_write(target, address, 4, value), "USB clock write");
    };
    const auto rd = [](AspemMachine* target, uint32_t address) {
        uint32_t value = 0;
        check(aspem_machine_read(target, address, 4, &value), "USB clock read");
        return value;
    };
    enable_usb_source(m);
    check(rd(m, dig) & 4, "USB controller clock gated at reset");
    wr(m, usb + 0x80, 3);
    wr(m, usb + 0x84, 0xc0000000);
    check(aspem_machine_advance(m, 10000) && !(rd(m, usb + 0x144) & 0x1000000),
          "clock-gated GPTIMER cannot expire");
    wr(m, dig + 8, 4);
    check(aspem_machine_advance(m, 1500), "partial GPTIMER clock");
    wr(m, dig + 4, 4);
    Machine forked(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(forked), "gated controller fork");
    for (auto* target : {m, forked.get()}) {
        check(aspem_machine_advance(target, 5000000) && !(rd(target, usb + 0x144) & 0x1000000),
              "GPTIMER phase held during gate");
        wr(target, dig + 8, 4);
        check(aspem_machine_advance(target, 2499) && !(rd(target, usb + 0x144) & 0x1000000),
              "GPTIMER deadline not early");
        check(aspem_machine_advance(target, 1) && (rd(target, usb + 0x144) & 0x1000000),
              "GPTIMER exact remaining phase after gate and fork");
    }
    forked.reset();

    check(aspem_machine_set_usb_connected(m, true), "USB clock host attached");
    wr(m, phy + 0x38, 0xc0000000);
    wr(m, phy + 0x34, 1u << 9);
    wr(m, usb + 0x140, 2);
    wr(m, usb + 0x1a8, 2);
    wr(m, usb + 0x140, 1);
    wr(m, usb + 0x158, 0x10000);
    check(aspem_machine_usb_reset(m, true, true) == ASPEM_USB_OK &&
              aspem_machine_usb_reset(m, false, true) == ASPEM_USB_OK,
          "clock fixture bus reset");
    wr(m, usb + 0x144, 0xffffffff);
    check(aspem_machine_advance(m, 25000), "partial microframe");
    wr(m, dig + 4, 4);
    const auto frame = rd(m, usb + 0x14c);
    const std::array<uint8_t, 8> setup{0, 5, 7, 0, 0, 0, 0, 0};
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_NAK,
          "gated controller cannot receive SETUP");
    check(aspem_machine_advance(m, 1000000) && rd(m, usb + 0x14c) == frame &&
              !(rd(m, usb + 0x144) & 0x80),
          "no frame advancement or SOF while gated");
    wr(m, dig + 8, 4);
    check(aspem_machine_advance(m, 99999) && rd(m, usb + 0x14c) == frame, "frame phase not early");
    check(aspem_machine_advance(m, 1) && rd(m, usb + 0x14c) == frame + 1, "frame phase resumes");

    check(aspem_machine_usb_idle(m, true) == ASPEM_USB_OK && aspem_machine_advance(m, 3000000) &&
              (rd(m, usb + 0x184) & 0x80),
          "device suspended before clock gate");
    wr(m, usb + 0x144, 0xffffffff);
    wr(m, dig + 4, 4);
    check(aspem_machine_usb_idle(m, false) == ASPEM_USB_OK && (rd(m, phy + 0x30) & 0x400) &&
              !(rd(m, usb + 0x144) & 4),
          "PHY observes resume without clocked PCI");
    check(aspem_machine_advance(m, 20000000) && (rd(m, usb + 0x184) & 0x80),
          "external resume interval finishes while controller is gated");
    wr(m, dig + 8, 4);
    check(!(rd(m, usb + 0x184) & 0xc0) && (rd(m, usb + 0x144) & 4),
          "controller consumes completed resume on ungate");

    wr(m, usb + 0x144, 0xffffffff);
    wr(m, phy + 0x38, 0x400);
    wr(m, dig + 4, 4);
    check(aspem_machine_usb_reset(m, true, true) == ASPEM_USB_OK && (rd(m, phy + 0x30) & 0x400) &&
              !(rd(m, usb + 0x144) & 0x40),
          "gated bus reset wakes PHY but not controller");
    wr(m, dig + 8, 4);
    check(rd(m, usb + 0x144) & 0x40, "controller observes still-asserted reset on ungate");
    check(aspem_machine_usb_reset(m, false, true) == ASPEM_USB_OK, "complete clocked reset");
}

static void test_usb_packets() {
    using Machine = std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)>;
    Machine a(aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(bool(a), "USB packet fixture");
    constexpr uint32_t usb = 0x80080000, qh = 0x10000;
    constexpr uint32_t rxqh = qh + 128, txqh = qh + 192;
    constexpr uint32_t rx = 0x12000, next = 0x12020, tx = 0x12040;
    constexpr uint32_t page0 = 0x13fe0, page1 = 0x17000, ep_in = 1u << 17;
    auto wr = [](AspemMachine* m, uint32_t addr, uint32_t value, unsigned width = 4) {
        check(aspem_machine_write(m, addr, width, value), "USB packet fixture write");
    };
    auto rd = [](AspemMachine* m, uint32_t addr, unsigned width = 4) {
        uint32_t value = 0;
        check(aspem_machine_read(m, addr, width, &value), "USB packet fixture read");
        return value;
    };
    auto* m = a.get();
    enable_usb_source(m);
    check(aspem_machine_write(m, 0x8001c008, 4, 4), "enable USB controller clock");
    check(aspem_machine_set_usb_connected(m, true), "USB packet host connected");
    wr(m, usb + 0x140, 2);
    wr(m, usb + 0x1a8, 2);
    wr(m, usb + 0x140, 1);
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_OK &&
              aspem_machine_usb_reset(m, false, false) == ASPEM_USB_OK,
          "USB packet reset");
    wr(m, usb + 0x158, qh);
    wr(m, usb + 0x1c4, 0x00880088);
    wr(m, usb + 0x148, 3);
    wr(m, usb + 0x144, 0xffffffff);
    auto descriptor = [&](uint32_t addr, uint32_t link, uint32_t size, uint32_t ptr) {
        wr(m, addr, link);
        wr(m, addr + 4, (size << 16) | 0x8080);
        wr(m, addr + 8, ptr);
        wr(m, addr + 12, page1);
        wr(m, addr + 28, 0xabadcafe);
    };
    wr(m, rxqh, 64u << 16);
    wr(m, rxqh + 0x24, 0x12345678);
    wr(m, rxqh + 8, rx);
    descriptor(rx, 1, 160, page0);
    descriptor(next, 1, 16, 0x18000);
    for (unsigned i = 0; i < 192; ++i)
        wr(m, i < 32 ? page0 + i : page1 + i - 32, 0xcc, 1);
    wr(m, usb + 0x1b0, 2);
    check(rd(m, rxqh + 0x24) == 0x12345678, "prime leaves reserved dQH word untouched");
    std::array<uint8_t, 64> packet{};
    for (unsigned i = 0; i < packet.size(); ++i)
        packet[i] = static_cast<uint8_t>(i + 1);
    size_t actual = 0;
    check(aspem_machine_usb_packet_out(m, 0, 1, packet.data(), packet.size(), &actual) ==
                  ASPEM_USB_OK &&
              actual == 64,
          "full OUT packet accepted");
    check(rd(m, rx + 4) == 0x00a08080 && rd(m, rxqh + 12) == 0x00608080 &&
              (rd(m, usb + 0x1b8) & 2) && !(rd(m, usb + 0x1bc) & 2),
          "full packet retains descriptor ownership and remaining count");
    for (unsigned i = 0; i < 64; ++i)
        check(rd(m, i < 32 ? page0 + i : page1 + i - 32, 1) == packet[i],
              "OUT packet crosses noncontiguous page pointers");
    check(rd(m, page1 + 32, 1) == 0xcc, "unreceived suffix unchanged");
    wr(m, rx, next); // append while the original descriptor is in progress
    wr(m, usb + 0x1b0, 2);
    check(rd(m, rxqh + 4) == rx && rd(m, rxqh + 12) == 0x00608080,
          "duplicate PRIME cannot replace active overlay");
    check(aspem_machine_usb_idle(m, true) == ASPEM_USB_OK && aspem_machine_advance(m, 3000000),
          "suspend with partial OUT");
    check(aspem_machine_usb_packet_out(m, 0, 1, packet.data(), 1, &actual) == ASPEM_USB_NAK &&
              actual == 0 && rd(m, rxqh + 12) == 0x00608080,
          "suspend preserves progress");
    Machine b(aspem_machine_fork(m), &aspem_machine_destroy);
    check(bool(b), "fork suspended partial OUT");
    for (unsigned branch = 0; branch < 2; ++branch) {
        AspemMachine* target = branch ? b.get() : m;
        check(aspem_machine_usb_idle(target, false) == ASPEM_USB_OK, "resume USB");
        check(aspem_machine_advance(target, 20000000), "USB resume interval");
        std::array<uint8_t, 7> short_packet{};
        short_packet.fill(branch ? 0x77 : 0x55);
        check(aspem_machine_usb_packet_out(target, 0, 1, short_packet.data(), short_packet.size(),
                                           &actual) == ASPEM_USB_OK &&
                  actual == 7,
              "short OUT retires active dTD");
        check(rd(target, rx + 4) == 0x00598000 && rd(target, rx) == next &&
                  rd(target, rx + 28) == 0xabadcafe && rd(target, rxqh + 4) == next &&
                  (rd(target, usb + 0x1bc) & 2) && (rd(target, usb + 0x1b8) & 2),
              "short completion preserves original link and follows appended dTD");
        for (unsigned i = 32; i < 39; ++i)
            check(rd(target, page1 + i, 1) == short_packet[0], "restored OUT data offset");
        check(rd(target, page1 + 39, 1) == 0xcc, "short OUT tail untouched");
    }
    check(rd(m, page1 + 32, 1) != rd(b.get(), page1 + 32, 1), "independent packet branches");
    b.reset();
    // Flush abandons the active descriptor without pretending it completed.
    wr(m, usb + 0x1bc, 2);
    wr(m, usb + 0x1b4, 2);
    check(!(rd(m, usb + 0x1b8) & 2) && rd(m, next + 4) == 0x00108080 && !(rd(m, usb + 0x1bc) & 2),
          "flush does not retire dTD");
    // Exact multiple of MPS: ZLT clear requires a separate ZLP ACK.
    wr(m, txqh, 64u << 16);
    wr(m, txqh + 8, tx);
    descriptor(tx, 1, 128, page0);
    wr(m, usb + 0x1b0, ep_in);
    check(aspem_machine_usb_packet_in(m, 0, 1, packet.data(), 63, &actual) ==
                  ASPEM_USB_BUFFER_SIZE &&
              rd(m, txqh + 12) == 0x00808080,
          "undersized host packet buffer preserves progress");
    check(aspem_machine_usb_packet_in(m, 0, 1, packet.data(), packet.size(), &actual) ==
                  ASPEM_USB_OK &&
              actual == 64 && packet[0] == 1 && packet[63] == 64,
          "first IN packet crosses pages");
    check(rd(m, tx + 4) == 0x00808080 && rd(m, txqh + 12) == 0x00408080,
          "partial IN remains active");
    check(aspem_machine_usb_packet_in(m, 0, 1, packet.data(), packet.size(), &actual) ==
                  ASPEM_USB_OK &&
              actual == 64 && packet[0] == 0x55 && packet[6] == 0x55 && packet[7] == 0xcc,
          "second IN uses saved offset");
    check(rd(m, txqh + 12) == 0x8080 && (rd(m, usb + 0x1b8) & ep_in) &&
              !(rd(m, usb + 0x1bc) & ep_in),
          "pending ZLP not yet complete");
    check(aspem_machine_usb_packet_in(m, 0, 1, nullptr, 0, &actual) == ASPEM_USB_OK &&
              actual == 0 && rd(m, tx + 4) == 0x8000 && (rd(m, usb + 0x1bc) & ep_in),
          "automatic zero-length termination retires descriptor");
    wr(m, usb + 0x1bc, ep_in);
    wr(m, txqh, (64u << 16) | (1u << 29));
    wr(m, txqh + 8, tx);
    descriptor(tx, 1, 64, page0);
    wr(m, usb + 0x1b0, ep_in);
    check(aspem_machine_usb_packet_in(m, 0, 1, packet.data(), packet.size(), &actual) ==
                  ASPEM_USB_OK &&
              actual == 64 && !(rd(m, usb + 0x1b8) & ep_in),
          "ZLT disables automatic ZLP");
    // Receive exactly a full packet with ZLT enabled and disabled.
    for (unsigned zlt = 0; zlt < 2; ++zlt) {
        wr(m, usb + 0x1bc, 2);
        wr(m, rxqh, (64u << 16) | (zlt << 29));
        wr(m, rxqh + 8, rx);
        descriptor(rx, 1, 64, page0);
        wr(m, usb + 0x1b0, 2);
        check(aspem_machine_usb_packet_out(m, 0, 1, packet.data(), 64, &actual) == ASPEM_USB_OK &&
                  actual == 64,
              "exact OUT maximum packet");
        if (!zlt) {
            check(rd(m, rxqh + 12) == 0x8080 && (rd(m, usb + 0x1b8) & 2) &&
                      !(rd(m, usb + 0x1bc) & 2),
                  "OUT awaits ZLP");
            check(aspem_machine_usb_packet_out(m, 0, 1, nullptr, 0, &actual) == ASPEM_USB_OK &&
                      actual == 0,
                  "OUT zero-length termination");
        }
        check(rd(m, rx + 4) == 0x8000 && !(rd(m, usb + 0x1b8) & 2) && (rd(m, usb + 0x1bc) & 2),
              "OUT completes with chosen ZLT policy");
    }
    // DMA buffer error across a page boundary: 32 bytes succeed before
    // the invalid page. The original token and overlay show error/residue.
    wr(m, usb + 0x1bc, 0xffffffff);
    wr(m, usb + 0x144, 0xffffffff);
    wr(m, txqh + 8, tx);
    descriptor(tx, 1, 64, page0);
    wr(m, tx + 12, 0xdead0000);
    wr(m, usb + 0x1b0, ep_in);
    check(aspem_machine_usb_packet_in(m, 0, 1, packet.data(), packet.size(), &actual) ==
                  ASPEM_USB_ERROR &&
              actual == 0,
          "invalid buffer page reports error");
    check(rd(m, tx + 4) == 0x00208060 && rd(m, txqh + 12) == 0x00208060 &&
              !(rd(m, usb + 0x1b8) & ep_in) && (rd(m, usb + 0x144) & 2) &&
              (rd(m, 0x80000040) & (1u << 11)),
          "dTD halt and buffer-error IRQ");
    wr(m, usb + 0x144, 2);
    check(!(rd(m, 0x80000040) & (1u << 11)), "acknowledge buffer error");
    // Long packet is a guest buffer error, unlike undersized host output
    // storage. Only bytes within the current dTD are admitted.
    wr(m, rxqh + 8, rx);
    descriptor(rx, 1, 5, 0x18000);
    wr(m, 0x18004, 0xcccccccc);
    wr(m, usb + 0x1b0, 2);
    check(aspem_machine_usb_packet_out(m, 0, 1, packet.data(), 8, &actual) == ASPEM_USB_ERROR &&
              actual == 0 && rd(m, rx + 4) == 0x8060 && rd(m, 0x18005, 1) == 0xcc &&
              !(rd(m, usb + 0x1b8) & 2),
          "long OUT faults without overwriting suffix");
    // PHY clock disable prevents packet acceptance while preserving
    // the currently primed dTD. A fresh SETUP aborts an old EP0 transfer.
    wr(m, usb + 0x144, 0xffffffff);
    wr(m, usb + 0x1bc, 0xffffffff);
    wr(m, qh, (64u << 16) | (1u << 29));
    wr(m, qh + 8, rx);
    descriptor(rx, 1, 128, page0);
    wr(m, usb + 0x1b0, 1);
    check(aspem_machine_usb_packet_out(m, 0, 0, packet.data(), 64, &actual) == ASPEM_USB_OK &&
              actual == 64,
          "partial EP0 OUT");
    wr(m, usb + 0x184, 1u << 23);
    check(aspem_machine_usb_packet_out(m, 0, 0, packet.data(), 64, &actual) == ASPEM_USB_NAK &&
              rd(m, qh + 12) == 0x00408080,
          "PHCD stops packet traffic without discarding progress");
    wr(m, usb + 0x184, 0);
    wr(m, usb + 0x154, (7u << 25) | (1u << 24));
    const std::array<uint8_t, 8> setup{0x80, 6, 0, 1, 0, 0, 18, 0};
    check(aspem_machine_usb_setup(m, 0, setup.data()) == ASPEM_USB_OK &&
              !(rd(m, usb + 0x1b8) & 1) && rd(m, usb + 0x154) == 0 && rd(m, usb + 0x1ac) == 1,
          "new SETUP aborts EP0 and staged address");
    check(rd(m, rx + 4) == 0x00808080 && !(rd(m, usb + 0x1bc) & 1),
          "SETUP does not invent old dTD completion");
    wr(m, usb + 0x1ac, 1);
    // Reset mid-transfer invalidates progress and all old endpoint claims.
    wr(m, usb + 0x144, 0xffffffff);
    wr(m, rxqh + 8, rx);
    descriptor(rx, 1, 128, page0);
    wr(m, usb + 0x1b0, 2);
    check(aspem_machine_usb_packet_out(m, 0, 1, packet.data(), 64, &actual) == ASPEM_USB_OK,
          "start a new partial transfer");
    check(aspem_machine_usb_reset(m, true, false) == ASPEM_USB_OK && !(rd(m, usb + 0x1b8) & 2) &&
              rd(m, usb + 0x1bc) == 0 && aspem_machine_usb_reset(m, false, false) == ASPEM_USB_OK,
          "bus reset aborts partial endpoint");
    wr(m, rxqh + 8, rx);
    descriptor(rx, 1, 4, 0x18000);
    wr(m, usb + 0x1b0, 2);
    check(aspem_machine_usb_packet_out(m, 0, 1, packet.data(), 4, &actual) == ASPEM_USB_OK &&
              actual == 4 && rd(m, 0x18000, 1) == packet[0],
          "new descriptor starts at offset zero after bus reset");
}
int main() {
    test_usb_pll_and_phy_clock();
    test_usb_controller_clock_gate();
    test_usb_packets();
    std::unique_ptr<AspemMachine, decltype(&aspem_machine_destroy)> machine(
        aspem_machine_create(nullptr), &aspem_machine_destroy);
    check(machine != nullptr, "machine creation");
    check(aspem_machine_devices(machine.get()) == 27, "27 peripheral instances");
    std::uint32_t value = 0;
    constexpr std::uint32_t usb_id_mask = 1u << 28;
    const auto check_usb_id = [&] {
        check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && (value & usb_id_mask),
              "USB B-connector ID pad is high");
    };
    check_usb_id();
    check(aspem_machine_input(machine.get(), 0x80018000, "pin", 60, false),
          "explicit external ID pad low");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && !(value & usb_id_mask),
          "manual pad input remains available");
    check(aspem_machine_set_usb_connected(machine.get(), true), "attach PC cable");
    check_usb_id();
    check(aspem_machine_set_usb_connected(machine.get(), false), "detach PC cable");
    check_usb_id();
    check(aspem_machine_write(machine.get(), 0x80018004, 4, 0x80000000),
          "PINCTRL reset with USB ID high");
    check_usb_id();
    check(aspem_machine_write(machine.get(), 0x80018008, 4, 0xc0000000), "release PINCTRL reset");
    check(aspem_machine_write(machine.get(), 0x1234, 4, 0x12345678), "SRAM write");
    check(aspem_machine_read(machine.get(), 0x81234, 4, &value) && value == 0x12345678,
          "SRAM alias");
    check(aspem_machine_read(machine.get(), 0x800c2000, 4, &value) && value == 0x80000c12,
          "DFLPT fixed entry");
    check(!aspem_machine_write(machine.get(), 0xffff0000, 4, 0), "ROM read-only");
    check(aspem_machine_nand_size(machine.get()) >= 128U * 1024U * 1024U, "NAND allocation");
    // MOV r0,#7; MOV r1,#8; MUL r2,r0,r1; MRC p15,0,r3,c0,c0,0; CLZ r4,r2; B .
    const std::array<std::uint8_t, 24> program{7,    0,    0xa0, 0xe3, 8,    0x10, 0xa0, 0xe3,
                                               0x90, 1,    2,    0xe0, 0x10, 0x3f, 0x10, 0xee,
                                               0x12, 0x4f, 0x6f, 0xe1, 0xfe, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(machine.get(), program.data(), program.size(), 0),
          "load program");
    check(aspem_machine_run(machine.get(), 5), "execute ARMv5");
    AspemArmState state{};
    aspem_machine_state(machine.get(), &state);
    check(state.registers[2] == 56, "ARM multiply");
    check(state.registers[3] == 0x41069265, "ARM926 identification");
    check(state.registers[4] == 26, "ARMv5 CLZ");
    check(aspem_machine_advance(machine.get(), 1000000), "clock advance");
    std::array<std::uint8_t, ASPEM_LCD_WIDTH * ASPEM_LCD_HEIGHT> frame{};
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()), "frame access");
    check(aspem_machine_key(machine.get(), 0, true), "key press");
    check(aspem_machine_key(machine.get(), 0, false), "key release");
    // Physical contacts are external to GPIO reset. A simultaneous key chord
    // affects the independent ON/C pin and the selected matrix column.
    check(!aspem_machine_key(machine.get(), 5, true), "reject unused matrix column");
    check(!aspem_machine_key(machine.get(), 81, true), "reject nonexistent ON/C neighbor");
    check(aspem_machine_key(machine.get(), 64, true), "hold shift");
    check(aspem_machine_key(machine.get(), 80, true), "hold ON/C");
    check(aspem_machine_read(machine.get(), 0x80018500, 4, &value) && (value & (1u << 14)),
          "ON/C is independent of matrix scan");
    check(aspem_machine_write(machine.get(), 0x80018604, 4, 1u << 20), "drive shift row low");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && !(value & (1u << 23)),
          "shift column low during scan");
    check(aspem_machine_write(machine.get(), 0x80018004, 4, 0x80000000), "PINCTRL soft reset");
    check(aspem_machine_read(machine.get(), 0x80018500, 4, &value) && (value & (1u << 14)),
          "external ON/C survives reset");
    check(aspem_machine_write(machine.get(), 0x80018008, 4, 0xc0000000), "ungate PINCTRL");
    check(aspem_machine_write(machine.get(), 0x80018604, 4, 1u << 20), "rescan held shift");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && !(value & (1u << 23)),
          "held shift survives reset");
    check(aspem_machine_key(machine.get(), 80, false), "release ON/C");
    check(aspem_machine_key(machine.get(), 64, false), "release shift");
    check(aspem_machine_read(machine.get(), 0x80018500, 4, &value) && !(value & (1u << 14)),
          "ON/C released");
    check(aspem_machine_read(machine.get(), 0x80018510, 4, &value) && (value & (1u << 23)),
          "shift released");
    // One physical cable transition feeds both external detection circuits.
    check(aspem_machine_write(machine.get(), 0x80044014, 4, 2), "enable power comparator");
    check(aspem_machine_write(machine.get(), 0x80044004, 4, 8), "enable VBUS IRQ");
    check(aspem_machine_write(machine.get(), 0x8007c038, 4, 0xc0000000), "enable USB PHY");
    check(aspem_machine_write(machine.get(), 0x8007c034, 4, 0x810), "enable PHY detect and IRQ");
    check(aspem_machine_set_usb_connected(machine.get(), true), "connect host cable");
    check(aspem_machine_read(machine.get(), 0x800440b0, 4, &value) && (value & 0x12) == 0x12,
          "VBUS voltage visible to POWER");
    check(aspem_machine_read(machine.get(), 0x8007c040, 4, &value) && (value & 0x40),
          "host presence visible to PHY");
    check(aspem_machine_read(machine.get(), 0x80000040, 4, &value) && (value & 0x1008) == 0x1008,
          "both peripheral IRQs reach ICOLL");
    check(aspem_machine_set_usb_connected(machine.get(), false), "disconnect host cable");
    check(aspem_machine_read(machine.get(), 0x800440b0, 4, &value) && !(value & 0x12),
          "POWER sees cable removed");
    check(aspem_machine_read(machine.get(), 0x8007c040, 4, &value) && !(value & 0x40),
          "PHY sees cable removed");
    // Battery is an external analog input. The guest's conversion, not the
    // host setting operation, updates LRADC and the POWER monitor.
    check(!aspem_machine_set_battery_adc(machine.get(), 4096), "reject invalid ADC code");
    check(aspem_machine_set_battery_adc(machine.get(), 2304), "set raw battery input");
    check(aspem_machine_read(machine.get(), 0x800500c0, 4, &value) && (value & 0x3ffff) == 2748,
          "no fabricated ADC conversion");
    check(aspem_machine_write(machine.get(), 0x80050000, 4, 0), "enable LRADC");
    check(aspem_machine_write(machine.get(), 0x80050130, 4, 1u << 20), "enable automatic monitor");
    check(aspem_machine_write(machine.get(), 0x80050000, 4, 1u << 7), "sample battery");
    check(aspem_machine_read(machine.get(), 0x800500c0, 4, &value) && (value & 0x3ffff) == 2304,
          "guest conversion observes external battery ADC");
    check(aspem_machine_read(machine.get(), 0x800440d0, 4, &value) &&
              ((value >> 16) & 0x3ff) == 130,
          "automatic conversion updates POWER monitor");
    // INT_WAIT alone cannot stop the processor. WFI gates it, and a
    // pending enabled ICOLL source wakes it even with ARM IRQ masked.
    const std::array<std::uint8_t, 16> wait_program{0,  0,    0xa0, 0xe3, 0x90, 0x0f, 0x07, 0xee,
                                                    42, 0x10, 0xa0, 0xe3, 0xfe, 0xff, 0xff, 0xea};
    check(aspem_machine_load_sram(machine.get(), wait_program.data(), wait_program.size(), 0),
          "load WFI program");
    check(aspem_machine_write(machine.get(), 0x80000028, 4, 0xc0010000), "enable ICOLL");
    check(aspem_machine_write(machine.get(), 0x80040024, 4, 0x1000), "permit CPU clock gating");
    check(aspem_machine_run(machine.get(), 1), "execute before WFI");
    aspem_machine_state(machine.get(), &state);
    check(state.registers[15] == 4 && !state.sleeping, "WAIT bit alone must not gate CPU");
    check(aspem_machine_run(machine.get(), 1), "execute WFI");
    aspem_machine_state(machine.get(), &state);
    check(state.registers[15] == 8 && state.sleeping, "WFI sleeps at next instruction");
    AspemActivity activity{};
    aspem_machine_activity(machine.get(), &activity);
    const auto gated_before = activity.gated_slots;
    check(!activity.clock_running, "clock gated after WFI");
    check(aspem_machine_run(machine.get(), 20), "advance gated CPU");
    aspem_machine_activity(machine.get(), &activity);
    check(activity.gated_slots == gated_before + 20, "gated slots counted");
    check(aspem_machine_write(machine.get(), 0x80000060, 4, 0xc), "assert enabled soft IRQ");
    check(aspem_machine_write(machine.get(), 0x80000068, 4, 8), "clear soft IRQ");
    check(aspem_machine_run(machine.get(), 1), "execute after wake and IRQ clear");
    aspem_machine_state(machine.get(), &state);
    check(state.registers[1] == 42 && !state.sleeping, "wake remains effective after IRQ clear");
    std::uint64_t dropped = 0;
    std::uint8_t byte = 0;
    check(aspem_machine_write(machine.get(), 0x80070000, 4, 'A'), "debug UART TX");
    check(aspem_machine_serial(machine.get(), 0, &byte, 1, &dropped) == 0,
          "capture observes TX completion, not enqueue");
    check(aspem_machine_advance(machine.get(), 1000000), "complete UART TX");
    check(aspem_machine_serial(machine.get(), 0, &byte, 1, &dropped) == 1 && byte == 'A' &&
              dropped == 0,
          "debug UART capture");
    // Display enable and panel sleep are independent. DDRAM survives sleep.
    auto command = [&](uint8_t cmd) {
        check(aspem_machine_write(machine.get(), 0x80030000, 4, 0x00030001), "panel command mode");
        check(aspem_machine_write(machine.get(), 0x800300b0, 1, cmd), "panel command");
    };
    check(aspem_machine_write(machine.get(), 0x80030008, 4, 0xc0000000), "ungate LCDIF");
    command(0x29);
    aspem_machine_activity(machine.get(), &activity);
    check(!activity.display_on, "display enable alone must not exit sleep");
    command(0x11);
    aspem_machine_activity(machine.get(), &activity);
    check(activity.display_on, "sleep out reveals enabled display");
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()) && frame[0] == 0,
          "visible panel contents");
    const auto data = [&](uint8_t value) {
        check(aspem_machine_write(machine.get(), 0x80030000, 4, 0x00070001) &&
                  aspem_machine_write(machine.get(), 0x800300b0, 1, value),
              "panel data");
    };
    command(0x3a);
    data(2);
    command(0x2c);
    for (unsigned i = 0; i < 86 * 8; i++)
        data(0);
    check(aspem_machine_annunciators(machine.get()) == 0, "white top rows have no segments");
    const auto drive = [&](uint8_t y, uint8_t x, uint8_t value) {
        command(0x2a);
        data(0);
        data(x);
        data(0);
        data(x);
        command(0x2b);
        data(0);
        data(y);
        data(0);
        data(y);
        command(0x2c);
        data(value);
    };
    drive(6, 6, 255);
    drive(0, 43, 255);
    drive(7, 84, 255);
    drive(7, 77, 255);
    const uint32_t active = ASPEM_ANN_LEFT | ASPEM_ANN_LOWER | ASPEM_ANN_BATTERY | ASPEM_ANN_BAR2;
    check(aspem_machine_annunciators(machine.get()) == active, "packed segment taps");
    command(0x10);
    check(aspem_machine_annunciators(machine.get()) == 0, "sleep blanks segments");
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()) && frame[0] == 255,
          "sleep blanks panel");
    command(0x11);
    check(aspem_machine_frame(machine.get(), frame.data(), frame.size()) && frame[0] == 0,
          "sleep retains DDRAM");
    check(aspem_machine_annunciators(machine.get()) == active, "wake restores segments");
    command(0x28);
    command(0x11);
    aspem_machine_activity(machine.get(), &activity);
    check(!activity.display_on, "sleep out does not override display off");
    command(0x29);
    command(0x01);
    aspem_machine_activity(machine.get(), &activity);
    check(!activity.display_on, "panel software reset enters sleep");
    // Split unlock followed by two 32-bit control writes is the stock PMU
    // shutdown transaction. An ordinary unkeyed write still has no effect.
    constexpr uint32_t reset = 0x800440e0;
    check(aspem_machine_write(machine.get(), reset, 4, 1), "unkeyed reset write");
    check(!aspem_machine_powered_off(machine.get()), "reject unkeyed shutdown");
    check(aspem_machine_write(machine.get(), reset + 2, 2, 0x3e76), "wrong key");
    check(aspem_machine_write(machine.get(), reset, 2, 1), "unkeyed halfword");
    check(!aspem_machine_powered_off(machine.get()), "reject wrong halfword key");
    check(aspem_machine_write(machine.get(), reset + 2, 2, 0x3e77), "unlock upper lane");
    check(aspem_machine_read(machine.get(), reset + 2, 2, &value) && value == 0,
          "unlock lane is write-only");
    check(aspem_machine_write(machine.get(), reset, 4, 2), "set PWD_OFF");
    check(!aspem_machine_powered_off(machine.get()), "PWD_OFF alone is not software shutdown");
    check(aspem_machine_key(machine.get(), 80, true), "hold ON/C during poweroff");
    check(aspem_machine_write(machine.get(), reset, 4, 3), "request software shutdown");
    check(aspem_machine_powered_off(machine.get()), "poweroff is not WFI");
    aspem_machine_state(machine.get(), &state);
    const auto stopped = state.instructions;
    const auto time_before_off = aspem_machine_time(machine.get());
    check(aspem_machine_run(machine.get(), 50000000), "advance one second while off");
    aspem_machine_state(machine.get(), &state);
    check(state.instructions == stopped, "powered off CPU executes no instructions");
    check(aspem_machine_time(machine.get()) == time_before_off + 1000000000,
          "virtual wall time advances while off");
    check(aspem_machine_key(machine.get(), 80, true), "held ON/C is not a wake edge");
    check(aspem_machine_powered_off(machine.get()), "held ON/C does not reboot");
    check(aspem_machine_key(machine.get(), 80, false), "release ON/C after shutdown");
    check(aspem_machine_load_sram(machine.get(), program.data(), program.size(), 0),
          "explicit boot restarts SRAM machine");
    check(!aspem_machine_powered_off(machine.get()), "explicit boot clears poweroff");
    test_usb_host(machine.get());
    machine.reset();
    test_usb_control_write_pacing();
    test_stock_reply();
    test_usb_device_frame_rollover();
    test_native_fork();
    test_timer_phase_fork();
    test_fixed_xtal_gates_fork();
    test_xbus_phase_fork();
    test_icoll_arbitration_fork();
    test_dma_deferred_completion_fork();
    test_dma_nand_lock_fork();
    test_gpmi_wait_clock_fork();
    test_rtc_copy_fork();
    test_rtc_seconds_power_fork();
    test_i2c_dma_request_fork();
    test_pwm_phase_fork();
    test_ocrom_backing();
    test_ecc4_codec();
    test_physical_nand();
    std::puts(
        "PASS: native SoC, SRAM mirror, DFLPT, ROM protection, ARM926, timer, LCD, USB and input");
}
