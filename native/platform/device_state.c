/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "device_state.h"

#define DEVICE_HEADER 32u
static const uint8_t magic[8] = {'A', 'S', 'P', 'D', 'E', 'V', 0, 0};

static size_t wire_width(NativeStateKind kind) {
    switch (kind) {
    case NS_U8:
    case NS_BOOL:
        return 1;
    case NS_U16:
        return 2;
    case NS_U32:
        return 4;
    case NS_U64:
        return 8;
    }
    return 0;
}

static size_t host_width(NativeStateKind kind) {
    return kind == NS_BOOL ? sizeof(bool) : wire_width(kind);
}

static uint64_t read_scalar(const uint8_t* p, NativeStateKind kind) {
    switch (kind) {
    case NS_U8:
        return *p;
    case NS_BOOL: {
        bool v;
        memcpy(&v, p, sizeof(v));
        return v ? 1 : 0;
    }
    case NS_U16: {
        uint16_t v;
        memcpy(&v, p, sizeof(v));
        return v;
    }
    case NS_U32: {
        uint32_t v;
        memcpy(&v, p, sizeof(v));
        return v;
    }
    case NS_U64: {
        uint64_t v;
        memcpy(&v, p, sizeof(v));
        return v;
    }
    }
    return 0;
}

static bool write_scalar(uint8_t* p, NativeStateKind kind, uint64_t v) {
    switch (kind) {
    case NS_U8:
        *p = (uint8_t)v;
        return true;
    case NS_BOOL: {
        if (v > 1)
            return false;
        bool value = v != 0;
        memcpy(p, &value, sizeof(value));
        return true;
    }
    case NS_U16: {
        uint16_t value = (uint16_t)v;
        memcpy(p, &value, sizeof(value));
        return true;
    }
    case NS_U32: {
        uint32_t value = (uint32_t)v;
        memcpy(p, &value, sizeof(value));
        return true;
    }
    case NS_U64:
        memcpy(p, &v, sizeof(v));
        return true;
    }
    return false;
}

static uint8_t* blob_data(const DeviceState* d, const NativeStateBlob* blob) {
    uint8_t* data;
    memcpy(&data, (const uint8_t*)d + blob->pointer_offset, sizeof(data));
    return data;
}

static void copy_scalar_fields(DeviceState* dst, const DeviceState* src) {
    for (size_t i = 0; i < src->type->state_field_count; ++i) {
        const NativeStateField* f = &src->type->state_fields[i];
        memcpy((uint8_t*)dst + f->offset, (const uint8_t*)src + f->offset,
               f->count * host_width(f->kind));
    }
}

bool native_device_copy_fields(DeviceState* dst, const DeviceState* src) {
    if (!dst || !src || !src->type || dst->type != src->type || dst->base != src->base ||
        !src->type->state_fields)
        return false;
    for (size_t i = 0; i < src->type->state_blob_count; ++i) {
        const NativeStateBlob* b = &src->type->state_blobs[i];
        size_t len = b->length(src);
        if (len != b->length(dst) || (len && (!blob_data(src, b) || !blob_data(dst, b))))
            return false;
    }
    copy_scalar_fields(dst, src);
    for (size_t i = 0; i < src->type->state_blob_count; ++i) {
        const NativeStateBlob* b = &src->type->state_blobs[i];
        size_t len = b->length(src);
        if (len)
            memcpy(blob_data(dst, b), blob_data(src, b), len);
    }
    return true;
}

size_t native_device_state_size(const DeviceState* d) {
    if (!d || !d->type || !d->type->state_fields || !d->type->state_version)
        return 0;
    size_t size = DEVICE_HEADER;
    for (size_t i = 0; i < d->type->state_field_count; ++i) {
        const NativeStateField* f = &d->type->state_fields[i];
        size += f->count * wire_width(f->kind);
    }
    for (unsigned i = 0; i < d->bank_count; ++i)
        size += 4 + d->banks[i].count;
    for (size_t i = 0; i < d->type->state_blob_count; ++i) {
        const NativeStateBlob* b = &d->type->state_blobs[i];
        size_t len = b->length(d);
        if (size > UINT32_MAX - 4u || len > UINT32_MAX - 4u - size || (len && !blob_data(d, b)))
            return 0;
        size += 4 + len;
    }
    return size;
}

static unsigned reference_encoding(const NativeBlobReference* ref) {
    return !ref ? 1 : ref->erased ? 3 : 2;
}
size_t native_device_referenced_size(const DeviceState* d, const NativeBlobReference* ref) {
    size_t full = native_device_state_size(d);
    if (!full || !ref)
        return full;
    if (!d->type->state_blob_count || !ref->size || (!ref->erased && !ref->data) ||
        ref->size != d->type->state_blobs[0].length(d) || ref->size > full)
        return 0;
    return full - ref->size;
}
bool native_device_blob_matches(const DeviceState* d, const NativeBlobReference* ref) {
    if (!ref || !native_device_referenced_size(d, ref))
        return false;
    const uint8_t* data = blob_data(d, &d->type->state_blobs[0]);
    if (!ref->erased)
        return memcmp(data, ref->data, ref->size) == 0;
    uint8_t erased[4096];
    memset(erased, 0xff, sizeof(erased));
    for (size_t offset = 0; offset < ref->size;) {
        size_t chunk = MIN(sizeof(erased), ref->size - offset);
        if (memcmp(data + offset, erased, chunk))
            return false;
        offset += chunk;
    }
    return true;
}
bool native_device_save_referenced(const DeviceState* d, uint8_t* bytes, size_t size,
                                   const NativeBlobReference* ref) {
    if (!d || !d->type || !bytes || (ref && !native_device_blob_matches(d, ref)))
        return false;
    size_t expected = native_device_referenced_size(d, ref);
    if (!expected || size != expected || size > UINT32_MAX)
        return false;
    memcpy(bytes, magic, sizeof(magic));
    stl_le_p(bytes + 8, reference_encoding(ref));
    stl_le_p(bytes + 12, (uint32_t)size);
    stl_le_p(bytes + 16, d->base);
    stl_le_p(bytes + 20, d->type->state_version);
    stl_le_p(bytes + 24, (uint32_t)d->type->state_field_count);
    stl_le_p(bytes + 28, d->bank_count);
    uint8_t* out = bytes + DEVICE_HEADER;
    for (size_t i = 0; i < d->type->state_field_count; ++i) {
        const NativeStateField* f = &d->type->state_fields[i];
        const uint8_t* field = (const uint8_t*)d + f->offset;
        size_t width = wire_width(f->kind);
        for (size_t j = 0; j < f->count; ++j) {
            uint64_t v = read_scalar(field + j * host_width(f->kind), f->kind);
            for (size_t k = 0; k < width; ++k)
                *out++ = (uint8_t)(v >> (8 * k));
        }
    }
    for (unsigned i = 0; i < d->bank_count; ++i) {
        stl_le_p(out, d->banks[i].count);
        out += 4;
        for (unsigned j = 0; j < d->banks[i].count; ++j)
            *out++ = d->banks[i].inputs[j].level != 0;
    }
    for (size_t i = 0; i < d->type->state_blob_count; ++i) {
        const NativeStateBlob* b = &d->type->state_blobs[i];
        size_t len = b->length(d);
        stl_le_p(out, (uint32_t)len);
        out += 4;
        if (i == 0 && ref)
            continue;
        if (len)
            memcpy(out, blob_data(d, b), len);
        out += len;
    }
    return out == bytes + size;
}

bool native_device_save_state(const DeviceState* d, uint8_t* bytes, size_t size) {
    return native_device_save_referenced(d, bytes, size, NULL);
}
bool native_device_load_referenced(DeviceState* d, const uint8_t* bytes, size_t size,
                                   const NativeBlobReference* ref) {
    if (!d || !d->type || !bytes)
        return false;
    size_t expected = native_device_referenced_size(d, ref);
    if (!expected || size != expected || memcmp(bytes, magic, sizeof(magic)) ||
        ldl_le_p(bytes + 8) != reference_encoding(ref) || ldl_le_p(bytes + 12) != size ||
        ldl_le_p(bytes + 16) != d->base || ldl_le_p(bytes + 20) != d->type->state_version ||
        ldl_le_p(bytes + 24) != d->type->state_field_count || ldl_le_p(bytes + 28) != d->bank_count)
        return false;

    /* Decode only explicitly named guest fields into temporary storage.
     * Validate everything before committing. The target retains its
     * realized callbacks, links, IRQ routing and timer objects. */
    DeviceState* scratch = calloc(1, d->type->bytes);
    if (!scratch)
        return false;
    scratch->type = d->type;
    scratch->base = d->base;
    const uint8_t* in = bytes + DEVICE_HEADER;
    bool ok = true;
    for (size_t i = 0; ok && i < d->type->state_field_count; ++i) {
        const NativeStateField* f = &d->type->state_fields[i];
        uint8_t* field = (uint8_t*)scratch + f->offset;
        size_t width = wire_width(f->kind);
        for (size_t j = 0; j < f->count; ++j) {
            uint64_t v = 0;
            for (size_t k = 0; k < width; ++k)
                v |= (uint64_t)*in++ << (8 * k);
            if (!write_scalar(field + j * host_width(f->kind), f->kind, v)) {
                ok = false;
                break;
            }
        }
    }
    const uint8_t* levels = in;
    for (unsigned i = 0; ok && i < d->bank_count; ++i) {
        if (ldl_le_p(in) != d->banks[i].count) {
            ok = false;
            break;
        }
        in += 4;
        for (unsigned j = 0; j < d->banks[i].count; ++j)
            if (*in++ > 1)
                ok = false;
    }
    for (size_t i = 0; ok && i < d->type->state_blob_count; ++i) {
        const NativeStateBlob* b = &d->type->state_blobs[i];
        size_t len = b->length(d);
        if (ldl_le_p(in) != len || b->length(scratch) != len) {
            ok = false;
            break;
        }
        in += 4 + ((i == 0 && ref) ? 0 : len);
    }
    ok = ok && in == bytes + size &&
         (!d->type->validate_state || d->type->validate_state(scratch)) &&
         (!d->type->state_compatible || d->type->state_compatible(d, scratch));
    if (ok) {
        copy_scalar_fields(d, scratch);
        in = levels;
        for (unsigned i = 0; i < d->bank_count; ++i) {
            in += 4;
            for (unsigned j = 0; j < d->banks[i].count; ++j)
                d->banks[i].inputs[j].level = *in++;
        }
        for (size_t i = 0; i < d->type->state_blob_count; ++i) {
            const NativeStateBlob* b = &d->type->state_blobs[i];
            size_t len = b->length(d);
            in += 4;
            if (i == 0 && ref) {
                if (ref->erased)
                    memset(blob_data(d, b), 0xff, len);
                else
                    memcpy(blob_data(d, b), ref->data, len);
                continue;
            }
            if (len)
                memcpy(blob_data(d, b), in, len);
            in += len;
        }
    }
    free(scratch);
    return ok;
}

bool native_device_load_state(DeviceState* d, const uint8_t* bytes, size_t size) {
    return native_device_load_referenced(d, bytes, size, NULL);
}
