# Aspem integration roadmap

Baseline: Aspem `2c7cd46`, compared with Emu98 `fec3b1f` (2026-12-14).
The hardware target remains HP 39gII/STMP3770. Firmware versions are test
samples, not different CPU models. Keep the native core authoritative; no
network service, duplicate Python emulator, or physical-device dependency.

## Lessons from Emu98's development

| Reference commit (Emu98) | Adopt for Aspem |
| --- | --- |
| `d1d6d11`, `000fe0d` | Shared frontend session lifecycle; usable native Qt workbench with independent sessions. |
| `81e89a9`, `fe73075` | Portable snapshots and running-state forks before sophisticated automation; shared debugger and Agent protocol. |
| `1013b25`, `bbd1e33` | Guest-native virtual USB transfers on isolated working copies, with exact readback; do not mutate raw filesystem structures. |
| `efb87cf`, `2197acc`, `3b93e82` | One debugger for CPU conditions, data watchpoints, trace and dockable state inspection. |
| `f5fdf49`, `773e96e`, `86910c8` | Separate LCD, keyboard, resource library and layout/skin definitions, then refine native desktop UX. |

## Current gap and order of delivery

| Capability | Aspem baseline | Next integration target |
| --- | --- | --- |
| Boot and native session | CLI and Agent have verified private ROM/NAND boot; Qt only had the legacy loader | Shared `BootInputs` and `SessionControls` for CLI/Agent/Qt, real image configuration, bounded desktop execution, input release, fault handling and state inspection (this checkpoint). |
| Snapshot and fork | Native independent running-state forks and session-local checkpoints in Agent/Qt | Explicit versioned CPU/MMU, clock/event, SRAM/DRAM, peripheral, USB and NAND state codec; no pointers/host handles. Baseline digest checks, transactional load, exact continuation tests and independent forks. Expose to CLI/Agent and Qt together. |
| Agent ergonomics | Versioned JSONL, 26 methods including checkpoints and display digest | Add typed run-until reasons, batched key sequences, frame hashes/diffs, snapshot/fork and structured trace. Keep wall-clock-free guest execution and explicit budgets. |
| CPU debugger | PC breakpoints, step, read-only physical memory and shared ARM/Thumb preview with virtual fetch translation | Complete instruction coverage, conditional breakpoints, data watchpoints, bounded trace and register/MMIO inspection. One shared native debugger, not duplicated frontend logic. |
| USB/storage | Native firmware object transfers qualified, no public object API | Shared virtual HID object client and USB lifecycle, directory, import/export with readback; expose through the SDK, CLI and Qt. Do not claim arbitrary filesystem or object support. |
| Desktop | Basic native calculator UI | Stable calculator and developer layouts, persistent workspace resources, settings, screenshot capture, responsive rendering, independent sessions and native storage dialog. |
| Skin/resources | Built-in button grid | Native Qt/SVG skin format inspired by Emu98's final validated resource architecture. HP-specific geometry and legends; no copied CASIO artwork or unnecessary intermediate skin formats. |
| Source-level debugging | Not implemented | Research original HP language/runtime only after general CPU debugger and storage interfaces are reliable. No promise of parity with CASIO BASIC internals. |
| Release | Native Linux build/test infrastructure | Windows/Linux build and packaging, reproducible runtime assets, localization and real desktop acceptance. No bundled proprietary ROM/NAND. |

Snapshot completeness is the main technical dependency for reusable experiments,
transactional guest operations and isolation. Qt development can proceed in
parallel on the shared execution interface. Do not block useful desktop work on
skin artwork, packaging, or source-level debugging. Use synthetic inputs in CI;
use private owner-provided images separately for original firmware acceptance.

## First desktop checkpoint

The native desktop and Agent share boot/restart, execution budget, key mapping,
PC breakpoints, virtual cable and fault-latching semantics. The desktop opens
NAND, SB, SRAM or direct ROM inputs with an explicit OCROM, physical ECC4 format,
NAND hardware profile and CHIPID. The boot dialog's CHIPID defaults to revision
2 (`0x37b00002`), matching the qualified board; select the actual hardware
identity and NAND profile for other boards. Use a copy/export for guest storage
changes. Cold restart is not a graceful original-OS shutdown.

The initial UI deliberately uses native Qt buttons instead of an unfinished skin.
Run/pause/step, read-only physical memory, CPU state/PC breakpoints, LCD PNG and
NAND export are available. The Qt offscreen smoke test exercises the shared
session using a small synthetic ARM program, not a proprietary firmware image.
The roadmap is not a claim of full Emu98 parity or Windows packaging completion.

## Running-state checkpoint milestone

The native fork reconstructs an independent device graph and copies guest-owned
state and pending events, rather than copying host pointers or dumping native
structs to disk. Agent and Qt expose session-local create/list/restore/discard
operations with immutable retained checkpoints. The initial limit is two;
full-size NAND and RAM copies have a real host memory cost. Native tests cover
continuation across USB frame rollover and independent pending NAND program
operations. The next milestone is a portable, versioned snapshot codec with
validated import/export and independent live session management. Do not treat
an in-memory checkpoint as a portable state file.

## Bounded automation and independent desktop windows

The shared execution layer supports a validated bounded key sequence and
sampled display-change / PMU-off execution conditions, exposed via Agent v1.
The Qt File menu can fork a paused independent live window from the current
native state. Immutable boot inputs are shared; RAM, NAND, devices, execution
controls and breakpoints are independent. Host-held input is released before
forking, checkpoints are not recursively cloned, and the original window can
resume. The desktop permits three live windows; each retains at most two
in-process checkpoints. This is not a portable snapshot file or a multi-process
Agent session manager.

Security design references: Emu98 `fbaaa921` `docs/snapshot.md`,
`core/snapshot.cpp`, `frontend/qt/skin_zip.hpp`. Keep external data bounded and
explicitly decoded; validate it before replacing the running instance; refuse
implicit overwrite or archive extraction. These are observed source-level
practices, not results of Emu98's ongoing audit. Apply them before introducing
Aspem's persistent state format or skin packages. Native output now uses
exclusive creation, not a separate existence check and truncating stream.
Do not present an in-process state copy as a validated disk decoder.


## Instruction inspection and baseline identity

The Agent and Qt use the same bounded instruction preview, with explicit
physical/virtual address spaces and ARM/Thumb mode. The page-table walker
operates on a temporary CPU copy and a backing-only bus, so inspection never
advances time, alters live TLB state or triggers guest MMIO reads. The UI
follows the paused PC; unknown opcodes remain raw. The boot-input identity
uses a versioned SHA-256 encoding independent of source paths and host ABI.
This identity prepares the portable snapshot format without introducing an
untrusted native-struct deserializer. Persistent snapshots still require
explicit field codecs and validation for the full device inventory.


### Native object browsing checkpoint

The shared stock HID client lists objects and reads/exports exact Program source
on an independent fork. The public Agent and Qt desktop share these operations;
neither browsing nor export advances or commits the live machine. New Program
import stages changes on a fork, verifies catalog identities and exact source,
then commits the detached fork. Normal guest OFF is required to persist data;
instantaneous cold restart is not a substitute. Broader object support and
portable snapshot encoding remain unfinished; no raw native structs are written.

## Hardware fidelity as a parallel development track

Emu98's hardware review (`4aa187c`, `69b8072`, `87052c5`) illustrates the need
for exact nominal clock ratios, preserved timer phase, applied rather than
merely staged clock configuration, and explicit interrupt lifetimes. Apply
those principles to STMP3770, not SH-specific register values or OS-specific
workarounds. A working original OS alone does not establish hardware accuracy.

The first focused correction is the common fractional tick phase and TIMROT
read, IRQ-enable, and gate semantics. See the corresponding directed register
contracts and stock validation. Next review the applied PWM clock/pending
configuration, clock-tree propagation and gating, then DMA completion/IRQ
ordering, RTC and peripheral transfer timing. Test modeled register behavior
against the appropriate STMP3770 reference and distinguish synthetic contracts
from stock OS acceptance and physical observations. Keep checkpoint coverage
in sync with timing state. The CPU execution slot remains a 20 ns functional
scheduler unit; it is not an instruction-specific ARM926 hardware cycle model.
The existing desktop/Agent feature roadmap remains in scope.

PWM now applies both compare fields, commits clock/compare updates at
period boundaries (including maximum-length periods), and retains exact
nominal XTAL ratios and gate phase through forks. The CLKCTRL PWM clock gate
is wired to the device, not merely stored as a register. See the directed
PWM contracts and stock validation. Other CLKCTRL domain propagation,
interrupt collector and DMA timing still require targeted review; keep
silicon measurements separate from manual-derived model tests.


Fixed XTAL propagation now includes the PWM, TIMROT low-speed and DIGCTL
microsecond clock domains. The TIMROT nominal clock is 32 kHz per the detailed
STMP3770 clock tree; the rotary sample divider and nested-gate phase are
modeled and preserved in forks. Keep RTC oscillator assumptions separate.
Next review XBUS-derived rates (including TIMROT always-tick), applied clock
transitions, ICOLL arbitration/acknowledge lifetimes, and DMA completion.

TIMROT always-tick sources (SELECT 0xc–0xf) now receive the XBUS integer
divider from CLKCTRL. The native ptimer preserves a rational tick rate,
including non-integral Hertz, through reloads, divider changes, gates and
independent forks. The 32-kHz and external edge sources remain independent.
Clock-domain crossing latency, other APBX consumers and the XBUS BUSY
handshake still need separate qualification. Next prioritize ICOLL interrupt
arbitration/acknowledgement and DMA completion lifetimes.

ICOLL now advances vector arbitration by two HCLK periods on the native
event scheduler rather than publishing the selected vector immediately.
The holding register samples qualified raw inputs and software-forced
requests; the selected priority is retained until service entry. The
collector preserves partial arbitration and soft-reset timing under HCLK
changes, and its gated in-flight state is copied by native forks.
Next review APBH/APBX DMA WAIT4ENDCMD, freeze/ungate, semaphore and
completion IRQ sequencing against the same STMP3770 reference.

APBH/APBX now share one descriptor retirement path for immediate and
peripheral-END completion. A zero PHORE stops admission before the next
descriptor is fetched, even when that descriptor would not decrement it.
Global CLKGATE is independent of SFTRST, and block reset clears queued
descriptors and sticky interrupt status. Deferred END, semaphore, and
completion IRQ state survives an in-memory fork. Next qualify NANDLOCK
arbitration, bus-error routing, and transfer-level timing.

APBH's NAND sub-arbiter now grants one channel among 4–7 and retains
its grant through PHORE zero, clock gating and asynchronous END. An
unlocked final descriptor releases the grant at retirement; owner reset
also admits queued contenders. DEBUG1 exposes LOCK and a next-command
validity bit independent of the pointer value (including SRAM address 0).
Descriptor-fetch failures now latch AHB_ERROR_IRQ, without claiming a
completed transfer. The silicon manual documents aggregated bus errors
but does not identify a separate ICOLL vector in Table 38; the existing
per-channel wiring is not changed pending corroborating evidence.
