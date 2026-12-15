/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "aspem/machine.h"
#include "aspem_platform.h"

// These devices keep their register layouts private. Copy only selected
// latches and counters, never invoke MMIO or advance clocked devices.
size_t inspect_power(const DeviceState* device, AspemDebugField* fields, size_t capacity);
size_t inspect_digctl(const DeviceState* device, AspemDebugField* fields, size_t capacity);
size_t inspect_lradc(const DeviceState* device, AspemDebugField* fields, size_t capacity);
size_t inspect_dcp(const DeviceState* device, AspemDebugField* fields, size_t capacity);
size_t inspect_dri(const DeviceState* device, AspemDebugField* fields, size_t capacity);
size_t inspect_spdif(const DeviceState* device, AspemDebugField* fields, size_t capacity);
