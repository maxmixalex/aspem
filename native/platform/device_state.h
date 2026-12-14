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
#define NS_FIELD(T, member, K, scalar)                                                             \
    {offsetof(T, member), sizeof(((T*)0)->member) / sizeof(scalar), K}
#define NS_BYTE(T, m) NS_FIELD(T, m, NS_U8, uint8_t)
#define NS_HALF(T, m) NS_FIELD(T, m, NS_U16, uint16_t)
#define NS_WORD(T, m) NS_FIELD(T, m, NS_U32, uint32_t)
#define NS_LONG(T, m) NS_FIELD(T, m, NS_U64, uint64_t)
#define NS_FLAG(T, m) NS_FIELD(T, m, NS_BOOL, bool)

bool native_device_copy_fields(DeviceState* dst, const DeviceState* src);
size_t native_device_state_size(const DeviceState* device);
bool native_device_save_state(const DeviceState* device, uint8_t* bytes, size_t size);
bool native_device_load_state(DeviceState* device, const uint8_t* bytes, size_t size);
#endif
