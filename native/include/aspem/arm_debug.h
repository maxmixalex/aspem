/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "machine.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Width zero selects an active bank register R0–R14. Other targets
 * are aligned physical SRAM/DRAM only. No debugger state in machine files. */
typedef struct {
    uint32_t address, width, value;
} AspemFreeze;
bool aspem_machine_run_frozen(AspemMachine* m, uint64_t steps, const AspemBreakpoint* breakpoints,
                              size_t count, bool* hit, const AspemWatchpoint* watches,
                              size_t watch_count, AspemWatchHit* watch_hit, AspemTraceFn trace,
                              AspemExceptionTraceFn exception, AspemDataTraceFn data, void* opaque,
                              const AspemFreeze* freezes, size_t frozen_count);
#ifdef __cplusplus
}
#endif
