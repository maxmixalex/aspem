# Aspem integration roadmap

Current integration baseline: Aspem `c0827ea`, with shared CLI/Agent/Qt
portable state and USB PLL/PHY clock-domain integration. Historical Emu98 comparison:
`fec3b1f`. The hardware target remains HP 39gII/STMP3770. Firmware
versions are test samples, not different CPU models. Keep the native core
authoritative; no duplicate emulator or physical-device dependency.

## Delivery priorities

**Three concurrent development tracks:** hardware fidelity, core tooling
and product experience. Neither fidelity nor feature integration must
finish before the other progresses. Coordinate by actual dependencies,
keep the shared native core authoritative, and deliver useful changes
across tracks when feasible. Do not require cycle-accurate STMP3770
before continuing frontend work, or defer substantive hardware research
until the desktop is complete.

| Milestone | Current state | Completion target |
| --- | --- | --- |
| Shared debugger | Native PC breakpoints, masked register conditions, CPU data watchpoints, bounded actual instruction/exception capture, bounded step/run, physical backing reads, ARM/Thumb preview; Agent and Qt share execution policy | Broader register/peripheral inspection, DMA/bus observation, useful debugger UI; identical stop semantics across frontends. |
| Portable snapshots | Native forks, immutable in-memory checkpoints and launch-bound full-machine disk states shared by CLI, Agent and Qt; synthetic and Rev 17818 cross-process continuation, exact media deduplication | Further load/save performance, and optional session metadata. Preserve transactional restore. |
| Desktop and Agent | Qt persistent per-preset calculator/developer layouts, recent calculator configurations, native keypad feedback, debug docks, keyboard sequences, independent windows, checkpoints, bounded JSONL | Resource library, multi-instance management, one built-in HP 39gII panel and responsive workbench. Structured automation, no frontend-specific emulator. |
| Guest storage | Stock HID catalog, exact Program read/export and verified new Program import via independent forks | Expand confirmed object formats and management operations through the guest protocol; verify data across normal OFF/ON and export. |
| Release | Native core and Qt build/test infrastructure | Windows/Linux packages, localization, reproducible assets and original-firmware desktop acceptance; no proprietary images bundled. |

The debugger and original-firmware qualification are immediate priorities;
desktop work may proceed alongside them. Snapshot completeness, rather
than an indefinite hardware audit, is the dependency for durable state
experiments. A working new feature needs focused contracts and ordinary
regression coverage. Original-firmware acceptance is required when a
change materially affects boot, guest storage or USB, and before release.
The matching private Rev 17818 NAND/OCROM have been recovered and exercised
against the USB clock-domain candidate `c0827ea`. Keep proprietary inputs
outside the repository; require fresh original-firmware acceptance for
material guest-facing changes. CPU slots remain functional rather than cycle-exact.

## Lessons from Emu98's development

| Reference commit (Emu98) | Adopt for Aspem |
| --- | --- |
| `d1d6d11`, `000fe0d` | Shared frontend session lifecycle and independent native Qt workbench sessions. |
| `81e89a9`, `fe73075` | Portable snapshots and running-state forks, shared debugger and Agent protocol. |
| `1013b25`, `bbd1e33` | Guest-native virtual USB transfers on isolated copies, exact readback. |
| `efb87cf`, `2197acc`, `3b93e82` | Common debugger for conditions, watchpoints, trace and dockable inspection. |
| `f5fdf49`, `773e96e`, `86910c8` | Separate LCD, keyboard and native layout; retain a single built-in HP 39gII panel rather than a generalized skin engine. |

Source-level HP language debugging is subsequent research, not a
requirement for the general CPU debugger or initial desktop release.

## Shared conditional breakpoint milestone

Native execution now checks optional masked R0–R15/CPSR equality at a
virtual PC before the same runnable slot as a legacy breakpoint. A
nonmatching condition consumes the ordinary execution budget; it does not
stop, poll the host or perform MMIO. CLI's local Agent transport and Qt
use the shared typed breakpoint list. Existing Agent address-list methods
are compatible; a new details operation exposes the optional condition.
Checkpoints and live forks retain conditions, and cold restart clears
them. The Qt dialog offers unconditional or register-conditioned PC
breakpoints and shows the condition in the CPU panel. Data watchpoints,
arbitrary expressions and instruction tracing are not implemented here.

Clang 18 Release: all 280 Python tests, 13 Agent tests and 3 CTests
including the offscreen Qt smoke pass. No new physical or private-stock
acceptance is claimed for this debugger-only milestone.

## Parallel debugger and RTC checkpoint

Native CPU data watchpoints now match overlapping virtual or physical
data ranges and report the first successful transfer after its slot.
Agent returns a structured watchpoint stop and Qt provides a range
editor, removal, listing, and access details. Checkpoint/fork copies
the configuration; host inspection and instruction fetches do not
trigger it. In parallel, RTC digital reset, analog alarm comparison,
interrupt delivery and active copy transaction scheduling were revised
against Chapter 19. Both tracks have directed regression coverage.

The next core-tooling target remains portable snapshots and bounded
instruction tracing; desktop resources/layout and DMA/RTC/clock/MMU
research continue in parallel as feasible. Original matching private
firmware is still needed for new stock-system acceptance.

## Parallel instruction capture and RTC clock-source checkpoint

The native scheduler exposes actual fetched instruction records without
additional guest reads. Agent and Qt share a bounded 1024-entry capture
ring with independent start/stop/read/clear controls. Qt has a trace
dock that renders the latest 128 rows when paused, without continuously
disassembling the ring while running. Existing PC breakpoints and data
watchpoints remain active during capture.

RTC seconds now have a separate nominal 1 Hz timer, with source enable
and PMU power-domain behavior independent of the digital 1 kHz timer.
The optional crystal is idealized; oscillator presence and measured
frequency remain separate research questions.

Portable snapshots remain a full-device codec task, not a trace file
or a raw native-struct dump. Start with the architectural CPU/MMU and
scheduler state, extend to each device and NAND/backend state, then
qualify cross-process continuation before exposing a full-state file.
Desktop and hardware work need not wait for this completion.

## Parallel CPU component, I2C DMA and layout checkpoint

The CPU/MMU portion of the portable state format has an explicit
versioned little-endian codec with transactional decoding and an
independent continuation regression. See STATE-FORMAT.md. The CPU
component is not exposed as a complete calculator snapshot.
I2C now services APBX DMA by actual FIFO requests and retains
in-flight byte offsets through freeze, gate and fork. Other DMA
peripherals still require separate work. Qt offers a compact
calculator preset (debug docks hidden) and a developer workbench
preset (CPU/memory on the left, instructions/trace tabbed on the
right). A fork inherits the current native dock arrangement and can
switch layouts independently. Presets do not alter guest state; disk
persistence of window settings and skin/resource management remain
future work.

Next extend the state codec to the scheduler and devices; continue
hardware request/timing research and desktop resources in parallel.

## Parallel scheduler component, I2C local clock and persistent layouts

The scheduler now has an explicit component codec for timer deadlines,
rational rate and phase, power eligibility and tie ordering. It
preserves destination callback bindings and supports matching
realized SoC topology. See STATE-FORMAT.md; no full-machine file is
exposed yet. Extend the format to the machine/memory and device state
next.

The I2C local clock gate preserves in-flight byte and bus-free delays,
and CPU-started RUN or ungating can service a queued DMA request.
Timing remains at the existing nominal byte-event abstraction.

Qt remembers separate native dock arrangements for Calculator and
Developer workbench presets, plus the selected preset and main window
geometry. A reset-current-layout action restores the selected preset.
Fork windows inherit both presets but do not overwrite global window
preferences. The smoke test uses isolated QSettings and checks
roundtrip and corrupt-state fallback.

Clang 18 Release: 298 Python tests and 4 CTests (core, MMU, scheduler,
Qt). Continue device-state codecs, peripheral clock/request timing,
and desktop resource management in parallel.

## Parallel RAM/RTC components, UART DMA and recent calculators

RAM/DFLPT and RTC have canonical v1 codecs and an independent SoC
continuation test for an in-flight RTC copy. Remaining device state,
interrupt latches, NAND and an integrated baseline-bound snapshot
container are still required. UART TX/RX now use FIFO-paced requests
and exact timed loopback data rather than discarding/padding bytes.
UART receive timeout and physical host serial transport remain open.

The desktop records up to eight recent successful boot configurations
(image, matching OCROM, optional NAND, profile, format, CHIPID and entry).
Reopening still runs normal input validation; the settings hold paths
and options, not firmware contents. Primary-window history persists
locally; fork windows inherit it but do not overwrite global history.

**Single-model UI decision:** HP 39gII is the sole product family.
Use a built-in panel, native Qt controls/layout and common key mappings.
Do not introduce external skin schemas, loaders, catalogs, or a skin
manager. Keep board identity and firmware configurations independent
of presentation. The Emu98 resource-management concept remains useful
for boot configurations and live calculator instances, not skins.

## Parallel device-codec, SSP DMA and keypad checkpoint

The shared field codec covers ICOLL, CLKCTRL, TIMROT, PWM, PINCTRL,
UARTAPP and SSP (eight instances), reusing the same explicit fields
for native fork and portable encoding. The restored timer/device
group runs across pending arbitration, timer expiry, PWM edges
and a UART character event in a separately realized machine. The
full snapshot still requires the remaining device sections, machine
signals, NAND and an enclosing validated format.

SSP1/2 now participate in request-driven DMA, respecting the local
and source gates, DMA/data enables, direction and whole-word
transfer width. An unmatched descriptor suffix is not padded or
retired. This is still a transaction-level serial DATA model.

The single built-in Qt keypad now shows guest key state through
native button styling, supports Delete as a Del alias, and displays
host shortcuts as tooltips. Editing debugger fields releases host
held keys and avoids forwarding text/navigation shortcuts to the
guest. No skin format or loader is introduced.

## Peripheral-priority checkpoint

Prioritize substantive peripheral fidelity work. Desktop integration
can continue independently, but do not add UI features simply to keep
each track active every round. All 27 realized device instances now
have codecs, including GPMI's mutable controller-owned NAND bytes and
page buffer. APBH/APBX descriptor chains use bounded iterative dispatch
and preserve queued continuations through the scheduler. Independent
component tests cover DMA/I2C, LCDIF, USB and NAND program confirmation.

The remaining portable snapshot work is machine-level state, mutable
block backend, a baseline-bound container and cross-process continuation
including original firmware. Component coverage is not hardware
fidelity coverage. Focus remaining hardware work on peripheral request,
clock and termination semantics, and on representative original-system
operation when the private matching input becomes available.

## GPMI controller lifetime and clock checkpoint

GPMI wait timeouts count active input cycles, preserving phase across
gates and divider changes. DMA generations bind completion to the
correct descriptor after reset/reload. Controller WAIT and SFTRST are
separate from the external NAND command state, and the full DATA FIFO
is portable. These are tested with independent Ready/timeout fork
outcomes. Next model the NAND chip's own asynchronous read/program/
erase/reset operations and their interaction with controller waits.
Keep hardware and guest correctness ahead of new desktop features.

## Independent NAND array timing checkpoint

The Hynix and Samsung NAND profiles have independent deterministic
read/program/erase/reset intervals, Busy/Ready and status-poll behavior.
Array operations progress with GPMI gated, and DMA waits remain
controller-clock dependent. ECC uses the completed page register;
programmed/erased media changes at completion. Restoring an in-flight
program retains its exact remaining deadline. Interrupted mutations
use an atomic completion abstraction, not a silicon corruption model.

Continue with the remaining peripheral request and completion paths,
especially audio/LCDIF DMA and USB endpoint and power semantics.
Prioritize representative original firmware validation when matching
private inputs are available. Machine-level portable snapshot work
remains open; all peripheral instances have codecs.

## LCDIF and audio request checkpoint

AUDIOIN, AUDIOOUT, SPDIF and LCDIF use request-paced DMA.
Audio preserves FIFO occupancy and sample-event progress; DAC
priming, ADC collection, SPDIF drain and both word lengths are
tested. LCDIF respects direction, local gate and COUNT, including
exact panel readback and unmatched descriptor residue. Audio
conversion and drain latches are in the portable device components.
Analog output, upstream clocks, DMA throttle and video FIFO/stream
timing remain open. Continue USB endpoint and other peripheral
lifetime details, representative stock validation, and the
full-machine snapshot container. Desktop scope stays single-model.

## USB packet and endpoint lifetime checkpoint

Native packet IN/OUT supports partial dTDs, noncontiguous buffer pages,
short packets and bidirectional ZLT, alongside the existing descriptor
host API. Completion preserves original links/reserved data, recognizes
appended dTDs, and exposes buffer faults. Reset/flush/SETUP and PHCD
are exercised, including suspended partial-transfer fork continuation.
Device USB schema v2 retains the progress. The new API is not exposed
as a separate desktop feature. Continue USB clock/PHY and descriptor
overlay fidelity, remaining peripheral completion semantics, and
representative stock validation. The machine snapshot container
remains open.

## USB source and UTMI clock qualification

DIGCTL, PLL/EN_USB_CLKS and PHY UTMI gate now participate in USB
controller operation. PLL lock is a timed event independent of register
polling; low-power PHY wake stays separate. The native clock contracts
pass; original firmware must be requalified before claiming guest
USB compatibility. Continue with descriptor, DMA and peripheral
completion semantics and useful debugger/desktop improvements.

## Native snapshot and gradual product integration

The native full-machine state container now includes the CPU, RAM,
all peripheral instances, scheduler, machine latches and exact
mutable NAND backend. CLI --save-state and --restore-state use an
immutable launch identity envelope; resumed execution budgets are
relative to the restored state. The file is private and uncompressed,
with SHA-256 corruption detection. Keep session metadata and GUI
input-state coordination separate from guest machine state.

UARTAPP preserves the remaining character delay across local clock
gating and transmitter disable. Continue hardware correctness work,
but resume useful CLI/Agent and Qt functionality in parallel. Do not
introduce generalized skins or unrelated infrastructure.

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


## Exception capture and compact portable state

Agent and Qt now observe actual architectural exception entries, including
IRQ/FIQ-only slots, synchronous software exceptions and both abort vectors.
Mixed mode preserves instruction/exception ordering on the slot timeline;
capture is not guest state. ASPSNAP v2 eliminates exact duplicate NAND
media and implicit erased media without changing the SoC model epoch.
The old Rev 17818 v1 file restores and resaves with 138,412,032 fewer
bytes; independent old/new continuations agree on CPU state, LCD and
the complete captured exception sequence. Focus next on passive register
and peripheral inspection, data-access tracing and desktop resource
management, alongside actual hardware fidelity.


## Passive CPU, MMU and peripheral inspection

Agent and Qt share native read-only CPU banks, CP15, TLB, privilege-aware
translation preview and realized-device inventory. Eight initial
peripheral views provide 166 fields, including DMA channel progress,
USB clock sources, NAND operation counters and LCD panel state. The
remaining realized devices are listed without pretending to expose
unimplemented fields. A native test compares complete canonical
snapshots before and after inspecting all devices, CPU and translation.
The private Rev 17818 compact state restored with 54 valid TLB entries;
its PC translation matched instruction inspection, every device was
enumerated without changing the state or LCD, and execution continued
for a further million slots. Continue with full data-access capture,
broader peripheral views and desktop resource/instance management.


## CPU data access tracing

The native execution timeline now exposes each attempted load/store
helper operation, including alignment, translation and physical bus
failure stages, actual mapped PA, requested VA and width-masked value.
It supports up to 16 ordered transfers in one slot and places them
between the fetched instruction row and committed exception row.
Agent and Qt share data-only/full capture and byte-overlap filters by
virtual/physical address and direction. No additional guest memory
accesses are performed. Existing breakpoint, watchpoint and instruction/
exception capture semantics are preserved. DMA, page-walk traffic and
wire-level transactions remain separate future observation domains.
