/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ASPEM_ECC4_H
#define ASPEM_ECC4_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define ASPEM_ECC4_PARITY_BYTES 9
#define ASPEM_ECC4_UNCORRECTABLE 14
#define ASPEM_ECC4_ERASED 15
/* STMP3770 Reed-Solomon ECC4. Payload lengths 1..512 bytes; parity is
 * eight packed nine-bit symbols. The input bytes are not modified by encode.
 * Decode returns 0..4 corrected symbols, 14 on an uncorrectable block,
 * or 15 for an entirely erased codeword. On failure buffers are unchanged. */
bool aspem_ecc4_encode(const uint8_t* payload, size_t size, uint8_t parity[9]);
unsigned aspem_ecc4_decode(uint8_t* payload, size_t size, uint8_t parity[9]);
#define ASPEM_ECC4_RAW_PAGE 2112
#define ASPEM_ECC4_LOGICAL_PAGE 2067
#define ASPEM_ECC4_BLOCKS 5
/* Four 512-byte sectors and one 19-byte auxiliary area. Each has nine
 * following parity bytes. Decode independently reports the five syndromes;
 * uncorrectable data is left unchanged, not silently replaced. */
void aspem_ecc4_decode_page(const uint8_t raw[ASPEM_ECC4_RAW_PAGE],
                            uint8_t logical[ASPEM_ECC4_LOGICAL_PAGE],
                            uint8_t status[ASPEM_ECC4_BLOCKS]);
void aspem_ecc4_encode_page(const uint8_t logical[ASPEM_ECC4_LOGICAL_PAGE],
                            uint8_t raw[ASPEM_ECC4_RAW_PAGE]);
#ifdef __cplusplus
}
#endif
#endif
