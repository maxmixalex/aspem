/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "aspem/ecc4.h"
#include <string.h>

/* RS(511,503), GF(2^9) with x^9+x^4+1 and roots alpha^1..alpha^8.
 * The STMP3770 packs symbols least-significant bit first, shortening with
 * leading zero symbols. These parameters match actual ECC4 codewords. */
#define RS_N 511u
#define RS_R 8u
#define RS_T 4u

typedef struct {
    uint16_t exp[2 * RS_N];
    uint16_t log[RS_N + 1];
} Field;

static void field_init(Field* f) {
    unsigned x = 1;
    f->log[0] = 0;
    for (unsigned i = 0; i < RS_N; ++i) {
        f->exp[i] = f->exp[i + RS_N] = (uint16_t)x;
        f->log[x] = (uint16_t)i;
        x <<= 1;
        if (x & 512u)
            x ^= 0x211u;
    }
}

static uint16_t mul(const Field* f, uint16_t a, uint16_t b) {
    return a && b ? f->exp[f->log[a] + f->log[b]] : 0;
}

static uint16_t divgf(const Field* f, uint16_t a, uint16_t b) {
    return a ? f->exp[RS_N + f->log[a] - f->log[b]] : 0;
}

static unsigned symbols(size_t size) {
    return (unsigned)((size * 8 + 8) / 9);
}

static void unpack(const uint8_t* data, size_t size, uint16_t* out) {
    uint32_t bits = 0;
    unsigned pending = 0;
    for (size_t i = 0; i < size; ++i) {
        bits |= (uint32_t)data[i] << pending;
        pending += 8;
        if (pending >= 9) {
            *out++ = (uint16_t)(bits & 511u);
            bits >>= 9;
            pending -= 9;
        }
    }
    if (pending)
        *out = (uint16_t)bits;
}

static void pack(const uint16_t* in, uint8_t* data, size_t size) {
    uint32_t bits = 0;
    unsigned pending = 0;
    for (size_t i = 0; i < size; ++i) {
        if (pending < 8) {
            bits |= (uint32_t)*in++ << pending;
            pending += 9;
        }
        data[i] = (uint8_t)bits;
        bits >>= 8;
        pending -= 8;
    }
}

static bool erased(const uint8_t* bytes, size_t size) {
    for (size_t i = 0; i < size; ++i)
        if (bytes[i] != 0xff)
            return false;
    return true;
}

static bool syndromes(const Field* f, const uint16_t* word, unsigned n, uint16_t s[RS_R]) {
    bool dirty = false;
    for (unsigned j = 0; j < RS_R; ++j) {
        uint16_t value = 0;
        for (unsigned i = 0; i < n; ++i)
            value = mul(f, value, f->exp[j + 1]) ^ word[i];
        s[j] = value;
        dirty |= value != 0;
    }
    return dirty;
}

bool aspem_ecc4_encode(const uint8_t* payload, size_t size, uint8_t parity[9]) {
    if (!payload || !parity || !size || size > 512)
        return false;
    Field f;
    field_init(&f);
    uint16_t generator[RS_R + 1] = {1};
    for (unsigned root = 1; root <= RS_R; ++root) {
        for (unsigned j = root; j > 0; --j)
            generator[j] ^= mul(&f, generator[j - 1], f.exp[root]);
    }
    unsigned n = symbols(size);
    uint16_t word[RS_N] = {0};
    unpack(payload, size, word);
    for (unsigned i = 0; i < n; ++i) {
        uint16_t factor = word[i];
        for (unsigned j = 1; j <= RS_R; ++j)
            word[i + j] ^= mul(&f, factor, generator[j]);
    }
    pack(word + n, parity, 9);
    return true;
}

unsigned aspem_ecc4_decode(uint8_t* payload, size_t size, uint8_t parity[9]) {
    if (!payload || !parity || !size || size > 512)
        return ASPEM_ECC4_UNCORRECTABLE;
    if (erased(payload, size) && erased(parity, 9))
        return ASPEM_ECC4_ERASED;
    Field f;
    field_init(&f);
    unsigned k = symbols(size), n = k + RS_R;
    uint16_t word[RS_N] = {0}, s[RS_R];
    unpack(payload, size, word);
    unpack(parity, 9, word + k);
    if (!syndromes(&f, word, n, s))
        return 0;

    /* Berlekamp-Massey: find the shortest error locator recurrence. */
    uint16_t locator[RS_R + 1] = {1}, previous[RS_R + 1] = {1};
    uint16_t last = 1;
    unsigned degree = 0, shift = 1;
    for (unsigned j = 0; j < RS_R; ++j) {
        uint16_t delta = s[j];
        for (unsigned i = 1; i <= degree; ++i)
            delta ^= mul(&f, locator[i], s[j - i]);
        if (!delta) {
            ++shift;
            continue;
        }
        uint16_t saved[RS_R + 1];
        memcpy(saved, locator, sizeof(saved));
        uint16_t factor = divgf(&f, delta, last);
        for (unsigned i = 0; i + shift <= RS_R; ++i)
            locator[i + shift] ^= mul(&f, factor, previous[i]);
        if (2 * degree <= j) {
            degree = j + 1 - degree;
            memcpy(previous, saved, sizeof(previous));
            last = delta;
            shift = 1;
        } else {
            ++shift;
        }
    }
    if (!degree || degree > RS_T)
        return ASPEM_ECC4_UNCORRECTABLE;

    /* Find roots only in the transmitted portion of the shortened word.
     * A locator that would correct a virtual zero pad is not admissible. */
    unsigned pos[RS_T], count = 0;
    uint16_t locations[RS_T];
    for (unsigned i = 0; i < n; ++i) {
        unsigned exponent = n - 1 - i;
        uint16_t inverse = f.exp[RS_N - exponent];
        uint16_t value = locator[degree];
        for (unsigned j = degree; j > 0; --j)
            value = mul(&f, value, inverse) ^ locator[j - 1];
        if (!value) {
            if (count >= degree)
                return ASPEM_ECC4_UNCORRECTABLE;
            pos[count] = i;
            locations[count++] = f.exp[exponent];
        }
    }
    if (count != degree)
        return ASPEM_ECC4_UNCORRECTABLE;

    /* Solve the small Vandermonde system for symbol magnitudes. Verify
     * all eight syndromes afterward before returning corrected bytes. */
    uint16_t matrix[RS_T][RS_T + 1] = {{0}};
    for (unsigned i = 0; i < degree; ++i) {
        for (unsigned j = 0; j < degree; ++j)
            matrix[i][j] = f.exp[((i + 1) * f.log[locations[j]]) % RS_N];
        matrix[i][degree] = s[i];
    }
    for (unsigned i = 0; i < degree; ++i) {
        unsigned pivot = i;
        while (pivot < degree && !matrix[pivot][i])
            ++pivot;
        if (pivot == degree)
            return ASPEM_ECC4_UNCORRECTABLE;
        for (unsigned j = i; j <= degree; ++j) {
            uint16_t v = matrix[i][j];
            matrix[i][j] = matrix[pivot][j];
            matrix[pivot][j] = v;
        }
        uint16_t denominator = matrix[i][i];
        for (unsigned j = i; j <= degree; ++j)
            matrix[i][j] = divgf(&f, matrix[i][j], denominator);
        for (unsigned row = 0; row < degree; ++row) {
            if (row == i)
                continue;
            uint16_t factor = matrix[row][i];
            for (unsigned j = i; j <= degree; ++j)
                matrix[row][j] ^= mul(&f, factor, matrix[i][j]);
        }
    }
    for (unsigned i = 0; i < degree; ++i) {
        if (!matrix[i][degree])
            return ASPEM_ECC4_UNCORRECTABLE;
        word[pos[i]] ^= matrix[i][degree];
    }
    unsigned tail = (unsigned)((size * 8) % 9);
    if ((tail && (word[k - 1] >> tail)) || syndromes(&f, word, n, s))
        return ASPEM_ECC4_UNCORRECTABLE;
    pack(word, payload, size);
    pack(word + k, parity, 9);
    return degree;
}

void aspem_ecc4_decode_page(const uint8_t raw[ASPEM_ECC4_RAW_PAGE],
                            uint8_t logical[ASPEM_ECC4_LOGICAL_PAGE],
                            uint8_t status[ASPEM_ECC4_BLOCKS]) {
    for (unsigned i = 0; i < ASPEM_ECC4_BLOCKS; ++i) {
        size_t size = i == 4 ? 19 : 512;
        uint8_t parity[9];
        memcpy(logical + i * 512, raw + i * 521, size);
        memcpy(parity, raw + i * 521 + size, sizeof(parity));
        status[i] = (uint8_t)aspem_ecc4_decode(logical + i * 512, size, parity);
    }
}

void aspem_ecc4_encode_page(const uint8_t logical[ASPEM_ECC4_LOGICAL_PAGE],
                            uint8_t raw[ASPEM_ECC4_RAW_PAGE]) {
    for (unsigned i = 0; i < ASPEM_ECC4_BLOCKS; ++i) {
        size_t size = i == 4 ? 19 : 512;
        memcpy(raw + i * 521, logical + i * 512, size);
        aspem_ecc4_encode(logical + i * 512, size, raw + i * 521 + size);
    }
}
