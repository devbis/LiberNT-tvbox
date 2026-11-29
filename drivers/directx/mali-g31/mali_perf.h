/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Performance counter dump layout and session state machine
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include "mali_regs.h"

#define MALI_PERF_COUNTERS_PER_BLOCK    64UL
#define MALI_PERF_BYTES_PER_COUNTER     4UL

typedef enum _MALI_PERF_STATE
{
    MaliPerfOff,
    MaliPerfIdle,
    MaliPerfSampling,
    MaliPerfCleaning,
    MaliPerfDead
} MALI_PERF_STATE;

typedef enum _MALI_PERF_ACTION
{
    MaliPerfActionNone,
    MaliPerfActionClean,
    MaliPerfActionDone
} MALI_PERF_ACTION;

/* One job manager block, one tiler block, one block per L2 slice and one per shader core slot up to the highest present */
static inline ULONG
MaliPerfBlockCount(_In_ ULONG MemFeatures, _In_ ULONG ShaderPresent)
{
    ULONG L2Slices = ((MemFeatures >> 8) & 0xF) + 1;
    ULONG Cores = 0;

    while (ShaderPresent != 0)
    {
        ++Cores;
        ShaderPresent >>= 1;
    }
    return L2Slices + Cores + 2;
}

static inline ULONG
MaliPerfDumpBytes(_In_ ULONG MemFeatures, _In_ ULONG ShaderPresent)
{
    return MaliPerfBlockCount(MemFeatures, ShaderPresent) * MALI_PERF_COUNTERS_PER_BLOCK * MALI_PERF_BYTES_PER_COUNTER;
}

static inline BOOLEAN
MaliPerfInFlight(_In_ MALI_PERF_STATE State)
{
    return State == MaliPerfSampling || State == MaliPerfCleaning;
}

static inline NTSTATUS
MaliPerfEnableState(_Inout_ MALI_PERF_STATE *State)
{
    if (*State != MaliPerfOff)
        return STATUS_DEVICE_BUSY;
    *State = MaliPerfIdle;
    return STATUS_SUCCESS;
}

static inline NTSTATUS
MaliPerfRequestSample(_Inout_ MALI_PERF_STATE *State)
{
    switch (*State)
    {
        case MaliPerfIdle:
            *State = MaliPerfSampling;
            return STATUS_SUCCESS;
        case MaliPerfDead:
            return STATUS_DEVICE_NOT_READY;
        case MaliPerfOff:
            return STATUS_INVALID_DEVICE_STATE;
        default:
            return STATUS_DEVICE_BUSY;
    }
}

static inline MALI_PERF_ACTION
MaliPerfOnGpuEvents(_Inout_ MALI_PERF_STATE *State, _In_ ULONG Events)
{
    if (*State == MaliPerfSampling && (Events & MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE))
    {
        *State = MaliPerfCleaning;
        return MaliPerfActionClean;
    }
    if (*State == MaliPerfCleaning && (Events & MALI_GPU_IRQ_CLEAN_CACHES_DONE))
    {
        *State = MaliPerfIdle;
        return MaliPerfActionDone;
    }
    return MaliPerfActionNone;
}

/* A hardware reset drops the counter configuration and the dump address space */
static inline VOID
MaliPerfOnReset(_Inout_ MALI_PERF_STATE *State)
{
    if (*State != MaliPerfOff)
        *State = MaliPerfDead;
}

static inline NTSTATUS
MaliPerfDisableState(_Inout_ MALI_PERF_STATE *State)
{
    if (*State == MaliPerfSampling || *State == MaliPerfCleaning)
        return STATUS_DEVICE_BUSY;
    if (*State == MaliPerfOff)
        return STATUS_INVALID_DEVICE_STATE;
    *State = MaliPerfOff;
    return STATUS_SUCCESS;
}
