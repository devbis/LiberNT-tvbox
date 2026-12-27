/*
 * PROJECT:     LiberNT ARM64 DWC3 USB Glue Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     USB host path of the Amlogic SC2 (S905X4)
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <libernt/drivers/fdtdrv.h>

NTSTATUS
Sc2UsbInitializePhys(
    _In_ PFDT_DRIVER_TREE Tree);

NTSTATUS
Sc2UsbResetCore(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG CoreNode);

NTSTATUS
Sc2UsbConfigureCore(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG CoreNode);
