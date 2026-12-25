/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali Bifrost hardware core: reset, power, interrupts, MMU address space and job slots
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include "mali_regs.h"
#include "mali_abi.h"

#define MALI_G31_MMIO_BASE      0xFFE40000ULL
#define MALI_G31_MMIO_SIZE      0x40000UL

typedef struct _MALI_GPU_INFO
{
    ULONG GpuId;
    ULONG L2Features;
    ULONG CoreFeatures;
    ULONG TilerFeatures;
    ULONG MemFeatures;
    ULONG MmuFeatures;
    ULONG AsPresent;
    ULONG JsPresent;
    ULONG ThreadMaxThreads;
    ULONG ThreadFeatures;
    ULONG ThreadMaxWorkgroup;
    ULONG ThreadMaxBarrier;
    ULONG TextureFeatures[4];
    ULONG AfbcFeatures;
    ULONG ShaderPresent;
    ULONG TilerPresent;
    ULONG L2Present;
} MALI_GPU_INFO, *PMALI_GPU_INFO;

typedef struct _MALI_HW
{
    PUCHAR Registers;
    SIZE_T Length;
    PUCHAR Hhi;
    PUCHAR Reset;
    MALI_GPU_INFO Info;
    BOOLEAN Powered;
    ULONG Level;
    volatile LONG GpuPending;
    volatile LONG JobPending;
    volatile LONG MmuPending;
} MALI_HW, *PMALI_HW;

#define MALI_HW_LEVEL_COUNT 7

NTSTATUS
MaliHwStart(
    _Inout_ PMALI_HW Hw,
    _In_ PHYSICAL_ADDRESS Base,
    _In_ SIZE_T Length);

VOID
MaliHwStop(
    _Inout_ PMALI_HW Hw);

NTSTATUS
MaliHwReset(
    _Inout_ PMALI_HW Hw);

VOID
MaliHwPerfEnable(_Inout_ PMALI_HW Hw, _In_ ULONG As, _In_ ULONG SetSel, _In_reads_(4) const ULONG *Masks);

VOID
MaliHwPerfDisable(_Inout_ PMALI_HW Hw);

VOID
MaliHwPerfSample(_Inout_ PMALI_HW Hw, _In_ ULONGLONG GpuVa);

VOID
MaliHwCleanCaches(_Inout_ PMALI_HW Hw);

NTSTATUS
MaliHwPowerOn(_Inout_ PMALI_HW Hw);

VOID
MaliHwPowerOff(_Inout_ PMALI_HW Hw);

VOID
MaliHwSetLevel(_Inout_ PMALI_HW Hw, _In_ ULONG Level);

BOOLEAN
MaliHwInterrupt(
    _Inout_ PMALI_HW Hw);

NTSTATUS
MaliHwAsProgram(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG As,
    _In_ ULONGLONG TransTab);

NTSTATUS
MaliHwAsDisable(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG As);

NTSTATUS
MaliHwStartJob(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG Slot,
    _In_ ULONG As,
    _In_ ULONGLONG JobChain);

VOID
MaliHwStopJob(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG Slot,
    _In_ BOOLEAN Hard);

VOID
MaliHwCancelNext(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG Slot);

ULONG
MaliHwJobStatus(
    _In_ PMALI_HW Hw,
    _In_ ULONG Slot);

VOID
MaliHwPollRaw(
    _Inout_ PMALI_HW Hw);

/* Returns whether an event is pending: dxgkrnl connects only the job interrupt line. */
BOOLEAN
MaliHwPollGpu(
    _Inout_ PMALI_HW Hw);

ULONG
MaliHwTakeJobEvents(
    _Inout_ PMALI_HW Hw);

ULONG
MaliHwTakeMmuEvents(
    _Inout_ PMALI_HW Hw);

ULONG
MaliHwTakeGpuEvents(
    _Inout_ PMALI_HW Hw);
