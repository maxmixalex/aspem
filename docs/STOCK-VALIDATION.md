# Original firmware and headless CLI validation

The native core is independent of QEMU and runs the original guest code.
The first headless validation used locally retained, unmodified original
HP 39gII SB1.1 images. No proprietary firmware, physical NAND dump or user
data is included in this repository.

## Observed execution

| Firmware | Integrity checks | Boot commands | Returned CALL | Post-boot slots | Guest instructions (total) | CPU diagnostic stop | LCD |
| --- | --- | ---: | ---: | ---: | ---: | --- | --- |
| Rev 17818 | Pass | 18 | 1 | 100,000,000 | 15,123,489 | None | Blank |
| Rev 19148 | Pass | 18 | 1 | 100,000,000 | 15,123,738 | None | Blank |

Both CALLs ran 5,172,242 instructions and returned through the modeled
functional ROM call boundary. Both CLI invocations completed with exit code
zero. The modeled virtual time was 2,103,444,840 ns; each run recorded three
architectural exceptions, not unsupported-operation diagnostic stops.

These results are from original SB execution with blank virtual NAND and
the selected Hynix/Samsung profile respectively. They do **not** qualify
cold boot from a complete original system image, HOME, user applications
or physical-device compatibility. The virtual LCD did not show a usable
system screen. The physical raw NAND dump is not a normalized main/OOB
image; ECC interpretation and a verified input conversion are separate
qualification requirements. Do not use a modified Aspex checkpoint as
evidence of an original system boot.

## Changes and regression coverage

- The keyed plaintext-header SB1.1 path checks image structure, header and
  image digests, dictionary MAC, TAG and command integrity, and LOAD CRC.
  CALL executes original guest instructions and must actually return;
  SRAM mirror loading and JUMP are modeled without altering the firmware.
  Legacy synthetic fixture loading remains separate.
- The ARM926 TLB uses one shared translation table with eight lockdown
  entries, separate lookup hints and the architectural unified invalidation
  operations. Replacement policy is a functional approximation.
- The CLI supports structured JSON, separate read-only NAND input, explicit
  NAND profile/chip identity, entry address, PGM output and NAND export.
  Output paths must not overwrite existing files.
- Synthetic regressions exercise a returning Thumb CALL, mirrored SRAM
  entry, malformed original-format containers, unified instruction/data
  TLB behavior, lockdown and invalidation, CLI argument validation and
  JSON/frame output.

Run headless tests without installing or building Qt:

    python build.py test --headless --jobs 2 --cc clang-18 --cxx clang++-18
    build/native/aspem-cli --help

A successful headless run does not imply Qt or desktop validation.

## Rev 17818 complete-system validation (2026-12-13)

The native model now distinguishes CLKCTRL clock permission from the ARM926
WFI state. An ICOLL wake request releases WFI; clearing that request during
interrupt service does not gate an already running processor. Native tests
cover this transition and completed debug UART capture.

At this historical checkpoint (before the physical ECC4 backend described
below), the CLI accepted an explicitly selected `stmp3770-ecc4` raw NAND
layout. It reordered a full 65536-page, 2112-byte-per-page backup into the model's decoded
main/OOB representation, preserving the auxiliary and parity bytes. This is a
functional conversion, **not** an ECC decoder or proof of physical ECC health.
The functional NAND loader scans the early reserved blocks for NCB/LDLB and
checks both declared SB copies. A copy that fails integrity validation is
not executed; no guest execution failure is retried as another copy. The
legacy synthetic boot fixture continues to work.

A private, original Rev 17818 backup was tested with the Hynix profile and
chip identity 0x37b00002. The first SB copy failed the existing image digest
check; the second passed. All 18 boot commands completed, including the actual
returning CALL. The model then reached the original Chinese Apps screen and
HOME. A scripted HOME, 2, +, 3, ENTER sequence produced `2+3 = 5` on the guest
LCD, with no unsupported-operation stop. The source backup's SHA-256 was
unchanged after the run. No proprietary image or personal history is included.

Reproduce against a private compatible raw dump (outputs must not exist):

```sh
build/native/aspem-cli --nand Rev17818.bin 970000000 \
  --nand-format stmp3770-ecc4 --nand-profile h27u1g8f2b-cs0 \
  --chip-id 0x37b00002 --json --frame result.pgm \
  --key 700000000:home:5000000 --key 800000000:2:10000000 \
  --key 830000000:+:10000000 --key 860000000:3:10000000 \
  --key 890000000:enter:10000000
```

Slots are relative to the post-boot execution budget; one modeled slot is
20 ns, not a measured physical CPU cycle. Key taps must be ordered and
non-overlapping. `keys_completed` counts dispatched press/release events,
not guest acknowledgements. A shorter initial sequence lost some key events;
the above slower sequence was verified visually. At this checkpoint, exported NAND was a **virtual working image** in
normalized layout. The later physical ECC4 implementation preserves the
selected input layout instead.

Limitations: the functional loader does not execute the original mask ROM;
physical ECC correction, Rev 19148 full-NAND boot, arbitrary applications,
long-term NAND persistence and Qt are not qualified by this result.

## Board-level input and persistence validation (2026-12-13)

The machine API now treats a connected host cable as a single external
board event feeding both POWER VBUS and USB PHY detection. These remain
independent peripheral interrupt sources; a connection is not USB
enumeration or file transfer. Battery input is a raw 12-bit physical LRADC
code, not an OS-specific battery percentage. A guest conversion updates
LRADC and POWER.BATT_VAL; the host does not manufacture conversion results.
The physical keyboard matrix and ON/C contact remain held through a GPIO
reset. Only the 50 matrix positions and separate ON/C contact are accepted.

The CLI uses the full 51-key board mapping (including F1-F6, SHIFT, ALPHA,
ON/C and the app/mathematics keys). Different keys may overlap; a release
precedes a new press at the same slot. Repeated taps of the same key cannot
overlap. `--usb SLOT:on|off` and `--battery-adc SLOT:CODE` schedule external
inputs with the same virtual-time budget as key taps. `input_events_completed`
counts dispatched events, not OS acknowledgements. The maximum post-boot
budget is now 10 billion functional slots, dispatched in bounded batches.

Hardware settings are independent of firmware revisions. Do not infer a NAND
chip or CPU ID from the OS revision number, and do not add firmware-version
branches to the device models. Different stock builds are test inputs for
one set of hardware contracts.

Private Rev 17818 observations using the unmodified physical backup:

- The previous HOME and `2+3 = 5` sequence reproduces a byte-identical LCD
  frame. Exported normalized NAND differs in 163 pages from the normalized
  source (including guest boot-time writes); the raw source hash is unchanged.
- A new machine can boot from the exported virtual NAND and reach HOME.
  The new calculation is **not** present after a cold restart without a
  verified normal guest shutdown. This is not a user-data persistence pass.
- A longer Shift tap followed by HOME opens the original Home Modes screen.
  Sequential Shift/OFF and overlapping Shift/ON/C experiments have not yet
  produced a verified display-off/save transition. Do not treat clearing the
  display or an idle CPU as a successful power-off.
- Cable insertion/removal changes the original firmware's POWER status from
  0x8003801e to 0x80004001. The original firmware did not enumerate a USB
  device in these runs. After changing the raw ADC input from the default
  2748 to 2048, the guest's subsequent battery conversion changes BATT_VAL
  from 622 to 464. The register tests separately verify the PHY interrupt
  and the combined board event.

All experiments used virtual copies. No stock firmware or private NAND
contents are distributed. Physical ECC correction and full USB host protocol remain unqualified.
The subsequent power-cycle experiment below supersedes the earlier OFF/save
limitation for the tested sequence.


## Original-system power-cycle validation (2026-12-13)

A trace of the original guest established a five-page change in the normalized
virtual NAND during the longer Shift/OFF sequence. Cold booting that exported
image independently restored the new `2+3 = 5` entry. The earlier unsuccessful
short tap sequence must not be used to conclude that persistence is broken.

Two independent device-level fixes complete the tested power cycle:

- The ST7586S panel implements sleep-in/out (0x10/0x11), independently of
  display on/off (0x29/0x28). Sleep preserves DDRAM. Software reset (0x01)
  restores the modeled panel command state; frame capture honors sleep.
- The POWER reset register accepts the observed upper-halfword unlock
  (0x3e77) followed by direct low-halfword or zero-upper-word control writes.
  A separate explicit unlock is required for these unkeyed writes; a nonzero
  word key supersedes it. PWD_OFF alone does not shut the machine down.
  A valid software PWD request stops guest execution and digital timers.
  The RTC analog domain continues advancing. A fresh ON/C edge restarts
  a NAND-booted machine from its **current** virtual NAND, not its input file;
  a held ON/C from the OFF sequence does not immediately power it back on.
  This is a functional board power model, not an analog power-rail simulation.

Observed in one uninterrupted native machine instance: HOME calculation,
normal Shift then ON/C, display blank and POWER_RESET=3, no instructions
executed over another four virtual seconds (616665160 instructions before
and after), fresh ON/C, successful original-system startup and restored
HOME calculation history. Exactly five 2112-byte NAND pages changed between
pre-OFF and post-OFF snapshots. The raw source hash remained unchanged.
No firmware or private NAND contents are included in this repository.

A matching schedule for a private compatible raw dump is:

```sh
build/native/aspem-cli --nand Rev17818.bin 2110000000 \
  --nand-format stmp3770-ecc4 --nand-profile h27u1g8f2b-cs0 \
  --chip-id 0x37b00002 --json --frame power-cycle.pgm \
  --export-nand power-cycle.bin \
  --key 700000000:home:10000000 --key 740000000:2:15000000 \
  --key 775000000:+:15000000 --key 810000000:3:15000000 \
  --key 845000000:enter:15000000 --key 930000000:shift:50000000 \
  --key 1010000000:on:50000000 --key 1410000000:on:10000000 \
  --key 1950000000:home:10000000
```

The CLI exposes `activity.powered_off` separately from CPU sleep and LCD
visibility. Firmware boot time spent inside the ON/C event is additional
virtual time, not part of the requested post-boot slot budget. The tested
OFF and ON behavior applies to the functional NAND boot path. RTC alarm and
USB power-on events, arbitrary interrupted flash transactions, power-rail
sequencing, physical ECC and USB transfer remain outside this validation.

## USB controller and virtual upstream host (2026-12-13)

The original driver reads the combined CAPLENGTH/HCIVERSION word at 0x100.
Returning zero for this access caused incorrect operational register offsets.
The capability registers now support the corresponding word accesses.
Board cable changes drive OTG session inputs and change indications as well
as the POWER and PHY state. The PHY line-detection model represents weak
pull-ups and host pull-downs, rather than electrical waveforms.

The native machine API exposes upstream bus reset, eight-byte SETUP, IN
and OUT transactions against the device controller and its guest DMA
queue heads/transfer descriptors. It reports NAK, STALL, disconnect,
buffer size and other errors; SET_ADDRESS takes effect at the EP0 status
stage. Transfers currently process at most one dTD per call. Packet-level
timing and host operating-system passthrough are not implemented by this
interface. See the later endpoint-chain regression below.

Native controller tests cover capability words, attach/detach, PHY line
states, reset, interrupts, SETUP reception, address advance, IN and short
OUT, buffer bounds, NAK and STALL. These tests use synthetic guest DMA
structures, not a successful enumeration of the original HP firmware.

In the private original Rev 17818 tests, corrected capability reads lead
to the expected operational-register accesses, but the cold-attached and
HOME hot-plug scenarios still do not establish a running USB device with
primed endpoint queues. Enumeration, HP Connectivity Kit interoperability
and original-system file transfer therefore remain unqualified. No guest
patches or synthetic USB descriptors are used to bypass initialization.

The complete unplugged HOME calculation, OFF, four-second stopped-CPU
interval, ON/C and persisted-history regression passes after the USB
changes. The input raw NAND hash is unchanged.


## Original USB/HID enumeration probe (2026-12-13)

The device controller now advances FRINDEX and reports SOF interrupts when
a virtual upstream host supplies frames after releasing bus reset. High
speed uses 125 us microframes; full speed uses 1 ms frames (eight FRINDEX
units). Detach, reset, stopped controller and clock gating stop the host
frame source. BURSTSIZE supports the byte lanes accessed by original code.
Native regressions exercise those behaviors.

A cold-attached, unmodified Rev 17818 NAND image enters device mode early
in its boot sequence. A host reset, followed by standard EP0 requests,
actually receives the device and configuration descriptors, sets address
1, sets configuration 1, verifies it with GET_CONFIGURATION, and retrieves
the HID report descriptor. This supersedes the earlier unsuccessful
cold-attach attempt above. A reproducible bounded CLI probe is:

```sh
build/native/aspem-cli --nand Rev17818.bin 100000000 \
  --nand-format stmp3770-ecc4 --nand-profile h27u1g8f2b-cs0 \
  --chip-id 0x37b00002 --json --usb-enumerate
```

The probe completed in 34,750,000 post-boot slots, at 798,449,900 ns
virtual time including boot. The original descriptors identify USB
03f0:d507, one HID interface, interrupt IN endpoint 0x82, and a 64-byte
maximum packet size. The device, configuration and report descriptors
are 18, 34 and 42 bytes respectively. The host reads descriptor bytes via
actual guest DMA transfers, not a substitute device implementation.
Separate native API experiments also retrieved the manufacturer and
product strings, accepted SET_IDLE and returned 64 bytes for GET_REPORT
(input report 1); GET_IDLE returned STALL. The report descriptor specifies
report ID 1 and 63-byte input/output payloads.

In probe mode STEPS is a maximum execution budget; successful enumeration
returns early. Timed key, cable and battery inputs cannot be combined with
this mode. JSON includes the observed descriptors and enumeration status,
including partial results on a failed probe.

This is **early boot enumeration**, not sustained USB connectivity at HOME.
In the observed cold-attach run, firmware resets the controller around
five seconds into boot. In a separate HOME hot-plug run, the controller
remains in host mode over six virtual seconds. Runtime mode switching,
application-level HID protocol, Connectivity Kit interoperability and
file transfer remain unqualified. No original firmware or
private NAND data is distributed.


## USB endpoint chaining and POWER/OTG inputs (2026-12-13)

The endpoint engine now latches addressed, enabled but unready endpoint
NAKs and derives USBSTS.NAKI from ENDPTNAK and ENDPTNAKEN. USBINTR.NAKE
independently gates the controller interrupt. A full dTD completion
fetches the next active descriptor; a short OUT leaves the subsequent
descriptor untouched. The host API remains transaction-level, servicing
at most one dTD per call. Native tests cover both directions, masking,
clearing, wrong-address tokens, chained IN and short OUT.

The OTG cable-status inputs now sample the POWER digital comparator
outputs rather than directly substituting the physical cable state.
Software PIOLOCK overrides, comparator enable, at least 1 ms of stable
sampling, and preservation across USB controller reset are tested.
Analog supply ramps and full OTG role negotiation remain approximated.

The original Rev 17818 cold-attached enumeration probe still completes
at 798,449,900 ns. A separate bounded interrupt IN poll on endpoint 0x82
after SET_CONFIGURATION and GET_CONFIGURATION received 4,432 NAKs
(1 ms poll interval), no reports, before the firmware stopped its USB
controller. HOME hot-plug still does not enter running device mode
within six virtual seconds. No guest patches were made. These negative
results do not qualify sustained HID traffic or file transfer.

## Upstream USB suspend and resume (2026-12-13)

The native upstream host can now explicitly stop bus traffic with
`aspem_machine_usb_idle(machine, true)`. SOF ceases immediately; after
3 ms without traffic the device port reports SUSP and USBSTS.SLI. Clearing
idle before that deadline cancels the transition. After suspend, clearing
idle starts a timed 20 ms host resume with FPR, a port-change event and
PHY resume detection. Normal frames and transactions resume afterward.
Reset during suspend also signals the armed PHY detector; detach and
controller reset cancel pending bus transitions. The logical line states
are FS idle J, HS idle SE0, suspended J and resume K. These are event-level
bus semantics, not an electrical PHY simulation or device-initiated
remote-wakeup implementation.

PHY DEVPLUGIN_IRQ, RESUME_IRQ and HOSTDISCONDETECT_IRQ remain latched
across general register writes, with SCT CLR acknowledging them, following
the STMP3770 datasheet (version 1.04, Tables 329 and 331). The resume
interrupt works with the UTMI clock gated. Native regressions cover
transition boundaries, cancellation, IRQ delivery through ICOLL, transfer
rejection while suspended, reset wake and detach.

The original Rev 17818 cold-attached device now completes the following
bounded probe with the original raw NAND input:

```sh
build/native/aspem-cli --nand Rev17818.bin 100000000 \
  --nand-format stmp3770-ecc4 --nand-profile h27u1g8f2b-cs0 \
  --chip-id 0x37b00002 --json --usb-suspend-resume
```

The probe enumerates, waits 23 ms with no SOF, drives a 20 ms resume,
waits 5 ms for recovery, then verifies GET_CONFIGURATION and re-reads
all HID report descriptors. It returned `suspend_resume_verified: true`
at 881,449,900 ns (38,900,000 post-boot slots), with the same 42-byte HID
report descriptor. In separate instrumented host-side observations, the
unmodified firmware enabled PHY resume detection while suspended, serviced
the wake IRQ and acknowledged it without guest register writes by the
host. The original raw NAND SHA-256 is unchanged.

A full-speed cold enumeration and poll experiment still received 4,436
NAKs before the controller stopped around five seconds after boot. A
separate standard HID SET_REPORT control request with report ID 1 and a
zero-filled 63-byte payload completed its 64-byte OUT data stage and
zero-length IN status stage; subsequent 4,409 IN polls were NAKed before
controller shutdown. These were disposable virtual NAND sessions, not HP
application-protocol exchanges. Sustained HOME connectivity, the cause
of the later controller shutdown, hot-plug role switching and file
transfer remain unresolved.

A separate long-suspend trial kept the upstream bus idle for 6.003 s.
The original firmware still reset its controller before that interval
ended, so short suspend/resume success does not explain or resolve the
later shutdown.

## Physical ECC4 NAND and always-on power sources (2026-12-13)

The old raw-to-normalized conversion is superseded for `stmp3770-ecc4`.
The explicit physical backing copies exactly 65,536 serial pages of 2,112
bytes, each containing four 512-byte data sectors and 19 metadata bytes,
with nine ECC bytes following each of those five protected blocks.
`aspem_machine_create_ecc4` selects this representation without changing
`AspemMachineConfig`; existing normalized callers remain unchanged.
`--export-nand` and native NAND reads now preserve the selected backing
layout. The original source file is read-only. An exported physical image
is still a virtual working copy, not a qualified physical flashing artifact.

The ECC4 codec implements shortened RS(511,503) over GF(2^9), primitive
polynomial 0x211, roots 1..8, with little-bit-first packed nine-bit symbols.
It corrects up to four erroneous symbols per protected block, distinguishes
all-ones codewords, and verifies the corrected syndromes. Uncorrectable
blocks remain unchanged and are reported through ECC8 STATUS0/STATUS1;
boot reads reject uncorrectable payload. Physical page reads correct in a
separate buffer without rewriting parity or raw storage. Full ECC4 page
programs encode the 2,067 logical bytes before NAND one-way programming;
raw serial accesses preserve column offsets, spare and parity bytes.
Block erase restores the physical bytes to FF. ECC8 requests are rejected
in this physical ECC4 geometry. Partial ECC page programming, complete
bad-block management, analog NAND timing and other geometries are not
qualified. Reed-Solomon has a finite correction radius, not a guarantee
of detecting every possible higher-weight corruption.

On a private Rev 17818 backup, independent offline syndrome scanning
found 52,493 clean codewords, 275,185 erased codewords and two single-symbol
errors among 327,680 protected blocks. Both errors were corrected on read;
no uncorrectable block was observed. One error was in the previously
rejected first SB copy. The first copy now passes the original SB integrity
checks and executes all 18 boot commands, including its returning CALL.
No integrity check was bypassed. The original source SHA-256 was unchanged.
No proprietary NAND content or user history is included in the repository.

The previous HOME calculation command now boots directly from physical
NAND without a conversion step. 161 raw pages changed in that trial;
415 programmed codewords passed all ECC checks and 390 were erased.
A subsequent native session computed 2+3, executed the original OFF sequence,
observed an unchanged guest instruction count over four virtual seconds,
and woke with ON/C. The HOME result was preserved. A fresh process
loaded the exported after-OFF physical image and reproduced the same
256x128 HOME frame byte-for-byte after HOME. Cold USB enumeration and
suspend/resume also remained successful at 881,449,900 ns.

RTC alarm wake (ALARM_EN and ALARM_WAKE_EN with latched ALARM_WAKE),
AUTO_RESTART after approximately 180 ms off, and a 100 ms stable board
VBUS input now use the ordinary functional NAND/ROM power-cycle path.
Removing VBUS before its qualification deadline cancels that wake.
Synthetic regressions verify alarm/restart flags, wake deadlines and
execution-budget accounting across wake. The always-on RTC and board
VBUS qualifier advance during shutdown; CPU and digital timers do not.
This is a functional event model rather than analog regulator sequencing.
The original stock ON/C lifecycle was tested on the physical NAND; the
new RTC and VBUS wake sources are native-contract tested, not qualified
on an actual calculator or by original OS alarm configuration.

USB follow-up: the documented Prime-style ready command transported in a
standard HID output report was accepted by EP0 but did not produce an
application reply before the early USB session shut down. This is not
proof that the correct 39gII protocol was used. A read-only MMIO trace on
physical NAND established that the normal OS initializes host mode after
its early device-mode window and disables its OTG ID-change interrupt.
HOME hot-plug runs the VBUS power transition but does not enter device
mode. No forced mode changes, guest patches, or simulated application
responses were introduced. Sustained normal-OS PC connectivity and file
exchange remain unresolved. The physical NAND and power improvements do
not qualify them.

## Board USB ID input and normal-OS connectivity investigation

The HP39gII PC cable API now drives the board's external USB role-select
pad (PINCTRL bank 1, pin 28) high independently of VBUS. It initializes
that input even before the first cable event, preserves it across PINCTRL
reset, and uses VBUS-before-PHY on attachment and PHY-before-VBUS on
removal. This is the board input configuration recorded in prior Aspex
model sessions; it is not a measured schematic-level characterization
of every physical connector variant. Explicit external pin inputs are
still available for other experiments. The regression checks the default,
manual input, attachment, detachment and PINCTRL soft-reset behavior.

On the private original Rev 17818 physical NAND, the default pad fix
prevents the normal OS from erroneously selecting host mode with a PC
cable configuration. HOME hot-plug now leaves the controller inactive;
it does not establish the normal PC device service. An earlier 45-second
virtual HOME hot-plug experiment did not enter device mode either. A
read-only execution trace also identified a battery MODE check (POWER_STS
bit 13, STMP3770 datasheet v1.04 Table 1125) in the nearby PHY power-down
path; no battery strap override was introduced as a USB workaround.

A private physical 39gII USB capture and existing stock client confirmed
the normal HID handshake, including its initial FE AA request, and a
USB 1.10 device descriptor. The native early USB window reported USB 2.00
at both tested speeds. Delivering the captured initial request at the
EP0 OUT prime boundary completed the control transfer but did not return
an application-level interrupt-IN report. Earlier Aspex main-OS HID
success records were from a different, modified runtime image; they are
useful for board and transport observations, not evidence of this stock
Rev 17818 normal-OS service working. A diagnostic run of a Rev 19148 SB
with the Rev 17818 NAND did not reach HOME and is not a matched-image
compatibility test. No proprietary firmware, capture or user objects
are included here.

After the board ID correction, the documented 970,000,000-slot HOME
calculation matches the prior validated HOME frame pixel-for-pixel.
The cold USB enumeration and suspend/resume probe still passes. The
original raw NAND digest is unchanged. Normal-OS USB connectivity and
verified object transfer remain open; no full peripheral qualification
or CLI-integration readiness is claimed.

An isolated alternate battery-mode experiment also left the normal USB
controller inactive. The experimental strap change was reverted.

## Independent OCROM backing

The functional NAND/SB loader and direct mask-ROM reset are distinct boot
origins. The native API `aspem_machine_attach_ocrom` accepts a caller-owned
64 KiB OCROM image before loading a boot image, copies it into read-only
physical backing, and does not execute its reset vector. The CLI accepts
`--ocrom FILE` together with `--nand`, `--sb`, or `--sram`; `--rom` remains
the direct reset-vector path. An attached ROM persists across NAND power
cycles, while functional reset side effects remain active. Size checking
is not a ROM authenticity check. No proprietary ROM is bundled.

A synthetic native ARM program successfully walks a DFLPT first-level
entry and a coarse second-level table stored in attached OCROM, then reads
its mapped test word. This verifies the memory path, not the actual mask
ROM contents. Native and CLI contracts cover read-only ownership, size
validation, direct ROM boot, NAND power cycling with backing, and missing
backing diagnostics. The CLI fails explicitly when a run reads the
zero-filled placeholder instead of silently accepting an exception loop;
its JSON includes `ocrom.backed`, `unbacked_reads`, and the first physical
address of such an access. An unaccessed placeholder does not certify
hardware accuracy.

The existing main-branch functional path still boots the private physical
Rev 17818 NAND and reproduces the earlier 970-million-slot HOME calculation
frame byte-for-byte, with no unbacked OCROM reads. The input NAND hash is
unchanged. Investigation of DIGCTL byte lanes identified a separate
hardware-accuracy issue: correcting CHIPID subword reads changes stock
initialization and exposes a real OCROM dependency. That correction is
qualified separately on `hardware/ocrom-dependency`, rather than silently
regressing the usable main branch. The earlier HOME results do not qualify
the corrected chip-identification path, and normal USB connectivity is
still not qualified.

## Strict hardware branch: DIGCTL byte lanes (2026-12-13)

Byte and halfword reads select their little-endian lane within a DIGCTL
register rather than interpreting the low address bits as an SCT alias.
In particular, the high halfword of CHIPID returns PRODUCT_CODE 0x37b0;
actual nonexistent SCT aliases remain absent. Subword write behavior is
not changed by this correction.

With corrected reads on the private physical Rev 17818 NAND, the original
SB still passes its existing integrity checks, executes all 18 commands,
and returns from CALL after 5,172,242 guest instructions. In the subsequent
OS execution it sets TTB to DFLPT (0x800c0000) and installs a coarse table
reference in OCROM. The first unbacked physical read is 0xffff13c0; the
unbacked placeholder cannot supply the second-level descriptor. A read of
the virtual ROM page faults, followed by faults fetching the high exception
vectors. With the new diagnostic the CLI returns failure after the first
million post-boot slots instead of reporting a completed budget. The
private input NAND remains unchanged. No ROM bytes, descriptors or guest
execution results have been invented to conceal the failure.

At that checkpoint a matching 64 KiB mask-ROM image was missing, so the
synthetic MMU/ROM tests did not qualify the original firmware's corrected
boot path. See the subsequent qualification below.


## Original OCROM qualification (2026-12-14)

A user-supplied original 64 KiB OCROM from the same physical Rev 17818
calculator was independently checked against the two-pass acquisition digest.
The unchanged physical NAND and chip identity 0x37b00002 now complete the
strict DIGCTL/DFLPT/MMU initialization path: 18 SB commands, one returning
CALL, original splash, Apps/HOME, and a visible `2+3 = 5` result. No unbacked
ROM accesses occurred. The 2.11-billion-slot OFF/ON lifecycle reproduced
that HOME frame byte-for-byte and exported a virtual physical ECC4 NAND.
The original NAND and OCROM input digests remained unchanged. This qualifies
functional boot with attached ROM backing, not direct mask-ROM reset or
cycle-accurate boot. Neither proprietary image is distributed.

The original OS also enumerates the normal PC device after HOME hot-plug,
without any guest patch or direct controller mode write. Reproduce with the
matching private inputs:

```sh
build/native/aspem-cli --nand Rev17818.bin 1250000000 \
  --nand-format stmp3770-ecc4 --nand-profile h27u1g8f2b-cs0 \
  --chip-id 0x37b00002 --ocrom ocrom.bin --json \
  --key 700000000:home:5000000 --usb-enumerate-at 750000000 \
  --usb-suspend-resume
```

The returned device identifies USB 1.10 (03f0:d507), unlike the separate
USB 2.00 early-boot service. Configuration and the guest's HID report
readback after suspend/resume succeed. The delayed probe shares the
ordinary input scheduler and the same bounded standard enumeration path;
its JSON reports `usb.attach_slot`. Cold attachment remains supported.

Standard runtime HID output reports and interrupt-IN responses are now
observed. The initial application handshake returns ACK/completion frames,
but a subsequent identity/directory experiment receives unexpected or
missing application replies. Exact object directory and program/file
round-trip are not yet qualified. USB transport success alone does not
establish that application data transfer has completed. No application
reply was synthesized to conceal this remaining failure.

## Stock HID object round-trip (2026-12-14)

The coarse 5 ms host-side delay between EP0 SETUP, OUT data and status
was the cause of the observed command-reply displacement in the tested
stock session. CPU observations showed that the next received report
could be cleared before it was consumed. Full-speed negotiation and
additional post-completion polling alone did not fix it. The generic
`UsbProbe::control_write` services a ready descriptor immediately and
advances guest execution in 100-slot increments only on NAK, with the
caller's execution budget. It supports one EP0 packet and validates the
data count and zero-length status. Standard enumeration is unchanged.
The synthetic host/device fixture independently checks exact DMA data,
status completion and the exhausted-budget path.

With the matching private Rev 17818 NAND and OCROM, the unmodified
normal-mode device returned the expected handshake and 18-byte identity,
then a complete 58-entry object directory. Two ordinary test Programs of
84 and 444 UTF-16 source bytes were separately uploaded to fresh virtual
NAND copies and read back byte-for-byte. Both sessions listed 59 objects
after upload. The 444-byte source required eight outgoing HID reports.
The original input files were unchanged and no unbacked OCROM reads
occurred. Neither the original inputs nor captured user objects are
published. This is functional stock object transfer, not a claim of
arbitrary file support or physical USB timing accuracy.

A larger multi-report Program transfer remains unqualified. Two roughly
3 KiB attempts stopped accepting control writes at continuation 24 and
31 respectively, despite different polling intervals and a longer budget.
The failure appeared at approximately two seconds after enumeration, with
the controller still running in device mode and the port enabled.
Full-speed negotiation reproduced the latter result. A separate successful
short object round-trip followed by three seconds of idle also failed its
next identity request. This isolates a sustained-session issue; a fixed
report-count or size limit is not established.

A separate 84-byte Program round-trip passed physical-cable detach and
reconnect in the virtual board, including normal-mode enumeration, fresh
application handshake, identity and exact source readback. After normal
stock OFF, ON/C restart and another reconnect, the same Program source
was again read back exactly. No unbacked OCROM accesses occurred. This
qualifies reconnect and stock power-cycle persistence for the tested
short object, not arbitrary long sessions. The new host helper is not
yet exposed as a general interactive CLI feature.

## Sustained stock USB session qualification (2026-12-14)

The previously observed two-second failure coincided with the first
14-bit FRINDEX wrap (2.048 virtual seconds). Before the wrap, the stock
OS serviced USB status normally; afterward USBSTS remained at 0x88
(SOF and Frame List Rollover), and the next SETUP was not consumed.
FRI is a host periodic-schedule event, not a device-mode received-frame
event. The controller now wraps the device frame number without
asserting FRI. The original host-mode rollover behavior is unchanged.
The synthetic regression covers both full- and high-speed device
rollover, interrupt state, and continued SOF reception.

On the same private Rev 17818 NAND/OCROM pair, the repeated-identity
test that formerly failed at the seventh query completed all 14
queries. The previously failing 3,008-byte Program transferred in both
directions with exact source readback and the expected directory count.

A separate 16,384-byte ordinary test Program was uploaded and read
back exactly. Its reply comprised 267 HID reports, exercising the
continuation sequence wrap. The same object was then read back exactly
after 30 seconds of connected idle, after detach/reconnect and a fresh
application handshake, and after stock OFF/ON followed by reconnection.
All these stages completed in one virtual board lifecycle. Original
NAND/OCROM digests remained unchanged; there were no unbacked OCROM
accesses. No guest patch, application reply synthesis, or proprietary
input publication was used.

The known sustained-session blocker is resolved for this original-OS
workflow. The native peripheral baseline is ready for interactive CLI
integration; this evidence does not claim arbitrary object formats,
unlimited object length, physical USB timing, or calculator-to-calculator
host-mode support. The user-facing object-transfer CLI remains to be
implemented.

## Shared stock object management (2026-12-14)

The production Agent storage API, on the private Rev 17818 NAND/OCROM pair,
returned 58 original directory entries. Read and export of a 78-byte Program
matched exactly; live CPU status, raw LCD digest and virtual NAND digest were
unchanged. Existing output refused replacement. Separate Program imports of
410 and 16,384 UTF-16LE source bytes passed immediate readback and increased
the directory to 60 entries. A duplicate-name import was rejected without
altering the live status or LCD. Source NAND/OCROM hashes were unchanged.

A forced cold restart immediately after large import retained the directory
entry but returned a zero-length Program source. This is not a durable-save
success. A separately imported 16,384-byte Program followed by normal original
Shift/ON-C OFF, confirmed powered-off state, and fresh ON/C boot read back all
16,384 bytes exactly. The frontend therefore distinguishes runtime readback
from persistence, reports the guest shutdown requirement, and does not silently
restart the guest after import. No imported Program was executed. Other object
formats are not qualified for import/export.

## TIMROT and common clock phase correction (2026-12-14)

The native timer service previously recovered its running count from a rounded
nanosecond deadline. A non-integral input tick could therefore read one count
higher immediately after reload. The TIMROT read path also stopped and rearmed
the timer, IRQ_EN changes reconfigured it, and CLKGATE lost its logical running
state. Repeated fractional periods accumulated the nanosecond rounding error.
The common service now retains the fractional tick phase, rounds only the event
deadline, and carries the residual across reload periods and native forks.
TIMROT RUNNING_COUNT reads are observational, IRQ_EN changes affect delivery
without reloading the count, and gate-only transitions pause/resume an active
channel without reviving an expired one-shot. Relative ROTCOUNT retains its
existing read-to-clear behavior. Existing USB GPTIMER visible-count semantics
are retained. These are corrections to the functional clock model, not a new
claim about exact silicon clock-domain crossings or the TIMROT reload offset.

Four new directed cases failed before the fix. The revised contract covers
initial/countdown observations, masked/pending/acknowledged interrupts on ICOLL
source 28, gate pause and fractional-phase continuation, and exact nominal
periods at six clock/prescale combinations. In particular 1024 modeled periods
at 32768 Hz expire at 31,250,000 ns, and 2400 at 24 MHz at 100,000 ns. A native
fork taken during a gated partial tick reaches the same expiry boundary in
both branches. These are simulated register/event observations, not measured
crystal accuracy on a physical calculator.

The matching private Rev 17818 NAND/OCROM booted HOME; the LCD showed `2+3=5`
after 835,172,242 slots. The normal stock storage API listed 58 entries without
changing the live status or LCD digest; a 72-byte new Program imported and read
back exactly, increasing the count to 59. No unbacked OCROM reads occurred and
both source-image digests remained unchanged. This run verifies immediate
runtime object readback, not durable save of the newly imported Program.

## PWM compare, pending configuration and XTAL gate (2026-12-14)

The STMP3770 product data sheet v1.04 (2008-03-14), sections 4.8.6 and
20.2–20.4, describes two compare fields, ordered ACTIVE/PERIOD programming,
boundary-latched parameters and both the upstream and module clock gates.
Reference: https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The old model ignored the start compare, retained a stale divider after a
boundary update, missed a pending update when the 16-bit counter wrapped,
and rounded the /1024 clock rate to integer Hz. It also ignored the
CLKCTRL XTAL PWM gate. PWM now uses half-crystal ticks (48 MHz) and integer
intervals, including the MATT half-cycle, so all eight dividers remain exact
at nominal XTAL frequency. An expiry callback can replace its next interval
without discarding fractional tick carry. PERIOD stages both registers while
cycling and commits the latest pair when stopped or at the next boundary;
ACTIVE alone does not commit. The upstream gate pauses the channel and
preserves its phase/output independently of the module gate. Forks preserve
both gate state and pending configuration. The compare window follows the
chapter 20.2 operational description (start inclusive, end inclusive); the
ACTIVE bit-field wording differs on equality. No physical edge capture or
analog backlight/clock-transition qualification is claimed.

Seven directed PWM cases failed on the preceding source and pass on the
new implementation. The extended contract tests all eight documented divider
codes, initial XTAL gating, ordered writes, maximum period, MATT exit, and
nested gates. A native fork taken with a fractional tick and pending divider
while the XTAL clock is stopped retains exact relative output-edge timing.
These are synthetic hardware-register tests, not a physical oscilloscope trace.

The same private original Rev 17818 NAND and OCROM booted successfully; a
read-only stock catalog contained 58 entries and preserved live status/LCD.
A fresh 74-byte Program imported and exported byte-for-byte, producing 59
entries. The initial rapid key sequence left a HOME edit expression; a separate
run with longer per-key intervals visibly completed `2+3=5` at 1,015,172,242
slots. This confirms functional HOME and immediate Program transfer, not
physical keyboard timing or newly imported durable storage. Neither original
image changed, and no unbacked OCROM reads were recorded.

The companion PWM2 correction separates analog output enable from counter
enable. Two additional directed tests cover a delayed LRADC enable without
a counter restart and synchronously enabled channels with nonoverlapping
compare windows. This is the digital output-enable interpretation; analog
feedback dynamics remain unqualified.


## Fixed XTAL clock-domain propagation (2026-12-14)

CLKCTRL.XTAL now drives the TIMROT 32-kHz and DIGCTL 1-MHz gates as well
as the PWM gate. TIMROT uses the nominal 24 MHz / 750 clock described by
STMP3770 data sheet v1.04 section 4.4.12 and figure 7, rather than conflating
it with the RTC's 32.768-kHz crystal. The earlier TIMROT phase regression's
32768-Hz expectation is superseded by 32000 Hz; the derived sources and rotary
sampling frequency follow that correction. The data sheet's clock-domain
summary and detailed divider description are not wholly consistent; this is
an explicitly selected nominal model, not physical oscillator measurement.
The rotary sampling divider follows ROTCTRL.DIVIDER + 1 (chapter 18).

Closing the upstream TIMROT gate freezes only its derived low-speed counters
and rotary sampler, independently of the module gate. APBX always-tick and
PWM input sources are unaffected by this upstream gate. Reopening either gate
never restarts an expired one-shot or acknowledges a latched interrupt. Rotary
sampling retains its partial interval and debounce state during gate changes.
DIGCTL's MICROSECONDS counter follows the separate 1-MHz gate, including
fractional tick preservation and 32-bit wrap; HCLKCOUNT is independent.
Forks preserve both stopped clock domains and their phases. Existing explicit
counter-write behavior is retained. The TICK_ALWAYS nominal APBX rate and
physical synchronization delays remain approximate.

Six of seven newly directed Python cases fail on 273d89c and pass with these
changes. The expanded suite passed all 248 Python cases (27 unit, 173 other
contracts, 48 boot/GPMI-DMA/USB) and both native CTests. The native fixed-clock
fork regression verifies counter and interrupt continuation, microsecond wrap,
and independence after reopening both domains. The private Rev 17818 images
booted to HOME, visibly evaluated 2+3=5 at 1,015,172,242 slots, returned a
58-entry stock catalog without changing live state or LCD, and imported and
exported an 84-byte new Program exactly. The original image hashes remained
unchanged and unbacked OCROM reads were zero. This is functional stock OS
acceptance and immediate object readback, not new durable-save or physical
clock qualification.

## XBUS-to-TIMROT clock propagation (2026-12-14)

The STMP3770 data sheet v1.04 clock tree and TIMROT source selection
describe APBX-derived always-tick inputs. CLKCTRL.XBUS.DIV now changes
the rate of these channels to nominal 24 MHz / DIV / PRESCALE, rather
than leaving the timer at 24 MHz regardless of the register. The
native ptimer retains the exact rational rate and carries sub-tick
progress across divider changes; periodic deadlines round only to the
scheduler's integer nanoseconds. Retuning a gated timer does not restart
it, and an expired one-shot remains stopped. The 32-kHz and external
edge sources are not retuned. Forks preserve both the divider and phase.

Directed tests cover all four always-tick encodings, XBUS divisors up
to 1023, a non-integral Hertz rate (24 MHz / 7), running and gated
retunes, and independent fork deadlines. The TIMROT contract passes
28 cases; the two native CTests pass. These are nominal virtual-time
contracts, not physical clock measurements. This change deliberately
leaves XBUS BUSY behavior and other peripheral clock paths unchanged.
No new private-stock or physical-hardware acceptance is claimed here.

## ICOLL arbitration and acknowledgement (2026-12-14)

STMP3770 data sheet v1.04, sections 5.2–5.4 and Figures 12–15:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The prior model bypassed the two-HCLK vector calculation. The native
collector now schedules a two-tick one-shot and exposes the two observable
multicycle states without scheduling a separate event for every HCLK.
The holding register remains closed through arbitration and until VECTOR
acknowledgement. SOFTIRQ is ORed after the per-source hardware IRQ enable;
FIQ routing retains its independent input path. The selected priority is
latched when the request closes, rather than reread at service entry.
Level acknowledgements release the corresponding in-service bit; a higher
level can preempt a lower level, and an equal level remains pending.
The module gate pauses an in-flight vector calculation and suppresses
output delivery. The shared HCLK callback retunes both arbitration and
the existing four-clock soft-reset interval without restarting them.
Local reset retains external raw input levels and the actual HCLK rate.

The directed model checks cover the two 24 MHz boundaries (42 and 84 ns),
software-only requests, priority changes during a closed request,
nested level acknowledgement, gating, an HCLK divider change during
arbitration, and reset at 12 MHz. Native fork checks preserve the partial
clock phase and independently retune/acknowledge the two branches.
All 16 ICOLL contracts, all 261 Python tests and both native CTests pass
with Clang 18 Release. Existing same-level tie order is retained; the
manual does not specify all effects of priority reprogramming or module
gating during arbitration, so the documented captured-state behavior is
a model choice rather than a physical timing measurement. No new
private-stock or physical-hardware acceptance is claimed for this change.

## APBH/APBX descriptor retirement and module clock gate (2026-12-14)

STMP3770 data sheet v1.04, chapters 11 and 12, especially printed
pages 271, 274–275, 285, 338 and 341–342:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The independent module clock gate now retains queued work even when
SFTRST is clear. A block soft reset clears the DMA state and asserts
CLKGATE (reset completion is still modeled synchronously). Both the
immediate and WAIT4ENDCMD paths retire through the same routine: update
the semaphore and sticky completion status before admitting the next
descriptor. A zero PHORE blocks the next fetch regardless of its
SEMAPHORE bit, and the existing next pointer remains available when
software supplies another credit. The variable descriptor header is
three words; optional PIO words are read separately. DEBUG1 exposes
WAIT_END while a modeled peripheral completion is outstanding.

Eight new directed cases failed on the previous implementation and pass
with the correction. A ninth exercises APBX I2C END during module gating,
including independent IRQ mask/status delivery. A native fork checks
deferred GPMI END retirement and separate descriptor admission. The
older reserved APBX command test now provides two credits for two
decrementing descriptors, retaining all its original sense-path assertions.
All 270 Python tests and both native CTests pass with Clang 18 Release.
The current implementation still uses transaction-level transfers and
does not qualify DMA bus arbitration or reset-cycle latency. This is a
register-level model result, not physical timing measurement.

## NAND sub-arbiter and descriptor pointer validity (2026-12-14)

The STMP3770 data sheet v1.04 p. 271 defines NANDLOCK acquisition before
an atomic descriptor sequence and release only after the first
non-NANDLOCK command completes. APBH 4–7 share a modeled grant; other
APBH channels and APBX do not compete for it. The owner retains the
grant if PHORE is exhausted, and if the last command is waiting for
peripheral END. Resetting the owner releases it. Eligible queued NAND
channels are resumed in channel-number order at release, which is a
functional scheduler choice rather than a measured simultaneous-request
priority. Native fork copies both the owner and pending next address
validity. DEBUG1.LOCK and NEXTCMDADDRVALID follow these internal states
(pp. 310–311 and Table 346 for error status).

A numeric next address of zero is no longer interpreted as end-of-list:
CHAIN and the latched validity state govern fetching. SRAM at address
zero is tested through both bridges. Failed descriptor header or PIO
reads latch the channel AHB_ERROR_IRQ and do not retire the command.
The existing IRQ wiring and data-transfer error policy remain unchanged;
the dedicated aggregate error route is not established by the manual's
ICOLL Table 38. This does not qualify bus-cycle timing or all NAND
WAIT4READY/REQ arbitration cases.

Directed contracts cover all three competing NAND channels, exclusion
while an unlocked final command awaits END, owner reset, unrelated
channel service, zero-address chains and failed descriptor header
fetches. Native fork tests independently complete or reset the owner.
Clang 18 Release passes both CTests, 40 GPMI/DMA tests and all 278 Python
tests. No private original NAND/OCROM images were found in the retained
Aspem sandbox workspaces, so a new stock boot/USB acceptance run is not
claimed.

## RTC copy transactions and alarm domain (2026-12-14)

STMP3770 data sheet v1.04, Chapter 19, Figure 92, pp. 618–624:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The copy controller retains its active register and its nominal
375 us transfer deadline when another register is written. A local
SFTRST resets the digital RTC state and queues a shadow refresh from
the preserved analog masters; pending, uncommitted shadow writes can
be lost. The digital milliseconds/watchdog state resets independently.
The alarm compares the committed analog masters; the rising match
generates a digital status/interrupt only with the digital block
operating, or the existing analog wake request when powered down and
wake is enabled. The 1 ms status latches independently of its mask;
CLKGATE suppresses delivery without clearing the latched status.
The digital seconds counter follows the shared nominal 1 Hz pulse
rather than replacing an uncommitted shadow value with the analog
counter on every pulse.

All four new RTC contracts fail on the earlier implementation and pass
after these changes. The native fork regression preserves active
copy selection, deadline and queued writes independently in each
branch. The model still uses a nominal 1 ms tick and an approximate
copy duration; detailed oscillator-presence/selection, power-down
clock behavior, copy gate and reset-cycle latency are not qualified.
No new stock-firmware or physical-hardware timing claim is made.

## RTC independent seconds time base (2026-12-14)

STMP3770 data sheet v1.04, Figure 92, section 19.2 and Table 848:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The digital 1 kHz timer and analog 1 Hz seconds timer are separate.
PERSISTENT0's committed analog CLOCKSOURCE and oscillator enable bits
select whether the seconds time base can advance. A selected disabled
low-frequency oscillator halts seconds without halting the powered-on
digital millisecond timer. The default 24 MHz-derived seconds clock
stops during PMU shutdown unless XTAL24MHZ_PWRUP is set. An enabled
low-frequency source may continue independently of chip power.
The nominal correctly selected 31.250, 32.000 and 32.768 kHz options all
divide to 1 Hz; the model retains fractional seconds progress through
selection changes, gates, resets and native forks.

The optional oscillator is idealized when programmed on; actual board
crystal population, presence fuses, startup delay, frequency mismatch
and analog mux transient behavior are not modeled. Copy duration and
the separate functional AUTO_RESTART delay remain approximate. No new
private original-firmware or physical-hardware timing claim is made.

## I2C FIFO-paced APBX DMA (2026-12-14)

STMP3770 data sheet v1.04, Chapter 12 p. 338 and Chapter 21
section 21.2.3, Figure 109 (EEPROM DMA transaction):
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The APBX I2C channel now supports a request-driven data phase. The
peripheral advertises available FIFO capacity/occupancy at its byte
event boundaries. The DMA keeps the accepted byte offset and residue
until all data has actually moved; it neither discards a short write
nor fills the unreceived suffix with zero bytes. The I2C start phase
waits for its pending DMA address byte. TX refills and RX drains
according to FIFO state, including the last below-threshold receive
bytes. WAIT4ENDCMD retirement remains distinct from the data phase.
A frozen or gated DMA channel retains its residue while the I2C engine
continues until its FIFO cannot progress. A short early NACK abandons
the unfinished data phase without a successful completion IRQ, leaving
the residual count and semaphore credit for software recovery.

Two parameterized 21-byte EEPROM DMA roundtrips exercise TX and RX
freeze/module gate and a three-descriptor receive chain. Another case
checks early NACK and channel reset. A native fork retains pending
transfer offset, FIFO, peripheral state and EEPROM contents; distinct
remaining TX data in the two branches yields distinct exact readbacks.
This is a FIFO/byte-event request model for I2C, not general AHB/APB
cycle arbitration or a complete model of every APBH/APBX peripheral.
No new stock-firmware or physical timing acceptance is claimed.

## I2C local clock gating and CPU-started DMA (2026-12-14)

The I2C controller's own CLKGATE pauses pending byte and bus-free
events, retaining their remaining nominal delay. On ungate it resumes
both events and reevaluates the FIFO DMA request. The peripheral
processor cannot start another event while the local clock is gated.
CPU writes that start RUN also service an already queued request-driven
DMA descriptor, even when no byte timer has yet been armed. The two
saved gate delays are carried through native forks.

The new contracts cover a CPU-configured descriptor without DMA PIO
words, RUN while gated, resumed data transfer, and precise event
boundaries before and after gating the first byte and bus-free events.
All I2C/DMA tests and the complete regression pass. These are
nominal-model time checks based on the existing 24 MHz timing model,
not measured silicon timing, and do not qualify every APBX clock
source or every DMA peripheral. No new private firmware acceptance
is claimed.

## Application UART request-paced DMA (2026-12-14)

STMP3770 data sheet v1.04, section 22.2.3 and Table 927:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

UARTAPP uses the same request-driven APBX data phase as I2C. It requests
one to four actual FIFO bytes, respecting UARTEN, direction enable,
DMA enable, FIFO enable and the UART local clock state for admission.
TX refill follows baud events; RX drains received characters rather than
manufacturing data on an empty FIFO. A still-asserted request can admit
another bounded burst only while it makes progress. The legacy four-byte
loopback contract now explicitly enables the DMA/FIFO and ungates UART.
A timed 39-byte loopback verifies RX buffer preservation while idle,
intermediate residue, both channel completions and exact readback across
multiple 16-byte FIFO capacities. This does not implement UART receive
timeout dummy-data/status semantics or physical serial input transport;
the preexisting UART timing model is nominal, not cycle accurate.

## SSP DMA request admission and word residue (2026-12-14)

STMP3770 v1.04, Chapter 16, Tables 751 and 763 (pp. 545–546,
553–554):
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

The SSP request callback now admits complete words only with DMA_ENABLE,
RUN, DATA_XFER, nonzero source clock and an ungated local block. The
descriptor direction must match READ. The word-length field encodes
bits minus one: field 7 uses one byte, fields 8 and 15 use two bytes.
The status request reflects those admission conditions. CPU configuration
and clock changes reevaluate a previously queued DMA descriptor.

Existing SSP DMA contracts now explicitly enable the data phase and
correct direction/width rather than relying on a disabled controller
moving bytes. Six parameterized cases cover the two SSP instances and
8/9/16-bit words, local and source gates, wrong direction, and the
residue of a three-word descriptor after the peripheral has accepted
only two. The unmatched suffix and completion credit remain unchanged
until software resets the channel. The existing serial DATA abstraction
is retained; real external device responses, serial bit timing and
full DMA termination semantics are not established by these tests.

## Bounded DMA descriptor dispatch (2026-12-14)

APBH/APBX descriptor retirement no longer recursively invokes the next
descriptor on the host stack. A controller drains pending channels in
bounded iterative service quanta, sharing opportunities among pending
channels and deferring a long or cyclic chain to an ordinary scheduler
timer. Descriptor addresses, semaphore credits, IRQ status, FIFO residue,
NAND ownership and WAIT4ENDCMD semantics remain independent. Freeze,
clock gate and channel reset prevent stale queued execution. Peer
requests raised by an active data burst can be serviced before further
bursts.

The service quantum is 256 channel-service operations and the continuation
delay is a nominal 1 microsecond. These are functional scheduling choices
to keep the emulator responsive, not measured STMP3770 bus timing or an
assertion of exact silicon arbitration priority. New APBH/APBX contracts
cover 600-descriptor chains, cyclic non-decrementing chains, progress of
a second channel, termination by changing the next descriptor, and reset
while a continuation is pending. The prior peripheral/DMA tests remain
passing. No new private original-firmware validation is claimed.

## GPMI WAIT_FOR_READY clock and transaction lifetime (2026-12-14)

STMP3770 data sheet v1.04, Table 603 (p. 412) defines the
DEVICE_BUSY_TIMEOUT in groups of 4096 GPMI_CLK cycles:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

Each GPMI wait now uses a one-shot input-cycle counter with fractional
phase, preserving remaining cycles across local/source gate and clock
rate changes. Zero timeout retains the existing no-expiry behavior.
A ready input observed while gated completes only when clock operation
resumes. For 8192 cycles, after 100020 ns at 24 MHz, 5791.52 cycles
remain; the corresponding expiry at 12 MHz is 482627 ns after ungate.
Local SFTRST cancels controller waits and resets controller registers,
without resetting the external NAND's command/page-buffer state or
forcing its ready input. Whole-machine reset retains the existing
external NAND initialization behavior.

A DMA descriptor generation is incremented on successful load and
channel reset. GPMI associates the descriptor generation with a wait
and checks ownership before blocking or delivering END. A reloaded
channel (including reuse of the same descriptor address) no longer
consumes an old completion. WAIT_FOR_READY does not mutate the
external NAND command state; only the matching second-stage command
is treated as confirmation, and a NAND RESET can abandon a prepared
program. DMA/GPMI component schemas are version 2; the scheduler
retains the new counter phases and device state retains generation
tokens. The GPMI codec also now accepts the actual 64-byte DATA FIFO
capacity rather than the old 16-word compatibility array size.

Six added contracts cover clock gating/rate change, reset, descriptor
reuse and NAND/controller command separation. A native fork completes
one branch on Ready and the other at the exact retained timeout.
The native portable component regression restores all 64 DATA bytes.
These are functional controller-clock and transaction semantics, not
a full asynchronous NAND-array model. Chip read/program/erase still
complete synchronously; implementing independent NAND operation
latencies (e.g. H27U1G8F2B Rev 1.2, Table 11) remains a priority.
No new physical-timing or private original-firmware claim is made.

## Independent NAND array operation timing (2026-12-14)

H27U1G8F2B Rev. 1.2, Tables 11–13 and sections 3.2–3.7:
https://www.farnell.com/datasheets/1605619.pdf
K9F1G08U0D Rev. 1.1, sections 2.8/2.10 and 5.7:
https://e2e.ti.com/cfs-file/__key/communityserver-discussions-components-files/100/3312.K9F1G08U0D_5F00_1.1.pdf

The NAND array has its own ordinary virtual-time timer, independent of
GPMI input-cycle wait counters. Read/program/erase confirmations initiate
an operation, lower R/B and expose a busy status. Completion transfers a
page into the read register, commits programmed bits or erases a block,
and raises R/B. Hynix uses 25 us read, 200 us program and 2 ms erase;
Samsung uses 40 us read, 250 us program and 2 ms erase. Read/reset
intervals use documented maxima and program/erase typical values.
The synthetic legacy profile shares one medium across CE aliases and
uses nominal Hynix intervals. The Hynix normal ready status is E0h
(Table 13); Samsung retains C0h. Busy is 80h with WP unasserted.
The externally supplied R/B level combines with the chip busy output.

Status selection does not overwrite latched row, pending page or operation.
Only STATUS and RESET are accepted while busy. A completed read can
resume data output after status polling via 00h without new addresses;
the output cursor advances across controller transfers. ECC consumes the
completed page register rather than bypassing the array read. The local
GPMI and digital-domain resets do not cancel internal chip operations,
but explicit NAND RESET cancels the operation and holds busy for a
deterministic 5/10/500 us read-or-idle/program/erase reset interval.
Power-off and whole-machine reset discard uncommitted array operations.
Media mutation is atomic at completion: interrupted programming/erase
does not model actual partially changed cells, wear, voltage ramps,
program disturb, precise tWB/tRR, cache operations or stochastic failure.
Existing ECC and one-way program-bit semantics remain in place.

Directed tests cover exact pre/post completion boundaries for both chip
profiles, status and invalid commands while busy, read resume, gate and
DMA wait, reset/power-off, and no premature ECC completion. Component
restore of a 75,001 ns elapsed program retains the precise remaining
124,999 ns deadline and independently commits the same page. The
previous unconfirmed page buffer, full FIFO, raw ECC4 and native fork
tests are retained with explicit NAND waits. 320 Python tests and four
CTest targets pass; no new original-firmware or physical timing claim.

## LCDIF and audio request-paced DMA (2026-12-14)

STMP3770 data sheet v1.04, section 17.2.3.2 (p. 569), Tables 971
and 991 (pp. 729, 752–753), Table 1027 (p. 782), Figure 125
(p. 777):
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

AUDIOIN, AUDIOOUT and SPDIF use request-driven DMA. ADC service begins
after eight FIFO words and retains available samples across descriptor
boundaries. DAC starts after initial full priming and refills on frame
events. DAC CTRL.WORD_LENGTH bit 6 is writable; reserved bit 10 is not.
SPDIF admits whole words within its four/eight-word capacity, drains
after RUN clears with WAIT_END_XFER, and reports underflow on the fourth
consecutive missing frame. Local gates prevent frame progress and DMA
requests. Nominal sample-event timers remain; fractional phase during
retuning, upstream audio clocks, DMAWAIT_COUNT and physical analog or
serial output are not qualified.

LCDIF system-mode DMA requires RUN, an ungated controller, the correct
direction and remaining COUNT or BYPASS. Linear full-packed transfers
are bounded by remaining panel words; sparse packing/swizzle retains
four-byte bus grouping. The actual accepted bytes determine residue.
PIO DATA respects RUN, gate, direction and COUNT. The panel DDRAM and
cursor are shared by PIO and DMA. This is a functional panel data path,
not a timed preload FIFO or cycle-accurate streaming model.

Eight new contracts cover multi-FIFO data, 16/32-bit audio, initial
fill, RX suffix preservation, SPDIF drain, and 8/16-bit LCDIF request
and readback. Legacy 64 KiB DMA fixtures now use actual LCDIF reads and
timed ADC capture, not unconfigured or wrong-direction zero-fill;
the SPDIF AHB error test uses its legal transmit direction. The DAC
fork regression compares actual ordered FIFO words after independently
modifying an unsent source word. No new private stock-firmware or
physical timing acceptance is claimed.

## USB packet-level device transfer and descriptor lifetime (2026-12-15)

STMP3770 data sheet v1.04, Chapter 9, Tables 314/316:
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf
Related ARC/ChipIdea device controller queue-head and transfer behavior:
https://docs.amd.com/r/en-US/ug585-zynq-7000-SoC-TRM/Endpoint-Queue-Head-Descriptor-dQH
https://docs.amd.com/r/en-US/ug585-zynq-7000-SoC-TRM/Rx-dTD-Completes
https://docs.amd.com/r/en-US/ug585-zynq-7000-SoC-TRM/dQH.ZLT-0-the-default-value

The existing descriptor-level virtual host API remains available.
The new native packet_in/packet_out entry points service one
non-isochronous packet, using dQH maximum packet length. Partial
transfers retain the active overlay, remaining byte count and
controller-owned offset across noncontiguous page pointers. The
original descriptor token is written at retirement. Repeated PRIME
does not replace a ready overlay. Retirement rereads the original
next link, allowing software to append a descriptor while the
current one is active, and does not overwrite the reserved word or
SETUP buffer. A successful short OUT retires the current descriptor
and fetches the next active one. Packet-level ZLT=0 waits for the
additional zero-length packet in both directions after an exact
full-packet end; ZLT=1 retires without it. The descriptor-level
host interface abstracts packet boundaries and ZLP.

Guest buffer faults or oversized OUT packets halt the active dTD,
retain actual remaining bytes, clear ready state and raise USBERR.
A too-small host-side IN buffer does not consume the guest descriptor.
Flush, reset and accepted SETUP invalidate affected endpoint progress
without inventing a successful completion; EP0 SETUP cancels a pending
address change. Suspend/resume retains in-progress transfers, and
PORTSC.PHCD prevents packet traffic while gated. USB state schema v2
stores the active byte offsets, so native fork retains packet progress.

Native regressions exercise cross-page IN/OUT, appended links, duplicate
PRIME, short packets, IN/OUT ZLT policies, buffer errors, reset, flush,
EP0 cancellation, PHCD and independent continuation after suspend/fork.
The packet API is a functional accepted-transaction model, not a wire
PHY model. It does not implement isochronous scheduling, packet CRC
retries, bus-speed arbitration, asynchronous prime/flush latency, or
current-page overlay pointer updates. The related controller's packet
rules are model assumptions, not measured STMP3770 silicon behavior.
The existing 328 Python tests and all four CTest targets pass. No fresh
private original-firmware or physical USB acceptance is claimed.

## UARTAPP in-flight character gating (2026-12-15)

The application UART now stops its pending transmit-byte event when
the local clock gate is asserted or UARTEN/TXE is disabled. The
remaining nominal character time is retained and resumes when the
controller is enabled again. Reset discards the pending event.
New baud configuration affects later characters, rather than
retiming a byte already in flight. The receive callback does not
admit host data while reset/gated or disabled. The new pause interval
is part of UARTAPP device schema v2. Tests pause a 3070 ns character
after 1000 ns and observe the resumed byte only after 2070 ns.
This is functional byte-level timing, not bit-level signal fidelity.


## DIGCTL USB controller clock domain

STMP3770 data sheet v1.04, Table 104 (p. 135) defines USB_CLKGATE as
reset-gated and specifically distinguishes the PHY wake IRQ from a clocked
USBCTRL reset indication. The model now routes DIGCTL gate changes to the
controller, preserves local timer phase, blocks packet admission and
descriptor priming while gated, and lets upstream reset/resume signal the
PHY independently. The external bus interval is modeled in virtual time;
a completed resume status is consumed when the controller clock returns.
An asserted reset is observed at ungate; a complete pulse missed by the
gated controller is not retroactively manufactured into URI.
The existing logical frame timer retains its local phase; this is not a
physical wire-clock or PLL-lock simulation. Register access remains
available for functional inspection; gated MMIO bus timing is not modeled.
Only synthetic hardware contracts are claimed here; private original
firmware acceptance must be repeated.


## USB PLL and PHY clock-domain startup

STMP3770 data sheet v1.04, Table 11 (p. 60), Figures 24–26
(pp. 191–192), Tables 323/329 (pp. 256–257, 260–261):
https://device.report/m/b72f6feb8d5f8546425c450bf3a42531e29dc4fcbd60f8a759c7644066128b1b.pdf

PLL lock is now a scheduler event 10 us after POWER assertion, not a
side effect of reading LOCK. Power loss cancels the pending deadline.
The USB clock domain requires the locked PLL, EN_USB_CLKS, ungated
UTMI PHY and ungated DIGCTL controller. Its logical 1 MHz local timers
retain their phase while the combined gate is closed. Normal device
traffic also requires the speed-specific PHY receiver and full-speed
driver power controls. Charger-shared bias circuits are not inferred
from PHY bits alone; unused PWD bits do not suppress traffic.
The PHY resume detector remains independent of these clocks and the
upstream bus interval is not paused by them.

Native regression tests exercise autonomous lock without a LOCK read,
fork during the 10 us acquisition interval, exact GPTIMER remaining
time across independently toggled source and UTMI gates, power cycle,
and full-speed receive-path power-down. The older PHY wake contract
now expects FPR/PCI only once the controller clock returns. These
are functional clock-domain contracts, not measured PLL/analog timing.

## USB clock-domain integration: original Rev 17818 acceptance

The exact clock-domain candidate `c0827ea` was built independently with
Clang 17 in Release/headless mode. A private original Rev 17818
interleaved-OOB NAND (138,412,032 bytes) and matching dual-pass OCROM
(65,536 bytes) were recovered from the owner's backup. Both original
inputs remained byte-identical throughout the runs. No ROM, NAND, user
objects, or snapshots are distributed.

- Native CLI: all 18 boot commands and the SB CALL returned; zero
  unbacked OCROM reads; CPU stop status 0. At HOME, normal virtual
  hot-plug enumerated HP USB 1.10 HID (03f0:d507), including configuration
  and report descriptors. The suspend/resume verification passed.
- Agent: a disconnected HOME session listed 58 original objects on a
  disposable fork without changing live session state or LCD digest.
  A new synthetic 16,384-byte UTF-16LE Program was imported, increasing
  the catalog to 59 entries. Independent readback matched every byte
  (SHA-256 0a34688d99ebe176ab57b4c5a53f9665a981577693b9473a61849749b0d6153a).
- Real guest snapshot: saved 277,462,362 bytes; advanced the guest by
  10,000,000 slots; restored and compared CPU, slot count, virtual time,
  activity, OCROM state and LCD digest. A fresh CLI process restored
  the same snapshot and continued the original guest.
- Normal stock Shift then ON/C shutdown, followed by four virtual
  seconds with zero additional executed CPU instructions, then fresh
  ON/C wake and HOME. The 59-entry catalog and exact 16 KiB synthetic
  Program were read back again with the same SHA-256. This verifies
  durability through guest OFF/ON, not arbitrary interrupted writes.
- GitHub Actions run 49353176646 passed 332 Python tests, all four CTest
  targets (including Qt smoke), formatting, lint, mypy and clang-tidy.

The original-firmware runs used the native Agent/CLI, not a manual Qt
acceptance session or a physical calculator. The oscillator/PLL timing
remains functional and nominal; real electrical timing and other
firmware revisions are not established by these results.


## Architectural exception capture and lossless compact snapshot acceptance

The private previous Rev 17818 ASPFILE1/ASPSNAP v1 snapshot was loaded with
the new implementation and saved as v2. File size decreased from
277,462,362 to 139,050,330 bytes (one identical 138,412,032-byte NAND
copy removed); save consumed 0.298 host seconds in the native container.
No original ROM or NAND bytes were modified. A fresh Agent process
restored the compact snapshot with the same status and LCD digest.
The stock HID catalog still had 59 objects and PLLTEST readback exactly
matched the synthetic 16,384-byte Program (SHA-256
0a34688d99ebe176ab57b4c5a53f9665a981577693b9473a61849749b0d6153a).
Independent old/new snapshot continuations of 10,000,000 slots had
identical CPU/session status, LCD digest and all 56 exception records
(IRQ, data abort, prefetch abort), with no overwritten records.
This checks continuation, not a claim that every recorded abort is
unexpected or a complete validation of all original firmware behavior.
Native regression tests separately cover six architectural exception
vectors, ARM high vectors, interrupt-only and failed-fetch slots,
breakpoint/step ordering, erased media and divergent storage fallback.

## Desktop, passive inspection and data trace acceptance (aa596ce)

The original Rev 17818 Hynix NAND and matching OCROM were loaded on Linux
x86-64 with GCC 14 and Qt 6.8.2. The first short tap sequence did not leave
the application library. After the guest had settled, a second HOME and
`2 + 3 Enter` sequence produced the visible result 5 in the original OS.
The saved result at 1,250,172,242 total slots opened in both the Chinese
calculator and English developer views. The latter reported zero missing
OCROM reads. The raw LCD SHA-256 for this particular input history was
`8a84551402905ecd78ab610b86748d62ef878f7121c151f3082a306601e50eb9`.
A fresh boot with another backup, history or key schedule may differ.

The reproducible SDK check below was run with that private result state.
Omit the restore option to exercise the tool's independent cold-start schedule.
Review the LCD separately when using a new backup. Use `--expected-lcd` to
assert an established raw frame digest.

```sh
PYTHONPATH=python python tools/stock_acceptance.py \
  --exe build/native/aspem-cli --nand Rev17818.bin --ocrom ocrom.bin \
  --restore-state result.aspstate
```

- The inspector enumerated 27 devices and 359 named diagnostic fields.
  Reading them left the live machine status unchanged. Native contracts
  separately compare the complete serialized machine before and after
  inspection.
- From a common snapshot two processes executed 50 million more slots.
  With CPU data tracing on and off, CPU, slots, activity, OCROM status
  and LCD digest matched. Of 11,505 transfers, 1,024 remained in the
  bounded ring and 10,481 were overwritten.
- Catalog listing left the live status unchanged. A new 82-byte synthetic
  Program was uploaded through normal stock HID, increased the count
  from 58 to 59, and matched every byte on a separate read. Both input
  file digests were identical before and after. This checks an immediate
  readback on virtual media. Physical hardware and arbitrary object
  types were outside this run.

## Exported NAND cold readback with the desktop candidate

A separate Rev 17818 test used the installed SDK wheel, restored the HOME
result and imported an 82-byte UTF-16LE test Program. The session reported
`powered_off=true` and `display_on=false` after Shift and ON/C. The export
contained 138,412,032 bytes. A new CLI process booted the exported NAND with
the same OCROM and no saved state. The new catalog had 59 entries. All 82
Program bytes matched the original payload after this cold boot. SHA-256
checks of the original NAND and OCROM still matched. The optional
`--cold-readback` switch in [the acceptance tool](../tools/stock_acceptance.py)
repeats this procedure with a fresh temporary Program name.

## Function app from the saved Chinese HOME state

The normal sequence Symb, variable, square, Enter, Plot, Num, Home was
replayed on Rev 17818 with 10 million slots held and 25 million slots
released per key. The four views each received another 50 million slots.
F1 was initially empty. The original Plot screen showed a parabola with
its vertex on the origin. Num displayed 0, 0.01, 0.04, 0.09, 0.16 and
0.25 for X from 0 to 0.5 in steps of 0.1. HOME returned to the original
frame digest. No unbacked OCROM reads were reported. The fixture-dependent
hashes live in [stock_function.py](../tools/stock_function.py).
