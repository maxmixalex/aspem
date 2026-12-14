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
A full snapshot container, scheduler/device codecs, memory and NAND
sections, baseline binding and cross-process machine restore remain
to be implemented.
