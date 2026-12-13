/* Modified for Aspem on 2026-12-13: ported to the independent native runtime. */
/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ASPEM_DEVICE_PROFILE_H
#define ASPEM_DEVICE_PROFILE_H
/* Host performance observation is not architectural device state. */
#define EMU_PROF_INC(event) ((void)0)
#define EMU_PROF_TIME_START() INT64_C(0)
#define EMU_PROF_TIME_END(event, start) ((void)(start))
#endif
