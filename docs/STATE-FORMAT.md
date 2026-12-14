# Portable state components

## CPU/MMU component v1

The native ARM API now exposes `aspem_arm_state_size`,
`aspem_arm_save_state` and `aspem_arm_load_state`. The v1 component is
exactly 1424 bytes; all scalar fields are explicit little-endian
integers. This is a CPU/MMU component, **not a complete machine file**.
The caller must retain the matching memory, device and scheduler state
and use a completed host-call boundary. Do not load the CPU component
alone into a live calculator.

| Offset | Contents |
| ---: | --- |
| 0 | 8-byte magic ASPCPU followed by two zero bytes |
| 8 | uint32 version (1) |
| 12 | uint32 total size (1424) |
| 16 | 16 architectural registers, CPSR, user/FIQ bank registers, other banked SP/LR and SPSRs |
| 192 | CP15 control, TTB, domain, DFSR, IFSR, FAR, PID, next PC |
| 224 | uint64 instruction and exception counters |
| 240 | bit flags: sleep, data abort, prefetch abort, IRQ, FIQ |
| 244 | CPU stop status, PC, instruction, address and detail |
| 264 | TLB lockdown and replacement cursor |
| 272 | 72 TLB entries (16 bytes each): virtual base, physical base, mask and flags |

The last word of each TLB entry contains AP in bits 1:0, domain in
bits 5:2, valid in bit 6 and preserved in bit 7. The decoder validates
size, version, mode, flag fields, stop enum, replacement cursor, and
valid TLB entries before replacing destination architectural state.
The destination bus bindings are retained and host TLB lookup hints
are discarded. Neither native structs nor host pointers are persisted.

The independent CPU test preserves banked state, a locked translation
with a subsequently changed page table, and fault/sleep state. It
also rejects malformed components without mutating the destination,
then loads a saved running CPU and demonstrates identical canonical
state after continuing actual guest instructions in both instances.
A full snapshot container, device codecs, memory and NAND
sections, baseline binding and cross-process machine restore remain
to be implemented.

## Scheduler component v1

The internal platform API provides `native_scheduler_state_size`,
`native_scheduler_save`, and `native_scheduler_load`. This component
requires an identical realized timer topology and matching CPU, memory
and peripheral state. It is not an independently loadable machine
snapshot or a promise of compatibility across different model builds.

All fields are little-endian. The 56-byte header contains the magic
ASPSCH followed by two zero bytes, uint32 version (1), uint32 component
size, uint32 ordinary timer count, uint32 periodic timer count, uint64
virtual time in ns, uint64 scheduler slots, uint64 gated slots,
uint32 flags and uint32 reserved zero. Flags bits 0 through 4 are
powered off, timer fault, power-on pending, power-off pending and reset
pending.

Each ordinary timer record is 16 bytes: uint64 deadline, uint32 flags
(armed bit 0, always-on bit 1), uint32 timer-list ordinal. Each periodic
timer record is 48 bytes: uint32 linked timer ordinal, uint32 policy
(with running in bit 31 and oneshot in bit 30), uint64 count, limit,
started timestamp and fractional phase, uint32 frequency numerator
and uint32 rate divisor. Allocation/list order retains the existing
scheduler tie-break order. There are no serialized callback addresses,
opaque pointers, owner pointers or linked-list pointers.

Decode validates the component size, version, counts, ordinal mapping,
always-on properties, timer policies, scalar flags and rational phase.
An armed periodic timer's encoded deadline must match its encoded
phase/rate/count. A dormant non-always-on timer may retain an earlier
deadline while the SoC is off. Only after validation does the decoder
commit state and recompute the next eligible deadline; it does not
dispatch callbacks. The topology mapping is valid for the same model
realization; a future container must bind it to a compatible model
identity and coordinated device codecs. No portable cross-version
timer identity is established by this component alone.

The dedicated native scheduler test uses independent callback contexts,
equal-deadline ordering, a rational 1.5 MHz clock, partial-phase gate
and resume, malformed input rejection and powered-down deadlines. A
realized SoC test compares the encoded scheduler and RTC callback
progress after loading the component into an independent fork with
matching CPU and peripheral states. This qualifies the scheduler
component, not cross-process full-machine restore.

## RAM / DFLPT component v1

The internal platform API `native_memory_state_size`, `native_memory_save`
and `native_memory_load` encodes mutable physical backing memory, not ROM
or NAND. The 64-byte little-endian header contains the eight-byte ASPMEM
magic, version (1), total size, SRAM size, DRAM size, eight DFLPT MPTE
words, the DFLPT PTE 2048 word, and a reserved zero word. The header is
followed by exactly the SRAM bytes and DRAM bytes in physical order.
Loading requires the destination's realized sizes to match. Size/header
validation precedes mutation; CPU, ROM, devices and NAND remain separate.

## RTC component v1

The internal RTC state codec is a 128-byte little-endian component:
eight-byte ASPRTC magic, uint32 version (1), uint32 size, then 28
uint32 fields in canonical order: six digital control/status/counter
registers (CTRL, STAT, MILLISECONDS, SECONDS, ALARM, WATCHDOG), PERSISTENT0
through PERSISTENT5, DEBUG and VERSION, analog seconds and alarm,
six analog persistent registers, flags, off-millisecond counter,
millisecond resolution phase, copy-to-shadow bitmap, copy-to-analog
bitmap, and current copy register index. Flags bits 0..3 are analog
initialized, power-off, alarm match and active copy direction (shadow).
Timer deadlines are in the scheduler component; interrupt-controller
input latches need coordinated device restoration. The RTC loader
does not fire callbacks.

The component regression realizes two independent machines with matching
memory sizes. It restores RAM, DFLPT, RTC and scheduler state in the
second one, rejects malformed headers and invalid RTC indices, and
compares the continued in-flight RTC copy at its original deadline.
This is a component continuation test, not full machine restore.

## Shared portable device component v1

Seven device types (eight realized instances) now declare their mutable
guest fields once: ICOLL, CLKCTRL, TIMROT, PWM, PINCTRL, UARTAPP and SSP1/2.
The same field lists implement native fork and portable encoding. Callback
registration counts, timer objects, device links, DMA channel wiring and
host pointers are realization state rather than serialized guest data.

The component starts with a 32-byte little-endian header: eight-byte
ASPDEV magic, uint32 container version (1), total size, MMIO base,
device schema version (1), field declaration count, and input bank count.
The payload encodes fields in their declared order, arrays in element
order, with explicit 8/16/32/64-bit little-endian integers and single-byte
Boolean flags. Each input bank is then encoded as its uint32 input count
and one byte per latched input level. The schema and declaration order
are defined in the corresponding device source. There is no struct
padding, allocation address, or host callback in the format.

The decoder requires a compatible realized destination, validates the
header, sizes, Boolean/input-bank values and device-specific bounds
before committing, and does not dispatch edge-sensitive callbacks.
Clock-divider, FIFO cursor/count, ICOLL level/vector and rotary fields
receive additional validation. Device deadlines remain in the scheduler
component. The enclosing future snapshot must also restore the machine
IRQ latches, remaining devices and CPU/memory/NAND state together.

The independent SoC regression loads the eight device components plus
RTC and scheduler state into a separately realized machine. It checks
canonical roundtrip, corrupt-header rejection, input-level validation,
the shared fork field set, and actual continuation of a gated ICOLL
arbitration, TIMROT expiry, a staged PWM period/edge and an in-flight
UART byte, with both SSP instances independently preserved.
The component API is internal; no whole-machine snapshot file is
exposed yet.

## Complete peripheral component coverage (same model build)

All 27 realized device instances now have internal state codecs. The
25 fixed-field instances use ASPDEV; RTC retains its explicit ASPRTC
component, and GPMI uses ASPDEV with two dynamic byte regions. The fixed
field set now includes APBH/APBX DMA residue, loaded descriptors and
pending continuation mask; I2C FIFO, gate delays, bus/EEPROM; LCDIF panel
command/cursor and DDRAM; USB controller and PHY; PMU, LRADC, DIGCTL,
DCP, OCOTP, UARTDBG, BCH, AUDIO ADC/DAC, SPDIF and DRI.

GPMI's scalar fields are followed by its input-bank data and two
length-prefixed byte regions (uint32 little-endian length, then bytes):
controller-owned NAND storage and pending page buffer. Their sizes must
match the destination allocations. Decode validates geometry, layout,
NAND profile, backend presence, addressable wait state and byte-region
lengths before copying anything. Pointers, timer contexts and callback
registrations remain realized host state. Native fork shares the same
field and region declarations. The machine-owned mutable block backend
is separate from the controller's media cache; an enclosing full
snapshot must restore both, along with machine signals, boot identity,
serial capture, memory, CPU, scheduler and frontend metadata.

The DMA continuation timers are allocated in each realized controller;
their deadlines are encoded by the scheduler. The pending-channel mask
is device state. Dispatch reentrancy guards and temporary transfer
buffers are not persistent.

The component tests restore independent SoCs: 25 fixed-field device
instances, an actual frozen I2C DMA operation including EEPROM state,
a partially consumed LCDIF DDRAM read, and the next USB high-speed
microframe. A separate GPMI test saves a programmed NAND page and an
unconfirmed page, rejects invalid geometry and media length, then
commits and reads back the pending page through the guest interface.
No whole-machine or cross-process snapshot file is exposed yet.
## DMA/GPMI component schema v2

DMA descriptors now include a 64-bit generation and GPMI wait records
retain their associated DMA generation. The corresponding schemas
are version 2. GPMI's four fixed-nanosecond wait deadlines have been
replaced by cycle counters; the scheduler component contains their
phase, remaining cycles and rate. The GPMI validator uses the actual
64-byte DATA FIFO capacity. The new timer topology requires a matching
realization; old component/scheduler combinations cannot be loaded.

## GPMI component schema v3

The GPMI component includes the active NAND operation enum, status-read
selection and completed-page-register validity. The independent NAND
array timer is part of the realized scheduler topology. A restored
in-flight program needs both the media/page-buffer component and the
matching scheduler component; its operation must not be reissued or
committed during decoding. An independent component regression verifies
an exact in-progress program deadline and independently committed page.
This changes the GPMI component schema to version 3 and changes scheduler
topology. DMA stays at schema version 2. Old mismatched components must
be rejected; no full snapshot container is exposed yet.

## Audio component schema v2

AUDIOOUT includes the initial conversion-start latch; AUDIOIN includes
the active FIFO-drain request latch. SPDIF includes its consecutive
empty-frame counter. These guest fields are shared by fork and state
encoding; DMA connections remain realized host links. Frame deadlines
remain in the scheduler. All three schemas are version 2.

## USB component schema v2

The USB state component adds ten uint32 active dTD byte offsets (one
per realized endpoint direction). The native overlay and original
descriptors remain in guest RAM. Packet progress is bounded by the
dTD length field; a nonzero offset requires an active endpoint.
Reset, flush and accepted EP0 SETUP discard the affected progress;
suspend preserves it. Restore requires matching memory, device and
scheduler state. Native fork is tested during a partially received
packet sequence with the bus suspended. This is not yet an exported
full-machine snapshot format.

## Full machine snapshot v1

The native API `aspem_machine_snapshot_size`, `aspem_machine_snapshot_save`
and `aspem_machine_snapshot_restore` assemble all device components,
CPU/MMU, RAM/DFLPT, scheduler, boot state, signal latches, serial capture,
OCROM and the exact mutable NAND block backend. Restore realizes an
independent machine and does not execute boot code or dispatch callbacks
during decoding. All components must match the current model/schema.

The ASPSNAP container starts with an 80-byte little-endian header:
eight-byte magic, uint32 version, total byte length, model epoch, device
count, DRAM length, NAND backend length, profile ID, physical ECC4 flag,
OCROM length and metadata length, followed by a 32-byte SHA-256 digest
over the first 48 header bytes and the payload. The payload contains
the NAND backend, 240-byte machine metadata, optional OCROM, used
serial capture bytes, and length-prefixed CPU, memory, scheduler and
27 device records in realization order. Device records are keyed by
MMIO base; RTC uses its separate codec. All lengths are bounded and
the digest is verified before realization. This is a local trusted
snapshot format, not a parser for arbitrary untrusted images, and the
digest detects corruption rather than providing authentication.

The CLI ASPFILE1 envelope prefixes the native container with the
64-character immutable launch-identity digest. The same boot image,
NAND/OCROM inputs and launch settings are required on restore. The
machine state itself includes private RAM, NAND and OCROM contents.
Files are uncompressed. In v1, controller storage and its
block backend are both retained (see the v2 compact encoding below). State output is an exclusive new
file and never overwrites an existing image. A failed restore does
not replace a running machine. Session/Qt debugger metadata and
portable state compatibility across incompatible model revisions
are not yet supported by this file workflow.


## USB component schema v3

USB v3 additionally stores the controller clock gate, pending external
bus-transition completion, and physical upstream reset level and speed.
Controller timer rates and remaining fractional phases remain in the
scheduler component. DIGCTL clock callback wiring is realized host
topology, not serialized. Older USB component versions cannot be restored
into this schema.


## USB component schema v4 and machine model epoch 2

USB v4 stores the three independently applied source/local clock gates
in addition to the effective gate. CLKCTRL v2 retains the existing
registers and lock deadline; a new realized scheduler timer completes
PLL acquisition without register polling. Model epoch 2 rejects older
full-machine snapshots whose timer topology does not include this event.
The callback bindings are reconstructed, not serialized.


## Full machine snapshot v2: exact NAND blob references

The ASPSNAP container version is now 2; model epoch stays 2. Its 80-byte
header, digest coverage, section order and ASPFILE1 launch-identity
envelope are unchanged. Same-epoch v1 files remain readable.
Only the GPMI section can use the compact device-record encodings.
Its first blob length is still explicit, but encoding 2 omits the first
blob payload and references the corresponding prefix of the authenticated
machine NAND backend. Encoding 3 omits an entirely erased (0xff) first
blob in a machine without a NAND backend. Save checks exact byte equality
before either omission; if data differs, ordinary encoding 1 retains both
copies. The page buffer, registers, pending NAND operation and scheduler
are still serialized independently. Restore checks geometry, record lengths
and encoding, then copies or fills the independently allocated controller
storage. The standalone ASPDEV codec and device schema versions are not
changed; no pointer or host file reference is serialized.

The previous real Rev 17818 state (277,462,362 bytes including its
ASPFILE1 envelope) resaves to 139,050,330 bytes without changing guest state.
A synthetic erased-NAND state is less than 1 MiB. Nonidentical copies
are deliberately not deduplicated.
