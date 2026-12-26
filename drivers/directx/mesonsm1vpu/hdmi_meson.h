/*
 * PROJECT:     LiberNT Amlogic SM1 VPU display miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     HDMI cold start interface
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

NTSTATUS
Msm1HdmiColdStart(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _In_ PUCHAR Vpu,
    _In_ ULONG VpuSize,
    _Out_ PULONG Width,
    _Out_ PULONG Height);

/* The timings the driver can drive; a mode change re-times the live output (see Msm1HdmiSetMode). */
BOOLEAN
Msm1HdmiModeSupported(_In_ ULONG Width, _In_ ULONG Height);

BOOLEAN
Msm1HdmiEdidAllowsMode(
    _In_reads_bytes_(Length) const UCHAR *Edid,
    _In_ ULONG Length,
    _In_ ULONG Width,
    _In_ ULONG Height);

NTSTATUS
Msm1HdmiSetMode(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _In_ PUCHAR Vpu,
    _In_ ULONG VpuSize,
    _In_ ULONG Width,
    _In_ ULONG Height);

/* Base block plus up to three extension blocks. */
#define MSM1_EDID_MAX_SIZE (4UL * 128UL)

NTSTATUS
Msm1HdmiReadEdid(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _Out_writes_bytes_(MSM1_EDID_MAX_SIZE) PUCHAR Edid,
    _Out_ PULONG Length);

/* PhyControl keeps the transmitter setting of the running output while the signal is off, and is 0 while it is on. */
NTSTATUS
Msm1HdmiSetSignal(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _Inout_ PULONG PhyControl,
    _In_ BOOLEAN On);

BOOLEAN
Msm1HdmiSinkPresent(_In_ PFDT_DRIVER_TREE VpuTree);

BOOLEAN
Msm1HdmiVerticalWindow(_In_ ULONG Width, _In_ ULONG Height, _Out_ PULONG FirstLine, _Out_ PULONG TotalLines);
