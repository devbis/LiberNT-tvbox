/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Two-level 32-bit Utgard MMU page table built per job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include "mali450_abi.h"

#define M450_PGT_PAGE_SIZE      4096ULL
#define M450_PGT_ENTRIES        1024UL
#define M450_PGT_POOL_PAGES     128UL

typedef struct _M450_PGT
{
    PULONG Base;
    PHYSICAL_ADDRESS BasePhys;
    ULONG Capacity;
    ULONG Used;
} M450_PGT, *PM450_PGT;

NTSTATUS
M450PgtInitialize(
    _Out_ PM450_PGT Pgt,
    _In_ ULONG Pages);

VOID
M450PgtDestroy(
    _Inout_ PM450_PGT Pgt);

VOID
M450PgtReset(
    _Inout_ PM450_PGT Pgt);

NTSTATUS
M450PgtMap(
    _Inout_ PM450_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Physical,
    _In_ ULONGLONG Size,
    _In_ ULONG Flags);

/* Clears the page entries of a range (the tables stay allocated). */
VOID
M450PgtUnmap(
    _Inout_ PM450_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Size);

ULONG
M450PgtRootPhysical(
    _In_ const M450_PGT *Pgt);

ULONG
M450PgtPagesForMappings(
    _In_reads_(Count) const M450_DMA_MAPPING *Mappings,
    _In_ ULONG Count);

BOOLEAN
M450PgtTranslate(
    _In_ const M450_PGT *Pgt,
    _In_ ULONGLONG GpuVa,
    _Out_ PULONGLONG Physical,
    _Out_ PULONG Entry);
