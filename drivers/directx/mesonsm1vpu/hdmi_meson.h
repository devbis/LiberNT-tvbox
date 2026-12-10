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
