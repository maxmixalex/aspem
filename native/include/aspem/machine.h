/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ASPEM_MACHINE_H
#define ASPEM_MACHINE_H
#include "aspem/arm926.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct NativeMachine AspemMachine;
typedef struct {
    size_t dram_bytes;
    const char* nand_profile;
    const uint8_t* nand_image;
    size_t nand_size;
    uint32_t chip_id;
} AspemMachineConfig;
typedef struct {
    uint32_t entry, argument;
    int ncb_block, ldlb_block;
} AspemBootInfo;
typedef struct {
    uint32_t commands_executed, calls_returned;
    uint64_t call_steps;
    char message[160];
} AspemBootProgress;
void aspem_machine_boot_progress(const AspemMachine* machine, AspemBootProgress* progress);

bool aspem_machine_load_sb(AspemMachine* machine, const uint8_t* data, size_t size,
                           AspemBootInfo* info);
bool aspem_machine_boot_nand(AspemMachine* machine, AspemBootInfo* info);
bool aspem_machine_read_nand(const AspemMachine* machine, size_t offset, uint8_t* data,
                             size_t size);
#define ASPEM_LCD_WIDTH 256
#define ASPEM_LCD_HEIGHT 128
AspemMachine* aspem_machine_create(const AspemMachineConfig* config);
/* Explicit physical 65536 x 2112-byte STMP3770 ECC4 serial NAND backing.
 * The source is copied. NAND read/export APIs preserve this physical layout.
 * The ordinary constructor continues accepting decoded data/OOB images. */
AspemMachine* aspem_machine_create_ecc4(const AspemMachineConfig* config);
void aspem_machine_destroy(AspemMachine* machine);
/* Independent in-process copy at a completed host-call boundary. No source
 * file is opened or written; caller owns the returned machine. NULL on
 * incompatible device topology or failed construction. Not a disk format. */
AspemMachine* aspem_machine_fork(const AspemMachine* machine);
/* Versioned, uncompressed, self-contained machine state at a completed
 * host-call boundary. Includes private ROM/NAND contents. Restore creates
 * a new machine, without booting or mutating any live instance. Intended
 * for trusted locally produced snapshots, not untrusted downloaded files.
 * The digest detects accidental corruption, not authenticity. */
size_t aspem_machine_snapshot_size(const AspemMachine* machine);
bool aspem_machine_snapshot_save(const AspemMachine* machine, uint8_t* bytes, size_t size);
AspemMachine* aspem_machine_snapshot_restore(const uint8_t* bytes, size_t size);
bool aspem_machine_load_sram(AspemMachine* machine, const uint8_t* data, size_t length,
                             uint32_t entry);
/* Attach exactly 64 KiB of caller-supplied OCROM before loading a boot
 * image. Copies the bytes; does not execute ROM or change the boot source. */
bool aspem_machine_attach_ocrom(AspemMachine* machine, const uint8_t* data, size_t length);
/* Direct ROM boot begins at the hardware reset vector. */
bool aspem_machine_load_rom(AspemMachine* machine, const uint8_t* data, size_t length);
typedef struct {
    uint64_t unbacked_reads;
    uint32_t first_unbacked_address;
    bool backed;
} AspemOcromStatus;
/* Lifetime bus-read diagnostics, including MMU table walks. An unbacked ROM
 * retains the zero-filled placeholder for synthetic hardware contracts only. */
void aspem_machine_ocrom_status(const AspemMachine* machine, AspemOcromStatus* status);
bool aspem_machine_read(AspemMachine* machine, uint32_t address, unsigned width, uint32_t* value);
bool aspem_machine_write(AspemMachine* machine, uint32_t address, unsigned width, uint32_t value);
bool aspem_machine_run(AspemMachine* machine, uint64_t steps);
/* Stop before a scheduler slot whose CPU PC matches a breakpoint. A hit is
 * successful, with fewer slots consumed. No checks on ordinary run calls. */
bool aspem_machine_run_until(AspemMachine* machine, uint64_t steps, const uint32_t* addresses,
                             size_t count, bool* hit);
/* Masked register equality at a virtual PC before a runnable slot.
 * register_index 0..15 selects R0..R15, 16 selects CPSR; mask=value=0
 * means unconditional. No memory/MMIO reads are performed. */
typedef struct {
    uint32_t address, register_index, mask, value;
} AspemBreakpoint;
bool aspem_machine_run_until_breakpoints(AspemMachine* machine, uint64_t steps,
                                         const AspemBreakpoint* breakpoints, size_t count,
                                         bool* hit);
/* CPU data watchpoints only: successful aligned virtual/physical data
 * transfers, excluding instruction fetches, page-table walks, DMA and
 * host inspection. access bit 0 = read, bit 1 = write. Ranges overlap by
 * byte. Report the first matching transfer, stop after its scheduler slot
 * (including remaining transfers of the same instruction). */
typedef struct {
    uint32_t address, length, access;
    bool physical;
} AspemWatchpoint;
typedef struct {
    bool hit, write;
    uint32_t index, pc, virtual_address, physical_address, width, value;
} AspemWatchHit;
bool aspem_machine_run_debug(AspemMachine* machine, uint64_t steps,
                             const AspemBreakpoint* breakpoints, size_t count, bool* hit,
                             const AspemWatchpoint* watches, size_t watch_count,
                             AspemWatchHit* watch_hit);
/* Record an actual instruction fetch and the CPU state after its step.
 * IRQ-only, sleep and failed-fetch slots have no instruction record.
 * The callback is valid only during this synchronous run and must not
 * re-enter the machine. A successful step need not mean instruction
 * retirement (e.g. a guest data abort). */
typedef struct {
    uint64_t slot, time_ns;
    uint32_t pc, physical, opcode, cpsr, next_pc, width;
    bool step_ok;
} AspemTraceEntry;
typedef void (*AspemTraceFn)(void* opaque, const AspemTraceEntry* entry);
bool aspem_machine_run_traced(AspemMachine* machine, uint64_t steps,
                              const AspemBreakpoint* breakpoints, size_t count, bool* hit,
                              const AspemWatchpoint* watches, size_t watch_count,
                              AspemWatchHit* watch_hit, AspemTraceFn trace, void* opaque);
/* An architectural exception actually entered by the CPU, not an IRQ
 * line transition or emulator diagnostic stop. Offset identifies the
 * ARM vector (0x04 UND, 0x08 SVC, 0x0c PABT, 0x10 DABT, 0x18 IRQ,
 * 0x1c FIQ). For aborts, status is the raw CP15 fault status and address
 * is the faulting PC (prefetch) or DFAR (data). Other fault fields are zero. */
typedef struct {
    uint64_t slot, time_ns;
    uint32_t pc, vector_offset, vector, link, cpsr, next_cpsr, fault_status, fault_address;
} AspemExceptionTraceEntry;
typedef void (*AspemExceptionTraceFn)(void* opaque, const AspemExceptionTraceEntry* entry);
/* Optional callbacks share one slot timeline. A fetched instruction is
 * emitted before any exception entry from that instruction. */
bool aspem_machine_run_event_trace(AspemMachine* machine, uint64_t steps,
                                   const AspemBreakpoint* breakpoints, size_t count, bool* hit,
                                   const AspemWatchpoint* watches, size_t watch_count,
                                   AspemWatchHit* watch_hit, AspemTraceFn trace,
                                   AspemExceptionTraceFn exception, void* opaque);
// CPU data transfers are reported as they succeed, in bus order. Fetch,
// host inspection, MMU table walks and DMA do not generate these events.
typedef struct {
    uint64_t slot, time_ns;
    uint32_t pc, virtual_address, physical_address, value, width;
    bool write, thumb;
} AspemDataTraceEntry;
typedef void (*AspemDataTraceFn)(void* opaque, const AspemDataTraceEntry* entry);
bool aspem_machine_run_observed(AspemMachine* machine, uint64_t steps,
                                const AspemBreakpoint* breakpoints, size_t count, bool* hit,
                                const AspemWatchpoint* watches, size_t watch_count,
                                AspemWatchHit* watch_hit, AspemTraceFn trace,
                                AspemExceptionTraceFn exception, AspemDataTraceFn data,
                                void* opaque);
/* Passive CPU inspection. USR and SYS share one bank (mode 0x10).
 * R8-R14 are the effective registers of each bank, including active values.
 * Only valid TLB entries are returned, in hardware-model search order. */
#define ASPEM_DEBUG_BANK_COUNT 6u
#define ASPEM_DEBUG_TLB_COUNT 72u
typedef struct {
    uint32_t mode, r8_r14[7], spsr;
    bool has_spsr;
} AspemDebugBank;
typedef struct {
    uint32_t slot, virtual_base, physical_base, mask, ap, domain;
    bool preserved;
} AspemDebugTlb;
typedef struct {
    AspemArmState cpu;
    AspemDebugBank banks[ASPEM_DEBUG_BANK_COUNT];
    AspemDebugTlb tlb[ASPEM_DEBUG_TLB_COUNT];
    size_t tlb_count;
    uint32_t lockdown, next_victim;
} AspemDebugCpu;
bool aspem_machine_inspect_cpu(const AspemMachine* machine, AspemDebugCpu* state);
/* Preview a single virtual-address translation without a real bus access.
 * Fault is an MMU protection/descriptor fault, not a host inspection failure.
 * TABLE_UNAVAILABLE means the passive walker could not inspect a descriptor.
 * A successful translation does not imply the target physical bus responds. */
typedef enum { // NOLINT(performance-enum-size)
    ASPEM_TRANSLATION_OK,
    ASPEM_TRANSLATION_FAULT,
    ASPEM_TRANSLATION_TABLE_UNAVAILABLE,
    ASPEM_TRANSLATION_UNSUPPORTED_ENDIAN
} AspemTranslationStatus;
typedef enum { // NOLINT(performance-enum-size)
    ASPEM_TRANSLATION_IDENTITY,
    ASPEM_TRANSLATION_TLB,
    ASPEM_TRANSLATION_WALK
} AspemTranslationSource;
typedef struct {
    AspemTranslationStatus status;
    AspemTranslationSource source;
    uint32_t address, mva, physical, fault_status, table_address;
    int32_t tlb_slot; /* -1 when there was no cached match. */
} AspemDebugTranslation;
/* access: 0 read, 1 write, 2 instruction fetch. user selects privilege. */
bool aspem_machine_inspect_translation(const AspemMachine* machine, uint32_t address,
                                       unsigned access, bool user, AspemDebugTranslation* result);
/* Device inventory and selected passive, named diagnostic fields (not MMIO
 * reads). Names refer to static strings owned by the library. A return count
 * larger than capacity indicates truncation; zero means no field view yet. */
typedef struct {
    uint32_t base, size;
    const char* name;
} AspemDebugDevice;
typedef struct {
    const char* name;
    uint64_t value;
} AspemDebugField;
size_t aspem_machine_inspect_devices(const AspemMachine* machine, AspemDebugDevice* devices,
                                     size_t capacity);
size_t aspem_machine_inspect_fields(const AspemMachine* machine, uint32_t base,
                                    AspemDebugField* fields, size_t capacity);
/* Read one aligned ARM (4-byte) or Thumb (2-byte) instruction from guest
 * backing memory. Virtual inspection uses current fetch permissions and TLB,
 * but never mutates the live CPU, TLB, peripheral registers or scheduler. */
bool aspem_machine_inspect_instruction(const AspemMachine* machine, uint32_t address,
                                       bool virtual_address, bool thumb, uint32_t* physical,
                                       uint32_t* opcode);
/* Side-effect-free physical backing read: SRAM mirrors, DRAM, supplied ROM.
 * Rejects MMIO, synthetic page tables, unbacked ROM and cross-region reads. */
bool aspem_machine_peek(const AspemMachine* machine, uint32_t address, uint8_t* data,
                        size_t length);
bool aspem_machine_advance(AspemMachine* machine, uint64_t ns);
bool aspem_machine_next_event(AspemMachine* machine);
uint64_t aspem_machine_time(const AspemMachine* machine);
uint64_t aspem_machine_slots(const AspemMachine* machine);
typedef struct {
    uint64_t gated_slots;
    bool clock_running, irq, fiq;
    bool display_on;
} AspemActivity;
void aspem_machine_activity(const AspemMachine* machine, AspemActivity* activity);
/* Functional PMU shutdown, distinct from ordinary CPU WFI. */
bool aspem_machine_powered_off(const AspemMachine* machine);
/* Channel 0: debug UART; channel 1: application UART. Captures completed TX bytes.
 * Return retained length, optionally copy at most capacity bytes. */
size_t aspem_machine_serial(const AspemMachine* machine, unsigned channel, uint8_t* data,
                            size_t capacity, uint64_t* dropped);
void aspem_machine_state(const AspemMachine* machine, AspemArmState* state);
bool aspem_machine_input(AspemMachine* machine, uint32_t base, const char* bank, unsigned index,
                         bool level);
/* Matrix key: row*8+column, 10 rows by 5 columns; ON/C is code 80. */
bool aspem_machine_key(AspemMachine* machine, unsigned key, bool pressed);
/* Passive external board input observation, including after state restore.
 * Key mask bits use the same board key codes as aspem_machine_key. */
typedef struct {
    uint64_t keys[2];
    uint32_t battery_adc;
    bool usb_connected;
} AspemBoardInputs;
bool aspem_machine_board_inputs(const AspemMachine* machine, AspemBoardInputs* inputs);
/* Native diagnostic stop, timer fault or unbacked mask-ROM access. */
bool aspem_machine_faulted(const AspemMachine* machine);
/* One external PC cable drives POWER VBUS, USB PHY and OTG inputs. The
 * HP39GII board USB ID GPIO stays high when unplugged or connected to a PC.
 * Attachment alone does not imply enumeration. */
bool aspem_machine_set_usb_connected(AspemMachine* machine, bool connected);
/* Virtual upstream USB host, at the descriptor transaction level. Each IN or
 * OUT call services at most one guest dTD; callers schedule guest execution
 * between requests. No guest memory address is supplied by the host. */
typedef enum { // NOLINT(performance-enum-size)
    ASPEM_USB_OK = 0,
    ASPEM_USB_NAK,
    ASPEM_USB_STALL,
    ASPEM_USB_DISCONNECTED,
    ASPEM_USB_BUFFER_SIZE,
    ASPEM_USB_ERROR
} AspemUSBResult;
AspemUSBResult aspem_machine_usb_reset(AspemMachine* machine, bool asserted, bool high_speed);
/* Stop upstream SOF and traffic; after 3 ms signal suspend. Clear idle to
 * cancel pending suspend or initiate a 20 ms host resume sequence. */
AspemUSBResult aspem_machine_usb_idle(AspemMachine* machine, bool idle);
AspemUSBResult aspem_machine_usb_setup(AspemMachine* machine, unsigned address,
                                       const uint8_t setup[8]);
AspemUSBResult aspem_machine_usb_in(AspemMachine* machine, unsigned address, unsigned endpoint,
                                    uint8_t* data, size_t capacity, size_t* actual);
AspemUSBResult aspem_machine_usb_out(AspemMachine* machine, unsigned address, unsigned endpoint,
                                     const uint8_t* data, size_t length, size_t* actual);

/* Explicit one-packet device-mode IN/OUT, honoring dQH max packet size,
 * short-packet retirement and ZLP termination. Non-isochronous only;
 * no wire-level timing. */
AspemUSBResult aspem_machine_usb_packet_in(AspemMachine* machine, unsigned address,
                                           unsigned endpoint, uint8_t* data, size_t capacity,
                                           size_t* actual);
AspemUSBResult aspem_machine_usb_packet_out(AspemMachine* machine, unsigned address,
                                            unsigned endpoint, const uint8_t* data, size_t length,
                                            size_t* actual);

/* Raw 12-bit physical battery ADC input; sampled only by guest conversions. */
bool aspem_machine_set_battery_adc(AspemMachine* machine, unsigned code);
/* The molded status segments live outside the 256 x 128 matrix.
 * The four battery bits describe individual bars, not an ADC percentage. */
#define ASPEM_ANN_LEFT (1u << 0)
#define ASPEM_ANN_RIGHT (1u << 1)
#define ASPEM_ANN_UPPER (1u << 2)
#define ASPEM_ANN_LOWER (1u << 3)
#define ASPEM_ANN_BUSY (1u << 4)
#define ASPEM_ANN_TX (1u << 5)
#define ASPEM_ANN_RX (1u << 6)
#define ASPEM_ANN_BATTERY (1u << 7)
#define ASPEM_ANN_BAR1 (1u << 8)
#define ASPEM_ANN_BAR2 (1u << 9)
#define ASPEM_ANN_BAR3 (1u << 10)
#define ASPEM_ANN_BAR4 (1u << 11)
uint32_t aspem_machine_annunciators(const AspemMachine* machine);
bool aspem_machine_frame(const AspemMachine* machine, uint8_t* pixels, size_t length);
size_t aspem_machine_nand_size(const AspemMachine* machine);
bool aspem_machine_copy_nand(const AspemMachine* machine, uint8_t* image, size_t length);
unsigned aspem_machine_devices(const AspemMachine* machine);
#ifdef __cplusplus
}
#endif
#endif
