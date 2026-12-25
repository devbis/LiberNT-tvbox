/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keeps the page table of a job slot between jobs and changes only what differs
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "mali_pgt.h"

/* What the page table of one job slot maps now */
typedef struct _MALI_JOBMAP
{
    ULONG Count;
    MALI_DMA_MAPPING Mappings[MALI_MAX_MAPPINGS];
    ULONGLONG Stamps[MALI_MAX_MAPPINGS];
    ULONGLONG NewStamps[MALI_MAX_MAPPINGS];
} MALI_JOBMAP, *PMALI_JOBMAP;

/* Names the pages behind a mapping: a stamp is never used again for other pages. 0 means that they cannot be named. */
typedef ULONGLONG
MALI_JOBMAP_STAMP(
    _In_ PVOID Context,
    _In_ const MALI_DMA_MAPPING *Mapping);

typedef NTSTATUS
MALI_JOBMAP_MAP(
    _In_ PVOID Context,
    _Inout_ PMALI_PGT Pgt,
    _In_ const MALI_DMA_MAPPING *Mapping);

/* The mappings must not overlap. Mapped receives how many of them were written to the page table. */
NTSTATUS
MaliJobMapUpdate(
    _Inout_ PMALI_JOBMAP JobMap,
    _Inout_ PMALI_PGT Pgt,
    _In_ const MALI_DMA_MAPPING *Mappings,
    _In_ ULONG Count,
    _In_ MALI_JOBMAP_STAMP *Stamp,
    _In_ MALI_JOBMAP_MAP *Map,
    _In_ PVOID Context,
    _Out_ ULONG *Mapped);
