/* SPDX-License-Identifier: GPL-2.0-or-later
 * Functional SB loader, derived from the original STMP3770 board model.
 * This loads simulator-owned RAM; it is not a verified hardware secure-boot implementation.
 */
#include "machine_internal.h"
#include "aspem/machine.h"
#include "hw/block/stmp3770_gpmi.h"
#include "hw/misc/stmp3770_ocotp.h"
#include "soc_map.h"
#include <openssl/evp.h>

static uint16_t le16(const uint8_t* p) {
    return p[0] | (uint16_t)p[1] << 8;
}
static bool decrypt(const uint8_t key[16], const uint8_t iv[16], uint8_t* buf, size_t size) {
    if (size > INT_MAX || size % 16)
        return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx)
        return false;
    int n = 0, last = 0;
    uint8_t tail[16];
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), NULL, key, iv) == 1 &&
              EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
              EVP_DecryptUpdate(ctx, buf, &n, buf, (int)size) == 1 &&
              EVP_DecryptFinal_ex(ctx, tail, &last) == 1 && n == (int)size && last == 0;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}
static bool sb_parse(NativeMachine* m, uint8_t* data, size_t size, uint8_t* ram,
                     AspemBootInfo* info) {
    if (size < 96 || size > 16 * MiB)
        return false;
    uint8_t key[16] = {0}, saved_iv[16], section_iv[16];
    for (unsigned i = 0; i < m->device_count; i++)
        if (m->devices[i]->base == STMP3770_OCOTP_ADDR) {
            const STMP3770OCOTPState* otp = (const STMP3770OCOTPState*)m->devices[i];
            if (!(otp->rom[0] & 16) && otp->crypto[0])
                for (unsigned j = 0; j < 4; j++)
                    stl_le_p(key + 4 * j, otp->crypto[j]);
        }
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
    uint8_t* ram = native_calloc_bytes(sizeof(m->sram));
    bool ok = sb_parse(m, copy, size, ram, &result);
    if (ok) {
        ok = aspem_machine_load_sram(m, ram, sizeof(m->sram), result.entry);
        if (ok)
            aspem_arm_boot_argument(m->cpu, result.argument);
    }
    free(ram);
    free(copy);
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
    memcpy(buf, nand->storage + offset, 2048);
    return true;
}
bool aspem_machine_boot_nand(AspemMachine* m, AspemBootInfo* info) {
    if (!m || !m->gpmi)
        return false;
    const STMP3770GPMIState* nand = (const STMP3770GPMIState*)m->gpmi;
    uint8_t ncb[2048], ldlb[2048];
    int block;
    for (block = 0; block < 4; block++) {
        if (nand_page(nand, block * nand->pages_per_block, ncb) && ldl_le_p(ncb) == 0x504d5453 &&
            ldl_le_p(ncb + 44) == 0x2042434e && ldl_le_p(ncb + 128) == 0x4e494252)
            break;
    }
    if (block == 4 || !nand_page(nand, (block + 1) * nand->pages_per_block, ldlb) ||
        ldl_le_p(ldlb) != 0x504d5453 || ldl_le_p(ldlb + 44) != 0x424c444c ||
        ldl_le_p(ldlb + 128) != 0x4c494252)
        return false;
    uint32_t start = ldl_le_p(ldlb + 52), pages = ldl_le_p(ldlb + 60);
    if (!pages || pages > 8192 ||
        (uint64_t)start + pages > (uint64_t)nand->pages_per_block * nand->num_blocks)
        return false;
    uint8_t* image = native_alloc((size_t)pages * 2048);
    bool ok = true;
    for (uint32_t i = 0; i < pages; i++)
        if (!nand_page(nand, start + i, image + i * 2048)) {
            ok = false;
            break;
        }
    AspemBootInfo result;
    if (ok)
        ok = aspem_machine_load_sb(m, image, (size_t)pages * 2048, &result);
    free(image);
    if (ok && info) {
        result.ncb_block = block;
        result.ldlb_block = block + 1;
        *info = result;
    }
    return ok;
}
