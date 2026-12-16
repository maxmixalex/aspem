# Aspem Agent API v1

Aspem's local agent interface runs one persistent native virtual HP 39gII per
session. It never opens a physical calculator or a network listener. All guest
state belongs to `aspem-cli`; the optional Python 3.11+ adapter uses only the
standard library. The caller supplies their own images. The existing one-shot
CLI is unchanged.

## Desktop-compatible workflow

The raw Rev 17818 Hynix preset selects the same profile, ECC4 format and
CHIPID as the desktop preset. Other images keep their explicit configuration.
Start `aspem-cli Rev17818.bin --rev17818 --ocrom ocrom.bin --replay -`
or pass a UTF-8 command file instead of the dash. The same preset is
available as `python -m aspem_agent --nand Rev17818.bin --ocrom ocrom.bin --rev17818`.

```python
from aspem_agent import Calculator

with Calculator.rev17818("Rev17818.bin", ocrom="ocrom.bin") as calc:
    calc.boot()
    for key in ("home", "2", "+", "3", "enter"):
        calc.tap(key, 10_000_000, 25_000_000)
    calc.run(cycles=50_000_000)
    calc.save_state("home.aspstate")
    calc.step()
    calc.load_state("home.aspstate")
    print(calc.info(), calc.status())
    calc.screenshot("home.png")
```

The command-driven `--agent-session` waits for `capabilities` or another
command and answers each line with an ok/result or ok/error object.
The original `--session` still emits its greeting. Replay prints a JSON
result per command and stops on the first error with its line number.
Blank lines and full-line # comments are allowed in replays. A final
command without a newline also runs. Existing output files are protected.

| Command | Action |
| --- | --- |
| `profile`, `status`, `snapshot-base` | Inspect the HP machine, CPU or launch identity |
| `wait N`, `step N`, `step-cycle` | Run up to N slots respecting stops, or single-step |
| `tap KEY`, `down KEY`, `up KEY`, `release-all` | HP keyboard, lowercase names. Replay tap uses 10M hold and 25M settle slots |
| `memory-read ADDRESS COUNT`, `disassemble ADDRESS COUNT` | Physical bytes or virtual instructions in the current ISA |
| `break-add ADDRESS`, `break-remove ADDRESS`, `break-list`, `break-clear` | Instruction breakpoints |
| `watch-add ADDRESS LENGTH read, write or access`, `watch-list`, `watch-remove INDEX`, `watch-clear` | Virtual data watchpoints, zero-based indices |
| `frame PATH`, `shot PATH` | Raw 256×128 grayscale or 1-bit P4 PBM, black below 128 |
| `snapshot-save PATH`, `snapshot-load PATH`, `flash-save PATH`, `cold-restart` | State, NAND export and restart |

Use `--cycles N` in place of the positional step budget. The unit is
one Aspem functional slot. `run(cycles=N)` and JSONL `machine.run` with
`cycles` return the current state. `run(N)` and `slots` preserve the
detailed Aspem stop record. Supply exactly one budget. `boot()` advances
1,020,000,000 slots in chunks, respecting debugger stops. `boot(N)` sets
a custom budget. `snapshot.load` aliases `snapshot.restore`.
`capture(fmt)` returns bytes for png (default), pgm, pbm or raw.

## Start a session

From a checkout (PowerShell: set `$env:PYTHONPATH = "python"`):

```sh
PYTHONPATH=python python -m aspem_agent --exe build/native/aspem-cli \
    --nand Rev17818.bin --ocrom ocrom.bin --chip-id 0x37b00002 \
    --nand-profile h27u1g8f2b-cs0 --nand-format stmp3770-ecc4
```

The same `--sram`, `--rom`, `--sb`, `--nand`, `--nand-image`, `--entry`,
`--ocrom`, and NAND profile/format choices are available as in the native CLI.
An installed package includes `python/aspem_agent`. The native command
`aspem-cli --sram test.bin 0 --session` exposes an internal line transport;
clients should normally use the versioned JSONL adapter instead.

One UTF-8 JSON object per line, one response per line, with a string or integer
`id` (not a boolean). Parameters default to an empty object. Standard output is
reserved for responses; diagnostics go to stderr. There is no execution between
requests. Example requests:

```jsonl
{"id":1,"method":"protocol.describe"}
{"id":2,"method":"machine.run","params":{"slots":50000000}}
{"id":3,"method":"keyboard.tap","params":{"key":"home","hold_slots":5000000,"settle_slots":5000000}}
{"id":4,"method":"display.capture","params":{"format":"png"}}
```

The adapter returns `{"id":1,"result":...}` or
`{"id":1,"error":{"code":"invalid_params","message":"..."}}`.
Native operation errors may also include an authoritative `state` in the error.
`protocol.describe` is the authoritative list of supported methods and parameter
names. The first request does not have to be a discovery request. Unknown methods
or parameters are rejected instead of falling back to arbitrary native commands.
Maximum request size is 32768 bytes; maximum internal command size is 8192 bytes.
Requests are serialized. The default response deadline is 30 wall-clock seconds
(configurable with `--timeout`, at most 300); a deadline closes the child rather
than leaving an ambiguously running request.

## Methods

| Method | Parameters | Result / behavior |
| --- | --- | --- |
| `protocol.describe` | none | Version, method/parameter catalog, execution limits |
| `machine.info` | none | Machine, SoC, boot kind, NAND configuration, CHIPID |
| `machine.status` | none | Current CPU, slots, virtual time, inputs, power, LCD and fault state |
| `machine.run` | `slots` (0–50000000) | Requested/completed slots, stop reason, current state |
| `machine.step` | none | One functional slot, ignoring breakpoints and data watchpoints |
| `machine.run_until` | `slots`, `condition`, optional `poll_slots` | Bounded LCD change / PMU shutdown / breakpoint / watchpoint |
| `machine.restart` | none | Cold restart from retained inputs and current virtual NAND; reset transient state and debugger points |
| `keyboard.keys` | none | Canonical names and key codes |
| `keyboard.down`, `keyboard.up` | `key` | Current state; held keys persist across requests |
| `keyboard.tap` | `key`, optional `hold_slots`, `settle_slots` | Press, advance, release, settle; returns execution result |
| `keyboard.release_all` | none | Release held keys |
| `keyboard.sequence` | `taps` (1–32) | Validate and execute an entire bounded tap plan |
| `display.capture` | optional `format` (`png` default, `pgm`, `raw`) | Base64 data, dimensions, format and SHA-256 of raw pixels |
| `display.digest` | none | Dimensions and SHA-256 of raw LCD pixels without transferring the image |
| `checkpoint.create` | none | Retain an immutable native running-state fork; return its ID and elapsed slots |
| `checkpoint.list` | none | List retained checkpoint IDs and elapsed slots |
| `checkpoint.restore` | `id` | Fork the retained checkpoint again and replace the running state |
| `checkpoint.drop` | `id` | Discard a retained checkpoint |
| `snapshot.save` | `path` | Save private machine state to a new local ASPFILE1 file; return unchanged session state |
| `snapshot.restore` | `path` | Restore compatible private state into the current session; return restored state |
| `memory.read` | `address`, `count` (1–4096) | Hex physical backing bytes; no MMIO side effects |
| `debug.cpu` | none | Inspect ARM register banks, CP15 and valid TLB entries |
| `debug.translate` | `address`, optional `access` (read/write/fetch), `privilege` (current/user/privileged) | Preview one virtual-address translation |
| `debug.peripherals` | none | Enumerate realized peripheral MMIO bases and available field counts |
| `debug.peripheral` | `base` | Read named passive diagnostic fields of a realized peripheral |
| `debug.disassemble` | optional `address` (default PC), `count` (1–128), `mode` (`auto`, `arm`, `thumb`), `space` (`virtual`, `physical`) | Read-only ARM/Thumb instruction preview with raw opcodes and address/PC/breakpoint markers |
| `debug.breakpoint.add` | `address`, optional `condition` | Set or replace a PC breakpoint; returns sorted address list |
| `debug.breakpoint.remove` | `address` | Remove PC breakpoint; returns sorted address list |
| `debug.breakpoint.list`, `.clear` | none | Sorted address list / empty list |
| `debug.breakpoint.details` | none | Sorted objects containing address and optional register condition |
| `debug.watchpoint.add` | `address`, `length`, `access`, optional `space` | Add or replace CPU data range; returns range list |
| `debug.watchpoint.remove` | `address`, optional `space` | Remove matching range; returns range list |
| `debug.watchpoint.list`, `.clear` | none | Range list / empty list |
| `debug.trace.start` | optional `capacity` (1..1024), `mode` (instruction/exception/mixed/data) | Enable and reset trace ring; return info |
| `debug.trace.stop`, `.clear`, `.info` | none | Stop, clear, or inspect bounded trace |
| `debug.trace.read` | optional `limit` (1..512) | Latest captured records |
| `usb.connect`, `usb.disconnect` | none | Virtual cable state only |
| `power.battery` | `adc` (0–4095) | Raw virtual battery ADC input, not a percentage |
| `storage.export_nand` | `path` | Export current virtual NAND to a new local file; byte count |

Key names are case-insensitive at the Python layer; `exe` and `return` map to
`enter`, and `on/c` and `on_c` to `on`. Default tap hold and settle budgets are
5 million slots each, and the total may not exceed 50 million slots. The guest
may interpret a key differently in different menus. Discovering the key map does
not imply automatic guest-level knowledge.

## Agent execution contract

A slot advances functional virtual time by 20 ns; it does not imply a retired
instruction or physical cycle accuracy. `machine.status` reports the absolute
scheduler slot count, including bootloader work. `machine.run` reports the
per-request actual slot count, with reason `budget`, `breakpoint`, or `watchpoint`. A breakpoint
matches the virtual PC before a runnable CPU slot, not a physical memory address;
`machine.step` can advance past a hit. `memory.read` is a separate physical
backing operation for SRAM mirrors, DRAM, and provided OCROM. It refuses MMIO,
synthetic page tables, unavailable ROM and address-space wrap. The new
`debug.disassemble` view defaults to the current virtual PC and CPSR mode;
physical inspection requires an explicit address. Virtual instruction fetch
uses a copy of the CPU/MMU state and current fetch permissions. Its walker
can read backed memory and the synthetic DFLPT, but instruction bytes are
accepted only from SRAM, DRAM or supplied ROM. Unavailable rows return null
for opcode, physical address and mnemonic. Observation does not mutate the
live TLB, fault registers, counters or devices. The conservative preview
recognizes common ARMv5TE and Thumb-1 instructions; unknown encodings stay
`.word` or `.hword`, including isolated Thumb BL/BLX halves. It is not a full
assembler or control-flow analyzer. CPU data watchpoints are described below.

`machine.info.baseline_sha256` is a canonical SHA-256 binding to the retained
launch inputs and hardware options, not their filenames or mutable NAND.
The `aspem.launch.v1` encoding uses little-endian 64-bit lengths for the
schema tag, profile, format and three input byte arrays (boot, separate NAND,
OCROM); kind, effective CHIPID and entry are little-endian 64-bit scalars in
that order immediately after the schema tag. This is an integrity identity,
not authentication. Portable snapshots use the same baseline identity.

A budget exhaustion is normal, not a successful OS boot signal. The caller
should observe `display.capture` and the status before deciding the next action.
Status, display capture, memory reads and breakpoint bookkeeping do not advance
the virtual clock. Guest faults latch until cold restart or restoration of a healthy checkpoint; inspection remains
available. A cold restart retains the current virtual NAND but discards volatile
CPU/device state, held keys, cable state, battery overrides and debugger points.
It increments `generation`. It is not an original-OS graceful shutdown; save in
the guest first if that matters. Source files are never written by the emulator.
`storage.export_nand` explicitly exports the guest's current NAND (not a full
machine snapshot), refusing an existing output path.

## SDK example

```python
from aspem_agent import Calculator

with Calculator("program.bin", executable="build/native/aspem-cli", kind="sram") as calc:
    info = calc.call("protocol.describe")
    calc.run(1000)
    calc.tap("home", hold_slots=100, settle_slots=200)
    calc.screenshot("screen.png")
```

`Calculator.call` returns the result or raises `AgentError`, with `code` and
optional native `state`. A separate `Calculator` owns a separate process and
independent guest state. No proprietary input is embedded in the SDK or tests.

Portable full-state serialization and arbitrary condition
expressions remain future work. See the object browsing section for the
currently supported stock USB operations.

## Conditional PC breakpoints

The optional `condition` object on `debug.breakpoint.add` contains
`register` (canonical `r0` through `r15`, or `cpsr`), `equals` (uint32),
and optional `mask` (nonzero uint32, default 0xffffffff). The breakpoint
matches only when the virtual PC equals its address and
`(register_value & mask) == equals`. The equality value must not contain
bits outside the mask. Adding an existing address replaces its
condition; omitting the condition makes it unconditional. The legacy
add/remove/list/clear results remain address arrays. For example:

```jsonl
{"id":1,"method":"debug.breakpoint.add","params":{"address":4,"condition":{"register":"r0","mask":255,"equals":3}}}
{"id":2,"method":"debug.breakpoint.details"}
{"id":3,"method":"machine.run","params":{"slots":100}}
```

Conditions are evaluated in the native scheduler before the runnable
slot. A false condition does not stop execution or read MMIO; a true
one returns reason `breakpoint` without executing that slot. Explicit
step still ignores breakpoints. Checkpoint restoration and a Qt live
fork copy the complete condition, whereas cold restart clears the list.
This is masked register equality, not a general expression language.

## CPU data watchpoints

The same native debugger supports range-based CPU data watchpoints in
Agent and Qt. `debug.watchpoint.add` accepts `address` (uint32),
`length` (positive uint32, no wrap), `access` (`read`, `write`, or
`read_write`), and optional `space` (`virtual` default, or `physical`).
A matching address/space replaces the existing range; at most 128 ranges
are retained. List, add, remove and clear return the ranges in insertion
order. Removal takes address and optional space.

```jsonl
{"id":1,"method":"debug.watchpoint.add","params":{"address":128,"length":4,"access":"write","space":"physical"}}
{"id":2,"method":"machine.run","params":{"slots":100}}
```

Matching occurs on successful ARM/Thumb data transfers, after address
translation. The watched byte range may overlap any part of the actual
aligned transfer. A hit stops **after the scheduler slot** containing
the access, unlike a PC breakpoint which stops before its slot.
For a multiple-transfer instruction, the first matching access is
reported; the remaining operations of that instruction still execute.
Instruction fetches, page-table reads, DMA, USB host operations and
debugger inspection are not data watchpoint events. The result includes
`reason: "watchpoint"` and a `watchpoint` object: `index` (zero-based
list index), `pc` (accessing instruction), `virtual_address`,
`physical_address`, `width` in bytes, raw transfer `value`, and
`access` ("read" or "write"). The returned machine state is the
post-slot state. Unaligned rotated ARM loads report aligned transfer
addresses and the raw bus word. No additional guest memory read is made.

The stop reason also propagates through bounded run-until, tap and key
sequences. Explicit step ignores both PC breakpoints and data watchpoints.
Checkpoints and live forks retain the watchpoint list, not stale last-hit
display metadata. Cold restart clears the list. Watchpoint setup and
inspection do not advance guest time.

## Bounded instruction and exception capture

The native debugger records actual successful ARM/Thumb instruction
fetches and the corresponding CPU-step outcome. It does not re-read
instruction memory or rely on a sampled PC. The trace buffer is host
debug metadata, not guest state.

- `debug.trace.start`: optional capacity 1..1024 (default 1024); resets
  the ring and enables capture. Optional mode is `instruction` (default),
  `exception`, `mixed` or `data`. The default mode retains the original response shape.
- `debug.trace.stop`: stops capture while retaining rows.
- `debug.trace.clear`: clears rows and overwrite count, keeping the
  current capture-enable state.
- `debug.trace.info`: active, capacity, count and dropped (overwritten
  entries since the last clear/start).
- `debug.trace.read`: optional limit 1..512 (default 128); returns
  `info` and the newest matching number of rows, oldest first.

Each row reports the starting scheduler `slot`, `time_ns`, virtual
`pc`, `physical` fetch address, `opcode`, pre-step `cpsr`,
post-CPU-step `next_pc`, instruction `width` in bytes and `step_ok`.
A successful step need not mean an instruction retired without a guest
exception. An instruction whose fetch succeeds but CPU step fails is
retained with step_ok false. IRQ-only, sleep, powered-off and failed-fetch
slots produce no instruction row.

Exception capture records committed architectural exception entries, not
IRQ line transitions or host diagnostic failures. Each exception row has
`kind: "exception"`, `exception` (undefined, svc, prefetch_abort,
data_abort, irq or fiq), `slot`, `time_ns`, pre-entry `pc` and `cpsr`,
the absolute `vector`, banked return `link`, and `next_cpsr`.
Abort rows also contain the raw CP15 `fault_status` and `fault_address`
(faulting PC for prefetch, DFAR for data). IRQ/FIQ-only and failed-fetch
exception slots are represented without fictitious instruction records.
Mixed capture tags instruction rows with `kind: "instruction"` and
emits the instruction before its exception at the same slot. In
non-default modes, info includes the mode; capacity counts both kinds.
The Qt Execution trace dock offers the same four modes.

In `data` mode each successful CPU data transfer emits a row with `kind`
set to `data`, `access` set to `read` or `write`, and numeric `slot`,
`time_ns`, `pc`, `virtual`, `physical`, `width` (bytes) and `value`.
The Boolean `thumb` records the instruction set at the start of the transfer.
A Thumb store can still transfer a 4-byte word.
Block transfers can yield multiple records at the same slot in bus order.
A watchpoint stops after the slot and retains the first hit, while the
trace includes subsequent successful transfers from that instruction.
Failed accesses, host reads, fetches, table walks and DMA are excluded.

Capture is independent of PC breakpoints and data watchpoints: it
includes the instruction triggering an after-slot watchpoint but not
the unexecuted instruction at a pre-slot breakpoint. Explicit step also
captures. Reading or changing trace configuration consumes no guest time.
Cold restart, checkpoint restore and committed stock import stop and
clear capture. A live fork starts with its own empty inactive capture.
No capture history or callback is stored in guest snapshots.

```jsonl
{"id":1,"method":"debug.trace.start","params":{"capacity":1024}}
{"id":2,"method":"machine.run","params":{"slots":100}}
{"id":3,"method":"debug.trace.stop"}
{"id":4,"method":"debug.trace.read","params":{"limit":100}}
```

## Portable machine state (CLI, Agent and desktop)

Use the same launch inputs and compatible model build when loading a state
file. The native machine contains guest RAM, ROM, NAND, keys, virtual
cable, and pending hardware events.

```python
calc.call("snapshot.save", {"path": "trial.aspstate"})
calc.run(1000)
calc.call("snapshot.restore", {"path": "trial.aspstate"})
# Or start a new Calculator(image, ..., restore_state="trial.aspstate").
```

Restoration does not replay input transitions or boot the guest. It observes
the restored physical input latches; `battery_adc` is the known raw value
(even if previously reported as null). On successful in-session restore,
the generation increments, debugger conditions and in-memory checkpoints
remain session-local, and trace capture/history and last watch hit clear.
A new process starts with no debugger conditions or checkpoints.
Faulted machines cannot be saved or restored by the interactive frontends.
A rejected file leaves the active guest state and debugger untouched.
The file is private, uncompressed, and created exclusively. Identical media
is deduplicated in native container v2; v1 remains readable within the same
model epoch. Its digest is
not authentication; only restore locally trusted files. For desktop use,
open the matching calculator and use File → Restore machine state.
Hardware → Release all guest keys clears held inputs restored from a file.
The JSONL process accepts `--restore-state FILE` alongside the matching
boot arguments; it starts at the restored guest state.

## Repeated experiments (in-memory checkpoints)

A checkpoint retains the guest CPU/MMU, RAM, modeled devices, virtual time,
interrupts, pending timers, NAND contents and frontend input/debug metadata.
Restoration creates a separate running copy; subsequent actions cannot change
the retained checkpoint. Checkpoint IDs belong to the current process and are
not reused. At most two are retained per session; discard one before creating
another. Cold restart preserves the retained checkpoints. Restore increments
the session generation while returning guest state and time to the saved point.

```python
base = calc.call("checkpoint.create")["id"]
calc.tap("2")
first = calc.call("display.digest")
calc.call("checkpoint.restore", {"id": base})
calc.tap("2")
assert calc.call("display.digest") == first
calc.call("checkpoint.drop", {"id": base})
```

This is an in-process mechanism, not a portable disk snapshot or a second
externally addressable live session. The current implementation deep-copies
RAM and NAND, so a full-size NAND checkpoint consumes substantial host memory.
The native allocator retains its existing allocation-failure policy. The Qt
workbench exposes the same checkpoint operations, pausing execution and
releasing physical input before saving. No proprietary image is bundled.

### Bounded automation

`keyboard.sequence` accepts `{"taps":[{"key":"2","hold_slots":100,"settle_slots":100}, ...]}`.
The list contains 1–32 taps, using the ordinary tap defaults and key aliases.
The sum of every hold and settle must fit one 50-million-slot request. Both
layers validate the entire list; an invalid later tap does not execute earlier
ones. The result includes `completed_taps`, `completed_slots`, `reason` and
`state`. A breakpoint, watchpoint or fault releases the active synthetic tap and prevents
later taps; it does not roll back earlier completed operations. For rollback,
use a checkpoint. Held modifiers outside the sequence are preserved.

`machine.run_until` accepts `slots`, `condition` (`display_changed` or
`powered_off`) and optional `poll_slots` (50,000–50,000,000; default 1,000,000).
It compares the visible LCD with the initial frame or checks PMU shutdown,
without consuming guest time for observation. It stops on a matching sample,
a PC breakpoint, a data watchpoint, or the exact total budget. A frame change that appears and
disappears between samples may be missed. There is no expression evaluation,
shell, wall-clock polling or implicit infinite run. The response uses the same
run-result schema; `reason` is `display_changed`, `powered_off`, `breakpoint`
or `watchpoint` or `budget`.

JSONL is strictly UTF-8 JSON; nonstandard numeric constants and duplicate keys
are rejected. The native response reader bounds each line to 262,144 characters.
Native NAND and LCD exports create new files exclusively (including refusing an
existing symlink); POSIX files are created with owner-only permissions. A failed
write can leave an incomplete new output; no existing target is overwritten.

## Original-OS object browsing (virtual USB)

With a healthy NAND-booted guest at normal HOME, the virtual cable disconnected
and all keys released, `storage.list` opens a **disposable native machine fork**,
enumerates the ordinary HP 39gII USB 1.10 HID device and reads the original object
catalog. Neither the current guest clock, LCD, NAND nor physical hardware is
modified. The method returns `entries` with `kind`, `index`, `key`, `name` and
`metadata_bytes`. The latter is the directory record's payload length, not an
object's on-disk size. The key is the exact two-byte kind/index followed by the
UTF-16LE name, hex-encoded. Use it unchanged from the directory result.

`storage.read_program` accepts `key` for a kind-6 Program, returning exact
UTF-16LE source bytes as hex (`encoding`, `data`, `bytes`), up to 64 KiB.
`storage.export_program` accepts the same `key` and an explicit new local `path`,
writing those exact bytes without a BOM or automatic newline conversion. The
original directory is re-read on the private fork before requesting the object.
An existing destination, including a dangling symlink, is refused. No object
name is interpreted as a host path. For any catalog identity use `storage.read_object` or
`storage.export_object` with the same arguments to retrieve the binary
payload without the HID envelope. Inline payloads have `encoding: hex`
and a 64 KiB limit. Treat raw objects as opaque and retain the catalog key.

Each operation uses a bounded ten-second **virtual** execution budget and strict
HID framing (512 objects, 1 MiB per object, 2 MiB combined reply data). Malformed,
truncated, mismatched and oversized replies fail without committing the fork.
The caller's wall-clock request timeout still applies. Neither these limits nor
USB identity imply arbitrary firmware compatibility. Qt's File → Browse
calculator objects uses the same shared session operations. `storage.import_program` accepts `name` (1–8 uppercase ASCII letters/digits,
starting with a letter) and `path` to a nonempty UTF-16LE source file with no
BOM/NUL, at most 16 KiB. It uploads a **new** Program on a private fork. Duplicate
names (ASCII case-insensitive), altered catalog identities or mismatched source
readback refuse the transaction. After verified readback and detach, the live
session is replaced by that fork and its generation increases. Existing
checkpoints remain available. The imported Program is never automatically run.
The result explicitly reports `guest_shutdown_required: true`: normal stock
Shift → ON/C (OFF) is necessary before cold restart or NAND export. In the
Rev 17818 tests, immediate cold restart lost the large Program's source despite
its directory entry being present, whereas normal OFF/ON preserved 16 KiB
exactly. Runtime readback is not proof of durable storage. The desktop exposes
the same new-Program transaction. Delete, import of other object types and
direct physical USB are not implemented here.


## Passive system inspection

`debug.cpu` returns the current mode, CPSR, sixteen active registers,
CP15 control/TTB/DACR/DFSR/IFSR/FAR/PID/lockdown, six effective register
banks (USR/SYS share one bank), and valid TLB entries in model search
order. Bank rows contain R8–R14 and SPSR (null for USR/SYS). TLB rows
identify slot, virtual and physical bases, byte size, AP, domain and
preserved flag. The normal replacement victim index is also reported.
The active bank is observed rather than reading stale inactive storage.

`debug.translate` accepts one 32-bit virtual address and defaults to
read access in the current CPU privilege mode. It applies FCSE and
current MMU permissions on a temporary CPU copy. Results include VA,
MVA, effective privilege, status and source (identity, tlb or walk).
A successful result has a physical_address; a protection or descriptor
fault has raw fault_status. If a descriptor cannot be read passively,
status is table_unavailable and table_address identifies the missing
backing. Unsupported endian mode is explicitly rejected by status.
A translation result is not a real memory access, alignment test or
proof that a physical target responds.

`debug.peripherals` lists every realized device by MMIO base, byte
size, model name and field_count. `debug.peripheral` returns the
selected device's named numeric fields (including 64-bit counters).
All 27 instances expose selected passive fields. Examples include
POWER.VBUS_PRESENT, LRADC.BATTERY_ADC_CODE, timer channel configuration,
GPIO bank levels, RTC latches, DMA channel progress and UART FIFO counts. Fields marked
LATCH and internal progress/gate fields are model diagnostics, not
architectural MMIO read values. The views do not perform MMIO reads,
advance time, acknowledge interrupts, pop FIFOs or modify live TLBs.
Qt exposes the same views under CPU and memory → System inspector,
with explicit translation preview and refresh while paused.


### Longer Python runs

Use `calc.advance(700_000_000)` for an SDK-side loop of bounded
`machine.run` requests. It returns aggregate requested/completed slots and
the final stop details, preserving the first breakpoint or watchpoint.
The timeout applies to each individual request. An error leaves earlier
chunks executed. The JSONL cap remains 50 million slots per request.

## Panel and stock interpreter

`display.annunciators` returns the live bit mask and individual flags.
Bits 0–7 are left, right, upper, lower, busy, tx, rx and battery outline.
`bars` contains bits 8–11 shifted down to a four-bit field. These are
electrodes on the LCD. No percentage is inferred. A panel-only change
can satisfy `machine.run_until` with `display_changed` while the matrix
digest remains constant.

With a Rev 17818 NAND session and a blank HOME line, try the TEST7 example
in [the desktop guide](DESKTOP.md). Release all keys, clear modifiers
and disconnect the virtual USB cable first.

```python
calc.call("program.debug", {"name": "TEST7"})
hit = calc.call("program.until", {"statement": 5, "max_steps": 8})
assert hit["reason"] == "statement"
print(hit["view"]["frames"][-1])
calc.call("program.control", {"action": "step"})
calc.call("variable.store", {"name": "A", "value": -42})
assert calc.call("program.inspect")["globals"][0]["value"] == "-42"
```

- `program.run` and `program.debug` invoke a zero-argument function. Names begin with A–Z and contain up to eight uppercase letters or digits. The firmware command is case sensitive.
- `program.control` accepts the Rev 17818 softkeys `over`, `step`, `variables`, `stop` and `contents`. Use these only at the guest debugger menu. `variable.store` and `variable.recall` target HOME A–Z. Store accepts a signed integer of up to twelve digits.
- These methods type physical keys under the session lock. Each transition uses bounded requests. A completed key sequence reports `reason=budget` and counts, not a guarantee that the guest accepted it. Check the frame and interpreter view. A CPU stop aborts the sequence.
- `program.inspect` is passive. It returns `available`, a list of 27 real `globals` with decimal text and addresses, recognized interpreter `frames` with function, one-based statement ordinal and real locals, and `source_utf16le` as hex when a matching cached source is present. ROM revisions with other interpreter layouts are unqualified. An empty frame list can also mean the current expression has no recognized call.
- `program.until` steps toward a statement in the current function. The default limit is 32 steps, maximum 128. Check for `statement`, `outside_debugger`, `function_changed`, `limit` or a CPU debug stop. Use bounded steps for guest dialogs, loops and prompts.

## Conditional stops and stock file exchange

The agent accepts the shared method names
`debug.breakpoint.condition.add`, `.list`, `.remove` and `.clear`.
Pass an aligned address and an expression such as `R0 & 0xFF == 7`
to add a stop. R0 through R15 and CPSR are available. Values are unsigned
decimal or hexadecimal integers, and the mask is optional. The condition
manager leaves ordinary breakpoints intact. Each address holds one stop.

At an idle HOME prompt, disconnect virtual USB and release the keys.
`storage.import` accepts a list of 1–16 local source paths. Each filename
stem becomes the uppercase Program name. Use the same UTF-16LE source
encoding and limits as `storage.import_program`. Aspem validates the
batch, verifies every new Program using the original firmware, then
replaces the running session once. Failure at any point discards the
staged changes. A successful import still requires a guest shutdown
before exporting NAND for a cold boot. Use a longer client timeout for
large transfers. To export one object, use its exact key from the catalog.

```python
result = calc.call("storage.import", {"paths": ["DEMO1.txt", "DEMO2.txt"]})
calc.call("storage.export", {"guest_path": result["keys"][0], "path": "copy.txt"})
```

## ARM debug controls shared with Qt

| JSONL or SDK method | Parameters | Native session or replay |
| --- | --- | --- |
| `debug.callstack.capture` | `enabled` boolean | `call-stack-capture on` or `off` |
| `debug.callstack.list`, `debug.callstack.clear` | none | `call-stack-list`, `call-stack-clear` |
| `debug.freeze.set` | `target`, `value` | `freeze-set M32@0x40001000 0x2a` |
| `debug.freeze.remove` | `index` | `freeze-remove 0` |
| `debug.freeze.list`, `debug.freeze.clear` | none | `freeze-list`, `freeze-clear` |
| `debug.port.list` | none | `port-list` |
| `debug.port.write` | `address`, `width` (4), `value` | `port-write 0x80018400 4 0x01` |

Capture tracks observed nonsequential ARM and Thumb BL/BLX transfers
and pops through a matching return destination in the same CPU mode.
Frames are oldest first, capped at 256 with a dropped count. The Thumb
BL pair records the second halfword. This is a dynamic call history.
It cannot recover calls made before capture or unwind arbitrary hand-written
stack switches. Instruction, exception and data trace remain independent.

Freezes apply to active R0–R14 and aligned physical M8/M16/M32 SRAM or
DRAM. SRAM mirrors resolve to a common byte range. Each rule applies
immediately and at execution slot boundaries, including before a breakpoint.
A store watch reports the attempted data even when the frozen RAM retains
a different value. The same target replaces a rule. Partial overlaps,
out-of-width values, PC, ROM and MMIO are rejected. The limit is 128.
Freeze rules and call history reset on session replacement or restore
and stay private to the current debugger. A saved machine includes the
actual register and memory contents.

Port reads use passive PINCTRL inspection. Writes go through the native
handlers for DOUT0–3, DOE0–3 and IRQEN0–3. The result includes the actual
latch values after hardware masks. Other addresses and widths are rejected.
