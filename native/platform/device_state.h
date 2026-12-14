/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ASPEM_DEVICE_STATE_H
#define ASPEM_DEVICE_STATE_H
#include "aspem_platform.h"

typedef enum { NS_U8, NS_U16, NS_U32, NS_U64, NS_BOOL } NativeStateKind;
typedef struct NativeStateField {
    size_t offset, count;
    NativeStateKind kind;
} NativeStateField;

typedef struct NativeStateBlob {
    size_t pointer_offset;
    size_t (*length)(const DeviceState*);
} NativeStateBlob;

/* Explicit guest-field declarations; no struct padding or pointer values
 * enter the wire format. Arrays encode their elements in index order.
 * Exact-width integer fields (including signed ones) use their bit pattern. */
/* Wire widths are constants, rather than a sizeof(T)/sizeof(T)
 * expression for scalar fields. Boolean storage width is host-specific. */
enum { NS_HOST_BOOL_BYTES = sizeof(bool) };
/* clang-format off */
#define NS_FIELD(T, m, kind, width) {offsetof(T, m), sizeof(((T*)0)->m) / (width), kind}
#define NS_BYTE(T, m) NS_FIELD(T, m, NS_U8, 1)
#define NS_HALF(T, m) NS_FIELD(T, m, NS_U16, 2)
#define NS_WORD(T, m) NS_FIELD(T, m, NS_U32, 4)
#define NS_LONG(T, m) NS_FIELD(T, m, NS_U64, 8)
#define NS_FLAG(T, m) NS_FIELD(T, m, NS_BOOL, NS_HOST_BOOL_BYTES)
/* clang-format on */

bool native_device_copy_fields(DeviceState* dst, const DeviceState* src);
size_t native_device_state_size(const DeviceState* device);
bool native_device_save_state(const DeviceState* device, uint8_t* bytes, size_t size);
bool native_device_load_state(DeviceState* device, const uint8_t* bytes, size_t size);
/* Machine-container-only encoding of a first blob that is already present
 * elsewhere in the container (or is entirely erased NAND, 0xff).
 * Ordinary standalone device records keep wire encoding 1. A reference
 * changes only the wire encoding, never the device's schema or ownership. */
typedef struct {
    const uint8_t* data;
    size_t size;
    bool erased;
} NativeBlobReference;
bool native_device_blob_matches(const DeviceState* device, const NativeBlobReference* reference);
size_t native_device_referenced_size(const DeviceState* device,
                                     const NativeBlobReference* reference);
bool native_device_save_referenced(const DeviceState* device, uint8_t* bytes, size_t size,
                                   const NativeBlobReference* reference);
bool native_device_load_referenced(DeviceState* device, const uint8_t* bytes, size_t size,
                                   const NativeBlobReference* reference);
#endif
