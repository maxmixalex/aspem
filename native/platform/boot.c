/* SPDX-License-Identifier: GPL-2.0-or-later
 * Functional SB loader, derived from the original STMP3770 board model.
 * This loads simulator-owned RAM; it is not a verified hardware secure-boot implementation.
 */
#include "machine_internal.h"
#include "aspem/machine.h"
#include "aspem/ecc4.h"
#include "hw/block/stmp3770_gpmi.h"
#include "hw/misc/stmp3770_ocotp.h"
#include "soc_map.h"
#include <openssl/evp.h>
#include <openssl/crypto.h>

static uint16_t le16(const uint8_t* p) {
    return p[0] | (uint16_t)p[1] << 8;
}
static bool cipher(const uint8_t key[16], const uint8_t iv[16], uint8_t* buf, size_t size,
                   bool encrypt) {
    if (size > INT_MAX || size % 16)
        return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx)
        return false;
    int n = 0, last = 0;
    uint8_t tail[16];
    bool ok = EVP_CipherInit_ex(ctx, EVP_aes_128_cbc(), NULL, key, iv, encrypt) == 1 &&
              EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
              EVP_CipherUpdate(ctx, buf, &n, buf, (int)size) == 1 &&
              EVP_CipherFinal_ex(ctx, tail, &last) == 1 && n == (int)size && last == 0;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}
static bool decrypt(const uint8_t key[16], const uint8_t iv[16], uint8_t* buf, size_t size) {
    return cipher(key, iv, buf, size, false);
}
static void model_key(const NativeMachine* m, uint8_t key[16]) {
    memset(key, 0, 16);
    for (unsigned i = 0; i < m->device_count; i++) {
        if (m->devices[i]->base != STMP3770_OCOTP_ADDR)
            continue;
        const STMP3770OCOTPState* otp = (const STMP3770OCOTPState*)m->devices[i];
        if (!(otp->rom[0] & 16) && otp->crypto[0]) {
            for (unsigned j = 0; j < 4; j++)
                stl_le_p(key + 4 * j, otp->crypto[j]);
        }
    }
}
static bool boot_failure(NativeMachine* m, const char* message) {
    snprintf(m->boot_progress.message, sizeof(m->boot_progress.message), "%s", message);
    return false;
}
static bool sha1_matches(const uint8_t* data, size_t length, const uint8_t expected[20]) {
    unsigned count = 0;
    uint8_t digest[EVP_MAX_MD_SIZE];
    return EVP_Digest(data, length, digest, &count, EVP_sha1(), NULL) == 1 && count == 20 &&
           CRYPTO_memcmp(digest, expected, 20) == 0;
}
static uint32_t sb_crc(const uint8_t* data, size_t size) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; i++) {
        crc ^= (uint32_t)data[i] << 24;
        for (unsigned bit = 0; bit < 8; bit++)
            crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04c11db7u : 0);
    }
    return crc;
}
static bool command_checksum(const uint8_t* command) {
    uint8_t sum = 0x5a;
    for (unsigned i = 1; i < 16; i++)
        sum = (uint8_t)(sum + command[i]);
    return sum == command[0];
}
static bool sram_range(uint32_t address, size_t length) {
    return address < STMP3770_SRAM_MIRROR_SIZE &&
           length <= STMP3770_SRAM_SIZE - (address & (STMP3770_SRAM_SIZE - 1u));
}
static bool boot_entry_valid(uint32_t address) {
    unsigned width = address & 1u ? 2 : 4;
    return !(address & 2u && width == 4) && sram_range(address & ~1u, width);
}

/* Stock SB1.1 keyed, plaintext-header format. Check the entire image and
 * all boot commands before any guest execution. The model's own reset OTP
 * configuration is used; there is no key search or authentication override.
 * These format checks do not assert a vendor signature or physical boot. */
static bool stock_program(NativeMachine* m, uint8_t* data, size_t size, uint8_t** program,
                          size_t* program_size) {
    if (size < 128 || memcmp(data + 20, "STMP", 4) || data[24] != 1 || data[25] != 1)
        return boot_failure(m, "Unsupported SB header");
    size_t blocks = ldl_le_p(data + 28), tag = ldl_le_p(data + 32);
    uint32_t id = ldl_le_p(data + 36);
    unsigned keys = le16(data + 40), dict = le16(data + 42), headers = le16(data + 44),
             sections = le16(data + 46), stride = le16(data + 48);
    if (blocks < 8 || blocks > size / 16 || size - blocks * 16 > 2047 || headers != 6 ||
        !sections || sections >= 32 || stride != 1 || !keys || keys > 32 ||
        dict != headers + sections || (size_t)dict + 2u * keys > tag || tag >= blocks - 2)
        return boot_failure(m, "SB header geometry invalid");
    size_t image_size = blocks * 16;
    for (size_t i = image_size; i < size; i++)
        if (data[i] != 0xff)
            return boot_failure(m, "Unexpected trailing SB bytes");
    if (!sha1_matches(data + 20, 76, data))
        return boot_failure(m, "SB header digest mismatch");
    size_t offset = 0, count = 0;
    for (unsigned i = 0; i < sections; i++) {
        const uint8_t* sec = data + 96 + 16 * i;
        size_t start = ldl_le_p(sec + 4), length = ldl_le_p(sec + 8);
        uint32_t flags = ldl_le_p(sec + 12);
        if (start <= tag || start > blocks - 2 || length > blocks - 2 - start)
            return boot_failure(m, "SB section bounds invalid");
        if (ldl_le_p(sec) == id && (flags & 1u)) {
            if (offset || start != tag + 1 || flags & 2u)
                return boot_failure(m, "SB boot section layout unsupported");
            offset = start;
            count = length;
        }
    }
    if (!offset || !count)
        return boot_failure(m, "SB boot section absent");
    uint8_t key[16], zero_iv[16] = {0};
    model_key(m, key);
    size_t prefix = (size_t)dict * 16;
    uint8_t* mac_buffer = native_alloc(prefix);
    memcpy(mac_buffer, data, prefix);
    bool ok = cipher(key, zero_iv, mac_buffer, prefix, true);
    unsigned matched = 0, index = 0;
    if (ok)
        for (unsigned i = 0; i < keys; i++) {
            if (CRYPTO_memcmp(mac_buffer + prefix - 16, data + prefix + i * 32, 16) == 0) {
                index = i;
                matched++;
            }
        }
    free(mac_buffer);
    if (!ok || matched != 1)
        return boot_failure(m, "SB dictionary does not match model configuration");
    uint8_t section_key[16], tail[32], tag_data[16];
    memcpy(section_key, data + prefix + index * 32 + 16, 16);
    if (!decrypt(key, data, section_key, 16))
        return boot_failure(m, "SB dictionary decode failed");
    memcpy(tail, data + image_size - 32, 32);
    if (!decrypt(section_key, data, tail, 32) || !sha1_matches(data, image_size - 32, tail))
        return boot_failure(m, "SB image digest mismatch");
    memcpy(tag_data, data + tag * 16, 16);
    if (!decrypt(section_key, data, tag_data, 16) || !command_checksum(tag_data) ||
        tag_data[1] != 1 || ldl_le_p(tag_data + 4) != id || ldl_le_p(tag_data + 8) < count)
        return boot_failure(m, "SB boot TAG invalid");
    *program = data + offset * 16;
    *program_size = count * 16;
    if (!decrypt(section_key, data, *program, *program_size))
        return boot_failure(m, "SB boot section decode failed");
    bool jumped = false;
    for (size_t pos = 0; pos < *program_size;) {
        const uint8_t* command = *program + pos;
        unsigned kind = command[1];
        uint32_t a = ldl_le_p(command + 4), n = ldl_le_p(command + 8), arg = ldl_le_p(command + 12);
        if (!command_checksum(command))
            return boot_failure(m, "SB command checksum invalid");
        pos += 16;
        if (kind == 0)
            continue;
        if (jumped)
            return boot_failure(m, "SB command after final JUMP");
        if (kind == 2 || kind == 3) {
            if (!sram_range(a, n))
                return boot_failure(m, "SB target outside mapped SRAM");
            if (kind == 2) {
                size_t padded = ((size_t)n + 15) / 16 * 16;
                if (padded > *program_size - pos || sb_crc(*program + pos, padded) != arg)
                    return boot_failure(m, "SB LOAD integrity or bounds failure");
                pos += padded;
            }
        } else if (kind == 4 || kind == 5) {
            if (!boot_entry_valid(a))
                return boot_failure(m, "SB entry outside mapped SRAM");
            jumped = kind == 4;
        } else
            return boot_failure(m, "Unsupported SB boot command");
    }
    return jumped || boot_failure(m, "SB has no final JUMP");
}

static bool execute_stock(NativeMachine* m, uint8_t* program, size_t size, AspemBootInfo* info) {
    uint8_t* blank = native_calloc_bytes(sizeof(m->sram));
    bool ok = aspem_machine_load_sram(m, blank, sizeof(m->sram), 0);
    free(blank);
    if (!ok)
        return boot_failure(m, "Cannot initialize functional boot machine");
    for (size_t pos = 0; pos < size;) {
        const uint8_t* command = program + pos;
        unsigned kind = command[1];
        uint32_t a = ldl_le_p(command + 4), n = ldl_le_p(command + 8), arg = ldl_le_p(command + 12);
        pos += 16;
        uint32_t offset = a & (STMP3770_SRAM_SIZE - 1u);
        if (kind == 2) {
            memcpy(m->sram + offset, program + pos, n);
            pos += ((size_t)n + 15) / 16 * 16;
        } else if (kind == 3) {
            for (uint32_t i = 0; i < n; i++)
                m->sram[offset + i] = (uint8_t)(arg >> (8 * (i & 3)));
        } else if (kind == 5) {
            /* A normal ROM subroutine return is observed, never synthesized.
             * No firmware, flash, or host-device access is modified to force it. */
            const uint32_t return_address = STMP3770_ROM_ADDR;
            aspem_arm_boot_enter(m->cpu, a, arg, true, 0x7f000, return_address);
            bool returned = false;
            /* Allow the ROM routine up to three virtual seconds at the
             * current functional 20 ns instruction slot. The observed
             * original routine uses DIGCTL's advancing microsecond timer. */
            for (uint64_t step = 0; step < UINT64_C(150000000); step++) {
                AspemArmState state;
                aspem_arm_state(m->cpu, &state);
                if (state.registers[15] == return_address) {
                    returned = true;
                    break;
                }
                if (!aspem_machine_run(m, 1))
                    return boot_failure(m, "SB CALL stopped before returning");
                m->boot_progress.call_steps++;
            }
            if (!returned)
                return boot_failure(m, "SB CALL exhausted execution budget without returning");
            m->boot_progress.calls_returned++;
        } else if (kind == 4) {
            aspem_arm_boot_enter(m->cpu, a, arg, false, 0, 0);
            m->boot_entry = a & ~1u;
            m->boot_thumb = a & 1u;
            info->entry = a;
            info->argument = arg;
            m->boot_progress.commands_executed++;
            return true;
        }
        m->boot_progress.commands_executed++;
    }
    return boot_failure(m, "SB did not transfer to its entry");
}
static bool sb_parse(NativeMachine* m, uint8_t* data, size_t size, uint8_t* ram,
                     AspemBootInfo* info) {
    if (size < 96 || size > 16 * MiB)
        return false;
    uint8_t key[16], saved_iv[16], section_iv[16];
    model_key(m, key);
    memcpy(saved_iv, data, 16);
    memcpy(section_iv, data + 80, 16);
    bool plain = !memcmp(data + 20, "STMP", 4);
    if (!plain && !decrypt(key, key, data, 96))
        return false;
    if (memcmp(data + 20, "STMP", 4) || data[24] != 1)
        return false;
    size_t blocks = ldl_le_p(data + 28), tag = ldl_le_p(data + 32);
    uint32_t section_id = ldl_le_p(data + 36);
    unsigned keys = le16(data + 40), dict = le16(data + 42), headers = le16(data + 44),
             sections = le16(data + 46), stride = le16(data + 48);
    if (blocks < 6 || blocks > size / 16 || headers != 6 || !sections || stride != 1 ||
        sections > blocks - headers || tag >= blocks)
        return false;
    size_t section_bytes = (size_t)sections * 16;
    if (!plain && !decrypt(key, section_iv, data + 96, section_bytes))
        return false;
    uint32_t section_size = 0;
    for (unsigned i = 0; i < sections; i++) {
        const uint8_t* s = data + 96 + i * 16;
        if (ldl_le_p(s) == section_id && (ldl_le_p(s + 12) & 1)) {
            section_size = ldl_le_p(s + 8);
            break;
        }
    }
    /* Legacy FILL images count the TAG itself in the section size.
     * Accept that exact convention without allowing an out-of-bounds read. */
    if (section_size == blocks - tag)
        --section_size;
    if (!section_size || section_size > blocks - tag - 1)
        return false;
    if (keys) {
        if (dict < headers + sections || (size_t)keys * 2 > blocks - dict || dict >= tag ||
            dict + (size_t)keys * 2 > tag)
            return false;
        uint8_t real[16];
        memcpy(real, data + (size_t)dict * 16 + 16, 16);
        if (!decrypt(key, saved_iv, real, 16))
            return false;
        memcpy(key, real, 16);
    }
    uint8_t iv[16];
    memcpy(iv, saved_iv, 16);
    size_t end = tag + 1 + section_size;
    for (size_t pos = tag; pos < end;) {
        uint8_t* command = data + pos * 16;
        uint8_t next[16];
        memcpy(next, command, 16);
        if (!decrypt(key, iv, command, 16))
            return false;
        memcpy(iv, next, 16);
        uint8_t kind = command[1];
        uint32_t a = ldl_le_p(command + 4), count = ldl_le_p(command + 8),
                 arg = ldl_le_p(command + 12);
        pos++;
        if (kind == 0 || kind == 6)
            continue;
        if (kind == 1) {
            memcpy(iv, saved_iv, 16);
            continue;
        }
        if (kind == 2 || kind == 3) {
            if (a > sizeof(m->sram) || count > sizeof(m->sram) - a)
                return false;
            if (kind == 2) {
                size_t n = ((size_t)count + 15) / 16;
                if (n > end - pos)
                    return false;
                if (n) {
                    uint8_t* payload = data + pos * 16;
                    memcpy(next, payload + (n - 1) * 16, 16);
                    if (!decrypt(key, iv, payload, n * 16))
                        return false;
                    memcpy(iv, next, 16);
                    memcpy(ram + a, payload, count);
                }
                pos += n;
            } else
                for (uint32_t i = 0; i < count; i++)
                    ram[a + i] = (uint8_t)(arg >> (8 * (i & 3)));
            continue;
        }
        if (kind == 4) {
            if ((a & ~1u) >= sizeof(m->sram))
                return false;
            info->entry = a;
            info->argument = arg;
            return true;
        }
        /* CALL requires a returning guest subroutine, not a fabricated jump. */
        return false;
    }
    return false;
}
bool aspem_machine_load_sb(AspemMachine* m, const uint8_t* data, size_t size, AspemBootInfo* info) {
    if (!m || !data || size < 96 || size > 16 * MiB)
        return false;
    AspemBootInfo result = {0, 0, -1, -1};
    uint8_t* copy = native_alloc(size);
    memcpy(copy, data, size);
    memset(&m->boot_progress, 0, sizeof(m->boot_progress));
    bool ok;
    if (!memcmp(data + 20, "STMP", 4)) {
        uint8_t* program = NULL;
        size_t program_size = 0;
        ok = stock_program(m, copy, size, &program, &program_size) &&
             execute_stock(m, program, program_size, &result);
    } else {
        /* Legacy encrypted-header functional fixture format retained for
         * existing tests. It is not the stock image integrity path. */
        uint8_t* ram = native_calloc_bytes(sizeof(m->sram));
        ok = sb_parse(m, copy, size, ram, &result);
        if (ok) {
            ok = aspem_machine_load_sram(m, ram, sizeof(m->sram), result.entry);
            if (ok)
                aspem_arm_boot_argument(m->cpu, result.argument);
        } else
            boot_failure(m, "Unsupported legacy SB image");
        free(ram);
    }
    free(copy);
    if (!ok)
        m->boot_loaded = false;
    if (ok && info)
        *info = result;
    return ok;
}
static bool nand_page(const STMP3770GPMIState* nand, uint32_t page, uint8_t* buf) {
    if (page >= (uint64_t)nand->pages_per_block * nand->num_blocks || nand->page_size != 2048)
        return false;
    uint64_t stride =
        nand->page_size +
        (nand->storage_layout == GPMI_STORAGE_LAYOUT_INTERLEAVED_OOB ? nand->oob_size : 0);
    uint64_t offset = (uint64_t)page * stride;
    if (offset + 2048 > nand->storage_size)
        return false;
    if (nand->physical_ecc4) {
        uint8_t logical[ASPEM_ECC4_LOGICAL_PAGE], status[ASPEM_ECC4_BLOCKS];
        if (offset + ASPEM_ECC4_RAW_PAGE > nand->storage_size)
            return false;
        aspem_ecc4_decode_page(nand->storage + offset, logical, status);
        for (unsigned i = 0; i < 4; ++i)
            if (status[i] == ASPEM_ECC4_UNCORRECTABLE)
                return false;
        memcpy(buf, logical, 2048);
    } else {
        memcpy(buf, nand->storage + offset, 2048);
    }
    return true;
}
/* This is a functional lookup over the reserved boot metadata region, not
 * a cycle-accurate execution of the STMP3770 mask ROM. The physical backup
 * is never repaired or written by the loader. */
bool aspem_machine_boot_nand(AspemMachine* m, AspemBootInfo* info) {
    if (!m || !m->gpmi)
        return false;
    const STMP3770GPMIState* nand = (const STMP3770GPMIState*)m->gpmi;
    uint8_t ncb[2048], ldlb[2048];
    unsigned ncb_block = 16, ldlb_block = 16;
    /* Accept both contiguous legacy metadata and spaced stock metadata. */
    for (unsigned block = 0; block < 16; block++) {
        if (nand_page(nand, block * nand->pages_per_block, ncb) && ldl_le_p(ncb) == 0x504d5453 &&
            ldl_le_p(ncb + 44) == 0x2042434e && ldl_le_p(ncb + 128) == 0x4e494252 &&
            ldl_le_p(ncb + 8) == nand->page_size &&
            ldl_le_p(ncb + 12) == nand->page_size + nand->oob_size &&
            ldl_le_p(ncb + 16) == nand->pages_per_block) {
            ncb_block = block;
            break;
        }
    }
    if (ncb_block == 16)
        return boot_failure(m, "No supported NAND control block");
    for (unsigned block = ncb_block + 1; block < 16; block++) {
        if (nand_page(nand, block * nand->pages_per_block, ldlb) && ldl_le_p(ldlb) == 0x504d5453 &&
            ldl_le_p(ldlb + 44) == 0x424c444c && ldl_le_p(ldlb + 128) == 0x4c494252) {
            ldlb_block = block;
            break;
        }
    }
    if (ldlb_block == 16)
        return boot_failure(m, "No supported NAND layout block");
    /* Check both declared firmware copies. The stock digest and complete
     * command validation must pass before any guest code is executed. */
    for (unsigned slot = 0; slot < 2; slot++) {
        uint32_t start = ldl_le_p(ldlb + 52 + 16 * slot);
        uint32_t pages = ldl_le_p(ldlb + 60 + 16 * slot);
        if (!pages || pages > 8192 ||
            (uint64_t)start + pages > (uint64_t)nand->pages_per_block * nand->num_blocks)
            continue;
        size_t capacity = (size_t)pages * 2048;
        uint8_t* image = native_alloc(capacity);
        bool ok = true;
        for (uint32_t i = 0; i < pages; i++) {
            if (!nand_page(nand, start + i, image + i * 2048)) {
                ok = false;
                break;
            }
        }
        size_t size = capacity;
        /* A declared stock container occupies part of its reserved slot. */
        if (ok && !memcmp(image + 20, "STMP", 4)) {
            size_t blocks = ldl_le_p(image + 28);
            if (blocks < 8 || blocks > capacity / 16)
                ok = false;
            else
                size = blocks * 16;
        }
        AspemBootInfo result;
        if (ok)
            ok = aspem_machine_load_sb(m, image, size, &result);
        free(image);
        if (ok) {
            if (info) {
                result.ncb_block = (int)ncb_block;
                result.ldlb_block = (int)ldlb_block;
                *info = result;
            }
            m->boot_from_nand = true;
            return true;
        }
        /* Never retry after a guest routine has been started. */
        if (m->boot_progress.commands_executed || m->boot_progress.call_steps)
            return false;
    }
    return boot_failure(m, "No valid SB firmware in NAND layout");
}
