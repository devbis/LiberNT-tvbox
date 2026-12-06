/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali-450 (Utgard) hardware core: SoC bring-up, L2, MMUs, GP and PP job start and interrupts
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include "mali450_abi.h"

typedef struct _M450_EVENTS
{
    ULONG Gp;
    ULONG GpMmu;
    ULONG Pp[M450_MAX_PP];
    ULONG PpMmu[M450_MAX_PP];
} M450_EVENTS, *PM450_EVENTS;

typedef struct _M450_HW
{
    PUCHAR Registers;
    SIZE_T Length;
    PUCHAR Cru;
    ULONG GpVersion;
    ULONG PpVersion;
    ULONG L2Size;
    ULONG PpCount;
    ULONG ActiveKind;
    ULONG ActivePpMask;
    volatile LONG GpPending;
    volatile LONG GpMmuPending;
    volatile LONG PpPending[M450_MAX_PP];
    volatile LONG PpMmuPending[M450_MAX_PP];
} M450_HW, *PM450_HW;

NTSTATUS
M450HwStart(
    _Inout_ PM450_HW Hw,
    _In_ PHYSICAL_ADDRESS Base,
    _In_ SIZE_T Length,
    _In_ ULONG PpCount);

VOID
M450HwStop(
    _Inout_ PM450_HW Hw);

NTSTATUS
M450HwReset(
    _Inout_ PM450_HW Hw);

BOOLEAN
M450HwInterrupt(
    _Inout_ PM450_HW Hw);

VOID
M450HwPollRaw(
    _Inout_ PM450_HW Hw);

/* Diagnostic read of a GPU register by offset from the register base. */
ULONG
M450HwReadRegister(
    _In_ const M450_HW *Hw,
    _In_ ULONG Offset);

VOID
M450HwTakeEvents(
    _Inout_ PM450_HW Hw,
    _Out_ PM450_EVENTS Events);

NTSTATUS
M450HwStartJob(
    _Inout_ PM450_HW Hw,
    _In_ const M450_JOB *Job,
    _In_ ULONG PageDirectory);

VOID
M450HwFinishJob(
    _Inout_ PM450_HW Hw);

/* Events must be the accumulation of everything taken since the job started. */
BOOLEAN
M450HwJobFinished(
    _In_ const M450_HW *Hw,
    _In_ const M450_EVENTS *Events,
    _Out_ PBOOLEAN Failed);
NTSTATUS M450CpllScale(_Inout_ PM450_HW Hw, _Out_ PULONG After);
NTSTATUS M450SetGpuClock(_Inout_ PM450_HW Hw, _In_ ULONG Mux, _In_ ULONG Div, _Out_ PULONG Before, _Out_ PULONG After);

