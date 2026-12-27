/*
 * PROJECT:     LiberNT Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Debug output kept in memory that survives a restart (DEBUGPORT=RAM:address:size)
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntoskrnl.h>
#include "kd.h"

/* A Linux kernel on the same machine shows this layout as /sys/fs/pstore/console-ramoops-0 */
#define KDP_RAM_LOG_SIGNATURE 0x43474244

typedef struct _KDP_RAM_LOG
{
    ULONG Signature;
    /* Where the next byte goes, and how many bytes are valid */
    ULONG Start;
    ULONG Size;
    UCHAR Data[ANYSIZE_ARRAY];
} KDP_RAM_LOG, *PKDP_RAM_LOG;

ULONG KdpRamLogAddress;
ULONG KdpRamLogSize;

static volatile KDP_RAM_LOG *KdpRamLog;
static ULONG KdpRamLogCapacity;

#ifdef _M_ARM64
#define KDP_RAM_LOG_MAP_BASE 0xFFFFFC0000000000ULL

static
BOOLEAN
KdpRamLogIsMapped(VOID)
{
    ULONG_PTR Address = (ULONG_PTR)(KDP_RAM_LOG_MAP_BASE | KdpRamLogAddress);
    ULONG_PTR End = Address + KdpRamLogSize;

    for (; Address < End; Address += PAGE_SIZE)
    {
        ARM64_AT(S1E1W, Address);
        ARM64_ISB();
        if (ARM64_READ_SYSREG(PAR_EL1) & 1)
            return FALSE;
    }

    return TRUE;
}

static
PVOID
KdpRamLogMap(VOID)
{
    return KdpRamLogIsMapped() ? (PVOID)(ULONG_PTR)(KDP_RAM_LOG_MAP_BASE | KdpRamLogAddress) : NULL;
}

static
VOID
KdpRamLogFlush(
    _In_ volatile const VOID *Address,
    _In_ ULONG Length)
{
    ULONG DcacheLineSize, IcacheLineSize;
    ULONG_PTR Line, End = (ULONG_PTR)Address + Length;

    KiArm64GetCacheLineSizes(&DcacheLineSize, &IcacheLineSize);
    for (Line = (ULONG_PTR)Address & ~((ULONG_PTR)DcacheLineSize - 1); Line < End; Line += DcacheLineSize)
        ARM64_DC(CIVAC, Line);
    ARM64_DSB(SY);
}
#elif !defined(KDP_RAM_LOG_HOST_TEST)
/* TODO: map the log on the other architectures */
static PVOID KdpRamLogMap(VOID) { return NULL; }
static VOID KdpRamLogFlush(_In_ volatile const VOID *Address, _In_ ULONG Length) { }
#endif

static
VOID
NTAPI
KdpRamPrint(
    _In_ PCCH String,
    _In_ ULONG Length)
{
    ULONG Position, Chunk, Index;

    if (Length > KdpRamLogCapacity)
    {
        String += Length - KdpRamLogCapacity;
        Length = KdpRamLogCapacity;
    }

    while (Length != 0)
    {
        Position = KdpRamLog->Start;
        ASSERT(Position < KdpRamLogCapacity);
        Chunk = min(Length, KdpRamLogCapacity - Position);

        /* The memory may be mapped as device memory, which takes no unaligned access */
        for (Index = 0; Index < Chunk; Index++)
            KdpRamLog->Data[Position + Index] = (UCHAR)String[Index];
        KdpRamLogFlush(&KdpRamLog->Data[Position], Chunk);

        KdpRamLog->Size = min(KdpRamLog->Size + Chunk, KdpRamLogCapacity);
        KdpRamLog->Start = (Position + Chunk == KdpRamLogCapacity) ? 0 : Position + Chunk;
        KdpRamLogFlush(KdpRamLog, FIELD_OFFSET(KDP_RAM_LOG, Data));

        String += Chunk;
        Length -= Chunk;
    }
}

NTSTATUS
NTAPI
KdpRamInit(
    _In_ PKD_DISPATCH_TABLE DispatchTable,
    _In_ ULONG BootPhase)
{
    if (!KdpDebugMode.Ram)
        return STATUS_PORT_DISCONNECTED;

    if (BootPhase != 0)
        return STATUS_SUCCESS;

    if ((KdpRamLogAddress & (PAGE_SIZE - 1)) || KdpRamLogSize < PAGE_SIZE ||
        KdpRamLogSize > MAXULONG - KdpRamLogAddress)
    {
        return STATUS_INVALID_PARAMETER;
    }

    KdpRamLog = KdpRamLogMap();
    if (KdpRamLog == NULL)
        return STATUS_NOT_MAPPED_VIEW;

    KdpRamLogCapacity = KdpRamLogSize - FIELD_OFFSET(KDP_RAM_LOG, Data);
    KdpRamLog->Start = 0;
    KdpRamLog->Size = 0;
    KdpRamLog->Signature = KDP_RAM_LOG_SIGNATURE;
    KdpRamLogFlush(KdpRamLog, FIELD_OFFSET(KDP_RAM_LOG, Data));

    DispatchTable->KdpPrintRoutine = KdpRamPrint;
    InsertTailList(&KdProviders, &DispatchTable->KdProvidersList);
    return STATUS_SUCCESS;
}

/* EOF */
