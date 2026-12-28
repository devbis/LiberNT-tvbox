/*
 * PROJECT:     LiberNT Amlogic SC2 support library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Clocks, resets and power domains of the Amlogic SC2 (S905X4) named by a device tree node
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <libernt/drivers/fdtdrv.h>

#ifdef __cplusplus
extern "C" {
#endif

NTSTATUS
NTAPI
MesonSc2EnableClock(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index);

NTSTATUS
NTAPI
MesonSc2ReleaseReset(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index);

NTSTATUS
NTAPI
MesonSc2PulseReset(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index);

NTSTATUS
NTAPI
MesonSc2PowerOn(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index);

ULONG64
NTAPI
MesonSc2SecureCall(
    _In_ ULONG Function,
    _In_ ULONG Argument0,
    _In_ ULONG Argument1,
    _In_ ULONG Argument2,
    _In_ ULONG Argument3);

#ifdef __cplusplus
}
#endif
