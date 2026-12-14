/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"

#define MEMORY_HEADER 64u
static const uint8_t magic[8] = {'A', 'S', 'P', 'M', 'E', 'M', 0, 0};

size_t native_memory_state_size(const NativeMachine* m) {
    return m ? MEMORY_HEADER + sizeof(m->sram) + m->dram_size : 0;
}

bool native_memory_save(const NativeMachine* m, uint8_t* bytes, size_t size) {
    if (!m || !bytes || size != native_memory_state_size(m) || size > UINT32_MAX)
        return false;
    memcpy(bytes, magic, sizeof(magic));
    stl_le_p(bytes + 8, 1);
    stl_le_p(bytes + 12, (uint32_t)size);
    stl_le_p(bytes + 16, sizeof(m->sram));
    stl_le_p(bytes + 20, (uint32_t)m->dram_size);
    for (unsigned i = 0; i < ARRAY_SIZE(m->dflpt_mpte); ++i)
        stl_le_p(bytes + 24 + 4 * i, m->dflpt_mpte[i]);
    stl_le_p(bytes + 56, m->dflpt_pte_2048);
    stl_le_p(bytes + 60, 0);
    memcpy(bytes + MEMORY_HEADER, m->sram, sizeof(m->sram));
    if (m->dram_size)
        memcpy(bytes + MEMORY_HEADER + sizeof(m->sram), m->dram, m->dram_size);
    return true;
}

bool native_memory_load(NativeMachine* m, const uint8_t* bytes, size_t size) {
    if (!m || !bytes || size != native_memory_state_size(m) ||
        memcmp(bytes, magic, sizeof(magic)) || ldl_le_p(bytes + 8) != 1 ||
        ldl_le_p(bytes + 12) != size || ldl_le_p(bytes + 16) != sizeof(m->sram) ||
        ldl_le_p(bytes + 20) != m->dram_size || ldl_le_p(bytes + 60))
        return false;
    /* All sizes have been validated against the realized destination.
     * Do not touch boot ROM, NAND, CPU, device state, or host pointers. */
    for (unsigned i = 0; i < ARRAY_SIZE(m->dflpt_mpte); ++i)
        m->dflpt_mpte[i] = ldl_le_p(bytes + 24 + 4 * i);
    m->dflpt_pte_2048 = ldl_le_p(bytes + 56);
    memcpy(m->sram, bytes + MEMORY_HEADER, sizeof(m->sram));
    if (m->dram_size)
        memcpy(m->dram, bytes + MEMORY_HEADER + sizeof(m->sram), m->dram_size);
    return true;
}
