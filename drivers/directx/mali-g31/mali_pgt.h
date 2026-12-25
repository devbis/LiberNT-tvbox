/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel-built AArch64 4K page table of one Mali job slot
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include "mali_abi.h"

#define MALI_PGT_PAGE_SIZE      4096ULL
#define MALI_PGT_PAGE_SHIFT     12
#define MALI_PGT_ENTRIES        512UL
#define MALI_PGT_POOL_PAGES     256UL

typedef struct _MALI_PGT
{
    PULONGLONG Base;
    PHYSICAL_ADDRESS BasePhys;
    ULONG Capacity;
    ULONG Used;
    /* Tables written since the last MaliPgtSync, one bit each */
    ULONG Dirty[MALI_PGT_POOL_PAGES / 32];
} MALI_PGT, *PMALI_PGT;

NTSTATUS
MaliPgtInitialize(
    _Out_ PMALI_PGT Pgt,
    _In_ ULONG Pages);

VOID
MaliPgtDestroy(
    _Inout_ PMALI_PGT Pgt);

VOID
MaliPgtSync(
    _Inout_ PMALI_PGT Pgt);

NTSTATUS
MaliPgtReset(
    _Inout_ PMALI_PGT Pgt);

NTSTATUS
MaliPgtMap(
    _Inout_ PMALI_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Physical,
    _In_ ULONGLONG Size,
    _In_ ULONG Flags);

/* Every page of the range must be mapped. */
VOID
MaliPgtUnmap(
    _Inout_ PMALI_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Size);

ULONGLONG
MaliPgtRootPhysical(
    _In_ const MALI_PGT *Pgt);

ULONG
MaliPgtPagesForMapping(
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Size);

ULONG
MaliPgtPagesForMappings(
    _In_ const MALI_DMA_MAPPING *Mappings,
    _In_ ULONG Count);

BOOLEAN
MaliPgtTranslate(
    _In_ const MALI_PGT *Pgt,
    _In_ ULONGLONG GpuVa,
    _Out_ PULONGLONG Physical,
    _Out_ PULONGLONG Entry);
