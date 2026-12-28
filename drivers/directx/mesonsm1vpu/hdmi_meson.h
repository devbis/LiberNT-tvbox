/*
 * PROJECT:     LiberNT Amlogic SM1 VPU display miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     HDMI cold start interface
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

/* What differs between the chips the driver runs on. */
typedef struct _MSM1_SOC
{
    PCSTR Vpu;                      /* compatible of the display node */
    PCSTR Transmitter;              /* compatible of the HDMI transmitter node */
    ULONG64 TransmitterPhys;
    ULONG PhyControl;               /* first PHY register in the second region of the display node */
    ULONG PhyIdle;                  /* its value while the signal is off */
    ULONG PhyRegionSize;
    ULONG PhyRunning;               /* and while it is on, for up to 1.485 Gbit/s a lane */
    ULONG PllBase, PllLoop;         /* what the HDMI PLL registers 0 and 5 hold besides the rate */
    BOOLEAN LiveSwitch;             /* the loader starts the output; a mode change does not reset the transmitter */
    BOOLEAN ClockGated;             /* the transmitter needs the clock its node names */
    PCWSTR ChipType;
} MSM1_SOC, *PMSM1_SOC;

const MSM1_SOC *
Msm1FindSoc(_In_ PFDT_DRIVER_TREE Tree);

NTSTATUS
Msm1OpenDisplayNode(_Out_ PFDT_DRIVER_TREE Tree);

NTSTATUS
Msm1HdmiPrepare(_In_ PFDT_DRIVER_TREE VpuTree);

NTSTATUS
Msm1HdmiColdStart(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _In_ PUCHAR Vpu,
    _In_ ULONG VpuSize,
    _Out_ PULONG Width,
    _Out_ PULONG Height);

/* The timings the driver can drive; a mode change re-times the live output (see Msm1HdmiSetMode). */
BOOLEAN
Msm1HdmiModeSupported(_In_ PFDT_DRIVER_TREE VpuTree, _In_ ULONG Width, _In_ ULONG Height);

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
