/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "machine_internal.h"
#include "device_state.h"
#include "hw/block/stmp3770_gpmi.h"
#include "hw/rtc/stmp3770_rtc.h"
#include <openssl/evp.h>

#define SNAP_HEADER 80u
#define SNAP_META 240u
#define SNAP_VERSION 2u
/* Bump this with incompatible machine wiring/timer topology changes. */
#define SNAP_MODEL 2u
#define SNAP_MAX (768u * 1024u * 1024u)
static const uint8_t snap_magic[8] = {'A', 'S', 'P', 'S', 'N', 'A', 'P', 0};
enum { SECTION_CPU = 1, SECTION_RAM, SECTION_SCHEDULER, SECTION_RTC = 0x100 };

typedef struct {
    uint8_t* p;
    size_t left;
} Writer;
typedef struct {
    const uint8_t* p;
    size_t left;
} Reader;

static uint8_t* reserve(Writer* w, size_t size) {
    if (size > w->left)
        return NULL;
    uint8_t* result = w->p;
    w->p += size;
    w->left -= size;
    return result;
}
static const uint8_t* take(Reader* r, size_t size) {
    if (size > r->left)
        return NULL;
    const uint8_t* result = r->p;
    r->p += size;
    r->left -= size;
    return result;
}
static uint8_t* section(Writer* w, uint32_t id, size_t len) {
    if (!len || len > UINT32_MAX || w->left < 8 || len > w->left - 8)
        return NULL;
    uint8_t* header = reserve(w, 8);
    stl_le_p(header, id);
    stl_le_p(header + 4, (uint32_t)len);
    return reserve(w, len);
}
static const uint8_t* read_section(Reader* r, uint32_t id, size_t expected) {
    const uint8_t* header = take(r, 8);
    if (!header || !expected || ldl_le_p(header) != id || ldl_le_p(header + 4) != expected)
        return NULL;
    return take(r, expected);
}
static void put64(uint8_t* p, uint64_t v) {
    stl_le_p(p, (uint32_t)v);
    stl_le_p(p + 4, (uint32_t)(v >> 32));
}
static uint64_t get64(const uint8_t* p) {
    return ldl_le_p(p) | ((uint64_t)ldl_le_p(p + 4) << 32);
}
static bool digest(const uint8_t* bytes, size_t size, uint8_t out[32]) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    unsigned n = 0;
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 &&
              EVP_DigestUpdate(ctx, bytes, 48) == 1 &&
              EVP_DigestUpdate(ctx, bytes + SNAP_HEADER, size - SNAP_HEADER) == 1 &&
              EVP_DigestFinal_ex(ctx, out, &n) == 1 && n == 32;
    EVP_MD_CTX_free(ctx);
    return ok;
}
static unsigned profile_id(const NativeMachine* m) {
    if (!m->nand_profile)
        return 0;
    if (!strcmp(m->nand_profile, "legacy"))
        return 1;
    if (!strcmp(m->nand_profile, "k9f1g08u0d-cs0"))
        return 2;
    if (!strcmp(m->nand_profile, "h27u1g8f2b-cs0"))
        return 3;
    return UINT_MAX;
}
static bool add_size(size_t* total, size_t len) {
    if (len > SNAP_MAX - *total)
        return false;
    *total += len;
    return true;
}
static bool add_section(size_t* total, size_t len) {
    return len && add_size(total, 8) && add_size(total, len);
}
static bool gpmi_reference(const NativeMachine* m, NativeBlobReference* ref) {
    const STMP3770GPMIState* gpmi = (const STMP3770GPMIState*)m->gpmi;
    const size_t size = gpmi->storage_size;
    if (m->nand.length) {
        if (m->nand.length < size)
            return false;
        *ref = (NativeBlobReference){m->nand.data, size, false};
    } else {
        *ref = (NativeBlobReference){NULL, size, true};
    }
    return native_device_blob_matches(m->gpmi, ref);
}
static size_t snapshot_device_size(const NativeMachine* m, const DeviceState* d) {
    if (d == m->rtc)
        return stmp3770_rtc_state_size();
    NativeBlobReference ref;
    if (d == m->gpmi && gpmi_reference(m, &ref))
        return native_device_referenced_size(d, &ref);
    return native_device_state_size(d);
}

size_t aspem_machine_snapshot_size(const AspemMachine* m) {
    if (!m || m->device_count > ARRAY_SIZE(m->devices) || profile_id(m) > 3 ||
        m->dram_size > 128u * 1024 * 1024 || m->nand.length > 256u * 1024 * 1024 ||
        (m->rom_size && m->rom_size != sizeof(m->rom)) ||
        m->serial[0].length > NATIVE_SERIAL_CAPACITY ||
        m->serial[1].length > NATIVE_SERIAL_CAPACITY ||
        !memchr(m->boot_progress.message, 0, sizeof(m->boot_progress.message)))
        return 0;
    size_t size = SNAP_HEADER + SNAP_META;
    if (!add_size(&size, m->nand.length) || !add_size(&size, m->rom_size) ||
        !add_size(&size, m->serial[0].length) || !add_size(&size, m->serial[1].length) ||
        !add_section(&size, aspem_arm_state_size()) ||
        !add_section(&size, native_memory_state_size(m)) ||
        !add_section(&size, native_scheduler_state_size(m)))
        return 0;
    for (unsigned i = 0; i < m->device_count; ++i)
        if (!add_section(&size, snapshot_device_size(m, m->devices[i])))
            return 0;
    return size;
}
static uint32_t meta_flags(const NativeMachine* m) {
    return (m->boot_thumb ? 1u : 0u) | (m->boot_high ? 2u : 0u) | (m->boot_loaded ? 4u : 0u) |
           (m->boot_from_rom ? 8u : 0u) | (m->boot_from_nand ? 16u : 0u) |
           (m->on_pressed ? 32u : 0u) | (m->usb_connected ? 64u : 0u) | (m->irq ? 128u : 0u) |
           (m->fiq ? 256u : 0u) | (m->clock_permitted ? 512u : 0u) | (m->icoll_busy ? 1024u : 0u);
}
static void save_meta(const NativeMachine* m, uint8_t* p) {
    memset(p, 0, SNAP_META);
    stl_le_p(p, meta_flags(m));
    stl_le_p(p + 4, m->boot_entry);
    stl_le_p(p + 8, m->unknown_mmio);
    stl_le_p(p + 12, m->first_unbacked_rom_address);
    put64(p + 16, m->unbacked_rom_reads);
    uint32_t cpu = 0, inputs = 0, levels = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (m->cpu_inputs[i].level)
            cpu |= 1u << i;
        if (m->or_inputs[i].level)
            inputs |= 1u << i;
        if (m->or_levels[i])
            levels |= 1u << i;
    }
    stl_le_p(p + 24, cpu);
    stl_le_p(p + 28, inputs);
    stl_le_p(p + 32, levels);
    stl_le_p(p + 36, m->boot_progress.commands_executed);
    stl_le_p(p + 40, m->boot_progress.calls_returned);
    put64(p + 48, m->boot_progress.call_steps);
    memcpy(p + 56, m->boot_progress.message, strlen(m->boot_progress.message));
    for (unsigned i = 0; i < 2; ++i) {
        stl_le_p(p + 216 + i * 4, (uint32_t)m->serial[i].length);
        put64(p + 224 + i * 8, m->serial[i].dropped);
    }
}
static bool load_meta(NativeMachine* m, const uint8_t* p) {
    uint32_t flags = ldl_le_p(p), cpu = ldl_le_p(p + 24), inputs = ldl_le_p(p + 28),
             levels = ldl_le_p(p + 32);
    if ((flags & ~2047u) || ((flags & 24u) == 24u) || (cpu | inputs | levels) & ~15u ||
        ldl_le_p(p + 44) || !memchr(p + 56, 0, 160))
        return false;
    m->boot_thumb = (flags & 1u) != 0;
    m->boot_high = (flags & 2u) != 0;
    m->boot_loaded = (flags & 4u) != 0;
    m->boot_from_rom = (flags & 8u) != 0;
    m->boot_from_nand = (flags & 16u) != 0;
    m->on_pressed = (flags & 32u) != 0;
    m->usb_connected = (flags & 64u) != 0;
    m->irq = (flags & 128u) != 0;
    m->fiq = (flags & 256u) != 0;
    m->clock_permitted = (flags & 512u) != 0;
    m->icoll_busy = (flags & 1024u) != 0;
    m->boot_entry = ldl_le_p(p + 4);
    m->unknown_mmio = ldl_le_p(p + 8);
    m->first_unbacked_rom_address = ldl_le_p(p + 12);
    m->unbacked_rom_reads = get64(p + 16);
    for (unsigned i = 0; i < 4; ++i) {
        m->cpu_inputs[i].level = (cpu >> i) & 1u;
        m->or_inputs[i].level = (inputs >> i) & 1u;
        m->or_levels[i] = (levels >> i) & 1u;
    }
    m->boot_progress.commands_executed = ldl_le_p(p + 36);
    m->boot_progress.calls_returned = ldl_le_p(p + 40);
    m->boot_progress.call_steps = get64(p + 48);
    memcpy(m->boot_progress.message, p + 56, sizeof(m->boot_progress.message));
    for (unsigned i = 0; i < 2; ++i) {
        m->serial[i].length = ldl_le_p(p + 216 + i * 4);
        m->serial[i].dropped = get64(p + 224 + i * 8);
        if (m->serial[i].length > NATIVE_SERIAL_CAPACITY)
            return false;
    }
    return true;
}

bool aspem_machine_snapshot_save(const AspemMachine* m, uint8_t* bytes, size_t size) {
    if (!bytes || !size || size != aspem_machine_snapshot_size(m))
        return false;
    memset(bytes, 0, SNAP_HEADER);
    memcpy(bytes, snap_magic, sizeof(snap_magic));
    stl_le_p(bytes + 8, SNAP_VERSION);
    stl_le_p(bytes + 12, (uint32_t)size);
    stl_le_p(bytes + 16, SNAP_MODEL);
    stl_le_p(bytes + 20, m->device_count);
    stl_le_p(bytes + 24, (uint32_t)m->dram_size);
    stl_le_p(bytes + 28, (uint32_t)m->nand.length);
    stl_le_p(bytes + 32, profile_id(m));
    stl_le_p(bytes + 36, m->physical_ecc4 ? 1 : 0);
    stl_le_p(bytes + 40, (uint32_t)m->rom_size);
    stl_le_p(bytes + 44, SNAP_META);
    Writer w = {bytes + SNAP_HEADER, size - SNAP_HEADER};
    uint8_t* out = reserve(&w, m->nand.length);
    if (!out)
        return false;
    if (m->nand.length)
        memcpy(out, m->nand.data, m->nand.length);
    out = reserve(&w, SNAP_META);
    if (!out)
        return false;
    save_meta(m, out);
    out = reserve(&w, m->rom_size);
    if (!out)
        return false;
    if (m->rom_size)
        memcpy(out, m->rom, m->rom_size);
    for (unsigned i = 0; i < 2; ++i) {
        out = reserve(&w, m->serial[i].length);
        if (!out)
            return false;
        memcpy(out, m->serial[i].bytes, m->serial[i].length);
    }
    size_t len = aspem_arm_state_size();
    out = section(&w, SECTION_CPU, len);
    if (!out || !aspem_arm_save_state(m->cpu, out, len))
        return false;
    len = native_memory_state_size(m);
    out = section(&w, SECTION_RAM, len);
    if (!out || !native_memory_save(m, out, len))
        return false;
    len = native_scheduler_state_size(m);
    out = section(&w, SECTION_SCHEDULER, len);
    if (!out || !native_scheduler_save(m, out, len))
        return false;
    for (unsigned i = 0; i < m->device_count; ++i) {
        const DeviceState* d = m->devices[i];
        NativeBlobReference ref;
        const NativeBlobReference* reference =
            d == m->gpmi && gpmi_reference(m, &ref) ? &ref : NULL;
        len = d == m->rtc ? stmp3770_rtc_state_size() : native_device_referenced_size(d, reference);
        out = section(&w, d->base, len);
        if (!out || !(d == m->rtc ? stmp3770_rtc_save_state((const STMP3770RTCState*)d, out, len)
                                  : native_device_save_referenced(d, out, len, reference)))
            return false;
    }
    return !w.left && digest(bytes, size, bytes + 48);
}

AspemMachine* aspem_machine_snapshot_restore(const uint8_t* bytes, size_t size) {
    if (!bytes || size < SNAP_HEADER + SNAP_META || size > SNAP_MAX ||
        memcmp(bytes, snap_magic, sizeof(snap_magic)) ||
        (ldl_le_p(bytes + 8) != 1 && ldl_le_p(bytes + 8) != SNAP_VERSION) ||
        ldl_le_p(bytes + 12) != size || ldl_le_p(bytes + 16) != SNAP_MODEL ||
        ldl_le_p(bytes + 44) != SNAP_META)
        return NULL;
    uint32_t count = ldl_le_p(bytes + 20), dram = ldl_le_p(bytes + 24), nand = ldl_le_p(bytes + 28),
             profile = ldl_le_p(bytes + 32), physical = ldl_le_p(bytes + 36),
             rom = ldl_le_p(bytes + 40);
    if (count != 27 || dram > 128u * 1024 * 1024 || nand > 256u * 1024 * 1024 || profile > 3 ||
        physical > 1 || (physical && nand != 65536u * 2112) || (rom && rom != 65536))
        return NULL;
    uint8_t hash[32];
    if (!digest(bytes, size, hash) || memcmp(hash, bytes + 48, sizeof(hash)))
        return NULL;
    Reader r = {bytes + SNAP_HEADER, size - SNAP_HEADER};
    const uint8_t* backend = take(&r, nand);
    const uint8_t* meta = take(&r, SNAP_META);
    const uint8_t* rom_bytes = take(&r, rom);
    if (!backend || !meta || !rom_bytes)
        return NULL;
    const uint8_t* serial[2];
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t len = ldl_le_p(meta + 216 + i * 4);
        if (len > NATIVE_SERIAL_CAPACITY || !(serial[i] = take(&r, len)))
            return NULL;
    }
    static const char* profiles[] = {NULL, "legacy", "k9f1g08u0d-cs0", "h27u1g8f2b-cs0"};
    AspemMachineConfig config = {.dram_bytes = dram,
                                 .nand_profile = profiles[profile],
                                 .nand_image = nand ? backend : NULL,
                                 .nand_size = nand};
    NativeMachine* m =
        physical ? aspem_machine_create_ecc4(&config) : aspem_machine_create(&config);
    if (!m)
        return NULL;
    if (m->device_count != count || !load_meta(m, meta))
        goto fail;
    if (m->nand.length != nand && blk_truncate(&m->nand, nand, true, 0, 0, NULL) < 0)
        goto fail;
    if (nand)
        memcpy(m->nand.data, backend, nand);
    m->rom_size = rom;
    memcpy(m->rom, rom_bytes, rom);
    for (unsigned i = 0; i < 2; ++i)
        memcpy(m->serial[i].bytes, serial[i], m->serial[i].length);
    size_t len = aspem_arm_state_size();
    const uint8_t* in = read_section(&r, SECTION_CPU, len);
    if (!in || !aspem_arm_load_state(m->cpu, in, len))
        goto fail;
    len = native_memory_state_size(m);
    in = read_section(&r, SECTION_RAM, len);
    if (!in || !native_memory_load(m, in, len))
        goto fail;
    len = native_scheduler_state_size(m);
    in = read_section(&r, SECTION_SCHEDULER, len);
    if (!in || !native_scheduler_load(m, in, len))
        goto fail;
    for (unsigned i = 0; i < m->device_count; ++i) {
        DeviceState* d = m->devices[i];
        const NativeBlobReference* reference = NULL;
        NativeBlobReference ref;
        len = d == m->rtc ? stmp3770_rtc_state_size() : native_device_state_size(d);
        /* v1 always carries the full independent controller record. v2 may
         * reference the authenticated backend or erased fill. The reference
         * never points into mutable target storage. */
        if (d == m->gpmi && ldl_le_p(bytes + 8) == SNAP_VERSION && r.left >= 8 &&
            ldl_le_p(r.p + 4) != len) {
            const STMP3770GPMIState* gpmi = (const STMP3770GPMIState*)d;
            size_t storage = gpmi->storage_size;
            if (nand && storage > nand)
                goto fail;
            ref = (NativeBlobReference){nand ? backend : NULL, storage, !nand};
            reference = &ref;
            len = native_device_referenced_size(d, reference);
        }
        in = read_section(&r, d->base, len);
        if (!in || !(d == m->rtc ? stmp3770_rtc_load_state(STMP3770_RTC(d), in, len)
                                 : native_device_load_referenced(d, in, len, reference)))
            goto fail;
    }
    if (r.left || STMP3770_GPMI(m->gpmi)->storage_file_size != m->nand.length)
        goto fail;
    return m;
fail:
    aspem_machine_destroy(m);
    return NULL;
}
