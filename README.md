# Aspem

An independent HP 39gII graphing-calculator emulator, derived from the
STMP3770 hardware models of EmuGII and Aspex and the Orchard ARM interpreter.
This native development candidate does not require QEMU, its headers, or its
runtime. The old reference model remains available on the archived pre-native branch.

[Desktop guide](docs/DESKTOP.md) · [Python SDK and JSONL](docs/AGENT-API.md) · [Stock firmware evidence](docs/STOCK-VALIDATION.md) · [中文快速入门](README.zh-CN.md)

## Desktop and package checks

The current candidate supports named calculators, independent windows,
LCD palettes, machine states and a shared ARM/Thumb debugger. Program
source can be searched, edited and imported under a new name through
the original OS. Use `--programs` for the Rev 17818 guest debugger, live HOME and local real
variables, statement stepping and run-to-statement. From an empty HOME
entry, store signed integers in A–Z through the original keyboard.
Check [package acceptance](docs/ACCEPTANCE.md) before relying on a build.

## Build

Install a C17/C++20 compiler (Clang 18 is the local reference), CMake, Ninja,
OpenSSL development headers and Qt 6 Widgets. Python 3.11+ is used for build
commands and peripheral regression tests.

    python -m pip install --group dev
    python build.py build
    python build.py test

The desktop executable is build/native/aspem-qt. The native CLI is
build/native/aspem-cli. For a headless build use --headless.
The desktop opens explicitly selected SRAM, boot-ROM, SB or NAND images and
displays the modeled LCD and keyboard. The host input files are not modified.
Export virtual NAND to a new file when needed.

    build/native/aspem-cli --sram program.bin 10000 frame.pgm
    build/native/aspem-cli --help
    build/native/aspem-cli --sb original.sb 100000000 --json --frame boot.pgm

The CLI accepts an explicitly selected NAND image and NAND/chip profile, reports
boot progress and CPU stop state, and never overwrites an input image. The JSON
report distinguishes executed guest instructions from requested functional
execution slots. A completed budget does not establish that the OS is ready.
`--ocrom FILE` attaches a separately supplied 64 KiB mask ROM for memory
accesses during functional boot; `--rom FILE` starts at the ROM reset vector.
Unbacked OCROM accesses are reported as a CLI failure. Hardware-accurate
CHIPID byte lanes and private matching OCROM backing are now qualified with
the original Rev 17818 NAND. Supply the matching mask ROM when the stock OS
uses the hardware page tables. `--usb-enumerate-at SLOT` probes the normal
USB device after timed guest input rather than the cold boot device.
See docs/STOCK-VALIDATION.md for the current original-firmware evidence.

No HP firmware, ROM dump or proprietary user data is distributed.

## Native model

- ARM/Thumb interpreter adapted from Orchard's MIT source, with ARMv5TE
  extensions and functional CP15/MMU/TLB.
- Native memory bus, deterministic event queue, IRQ/FIQ and 27 STMP3770
  peripheral instances.
- NAND data/OOB model, SRAM, DMA, LCD, GPIO, UART, RTC, power, USB device
  controller and DCP. The model currently uses OpenSSL's cryptographic provider.
- C17 hardware core and C++20 Qt6/CLI frontends.
- Original hardware contracts exercise the native C ABI directly.

This is a development candidate, not a claim of full original-OS compatibility.
The functional SB loader validates original SB1.1 image integrity under the
modeled reset configuration and executes bounded guest CALL/JUMP operations.
It is not a hardware secure-boot implementation. Exact ARM926 cache/MMU corner cases,
Jazelle, execution of the original mask ROM, arbitrary stock applications,
ECC8 NAND, arbitrary USB object formats, sound/serial host transport and DMA tracing
remain unqualified or unimplemented. Original Rev 17818 HOME, power-cycle
persistence, physical ECC4 NAND, both cold and normal-OS USB enumeration,
suspend/resume, sustained HID object transfer and exact 16 KiB Program
readback after reconnect and power cycle have been verified against
a private matching NAND/OCROM pair; see
docs/STOCK-VALIDATION.md for the exact scope. Model instruction time is functional,
not cycle-accurate. See the [desktop guide](docs/DESKTOP.md) for the calculator and developer layouts. See docs/DEVELOPMENT.md and LICENSES.md.

## Workbench shortcuts

Ctrl+P toggles execution, Ctrl+T steps and Ctrl+R cold-restarts. Ctrl+S
saves and Ctrl+L loads a state. Ctrl+Shift+N clones the session. The
**View → Layouts** menu switches between the calculator, developer tools
and program debugger. The faceplate embeds Jost Regular and Bold.

## Agent CLI

The optional standard-library Python 3.11+ SDK exposes persistent, deterministic
native sessions through versioned JSONL. See [Agent API](docs/AGENT-API.md)
for discovery, input, display capture, memory observation, PC breakpoints,
virtual USB cable control, and the precise execution-budget contract.
Masked register conditions and CPU data watchpoints are available. Stock HID
catalog and Program read/export/import use independent native forks.
Agent and Qt share bounded instruction, architectural exception, mixed and CPU data access tracing.
The shared system inspector exposes ARM register banks, CP15, cached TLB
entries, permission-aware virtual translation and passive peripheral diagnostics. The native
CPU/MMU, scheduler, RAM/DFLPT and all 27 peripheral instance codecs are
implemented, including GPMI media and page-buffer state. The machine-level
container supports portable full-state snapshots.

## Desktop integration

Open a virtual calculator in the Qt6 frontend, selecting the owned boot image,
matching OCROM, NAND hardware/format and CHIPID. The desktop shares the native
Agent execution policy, with run/pause/step, CPU and memory inspection, PC
breakpoints, data watchpoints, and virtual USB cable control. See [integration roadmap](docs/ROADMAP.md)
for the staged Emu98 parity plan. The desktop targets one
built-in HP 39gII panel, not a multi-model skin engine.
The object browser and new-Program import use the shared stock HID client.
Calculator and Developer workbench layouts retain separate dock arrangements
through QSettings, with a reset-current-layout action. Recent calculators
retain successful boot configurations locally (paths and settings only).
The built-in keypad displays guest key holds and host shortcuts, and
editing debugger fields does not feed host keys into the calculator.

In-memory running-state checkpoints are available in the Agent SDK and Qt
workbench, with repeatable restore and raw LCD SHA-256 observations. See
[Agent API](docs/AGENT-API.md). Use Ctrl+N for an independent window or Ctrl+Shift+L to save and reopen named launch settings.

### Portable machine state (CLI)

Save a private state file at the end of a successful bounded run and
continue in another process with the same launch inputs:

```sh
aspem-cli --sram program.bin 101 --save-state run.aspstate
aspem-cli --sram program.bin 99 --restore-state run.aspstate --json
```

The output is a new, uncompressed file containing RAM, NAND and OCROM.
Identical NAND media is stored only once; fully erased unbacked NAND is implicit.
The v2 container also reads v1 files with the same model epoch.
Keep it private; a digest detects corruption, not authenticity. It is
intended for the same compatible model build. The resumed step budget
counts additional slots. In-process checkpoints also remain available.

### Interactive portable state

The CLI, Agent SDK and Qt desktop share the same private `.aspstate` format.
Use `snapshot.save` / `snapshot.restore`, or start `Calculator` with
`restore_state=...`. The JSONL entry point accepts `--restore-state FILE`.
Qt offers File → Save machine state / Restore machine state
for the loaded calculator. See [Agent API](docs/AGENT-API.md) for restore semantics.
