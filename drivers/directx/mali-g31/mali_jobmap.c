/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keeps the page table of a job slot between jobs and changes only what differs
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "mali_jobmap.h"

#define MALI_JOBMAP_WORDS   ((MALI_MAX_MAPPINGS + 31) / 32)
#define BIT_IS_SET(Bits, Index) (((Bits)[(Index) / 32] >> ((Index) % 32)) & 1)
#define BIT_SET(Bits, Index)    ((Bits)[(Index) / 32] |= 1UL << ((Index) % 32))

static BOOLEAN
MaliJobMapSame(
    _In_ const MALI_JOBMAP *JobMap,
    _In_ ULONG Old,
    _In_ const MALI_DMA_MAPPING *Mapping,
    _In_ ULONGLONG Stamp)
{
    const MALI_DMA_MAPPING *Known = &JobMap->Mappings[Old];

    return JobMap->Stamps[Old] == Stamp && Known->GpuVa == Mapping->GpuVa && Known->Physical == Mapping->Physical &&
           Known->Size == Mapping->Size && Known->Flags == Mapping->Flags;
}

/* Jobs of one program name their buffers mostly in the same order, so the same place is tried first. */
static ULONG
MaliJobMapFind(
    _In_ const MALI_JOBMAP *JobMap,
    _In_ ULONG Hint,
    _In_ const MALI_DMA_MAPPING *Mapping,
    _In_ ULONGLONG Stamp)
{
    ULONG Old;

    if (Stamp == 0)
        return JobMap->Count;
    if (Hint < JobMap->Count && MaliJobMapSame(JobMap, Hint, Mapping, Stamp))
        return Hint;
    for (Old = 0; Old < JobMap->Count; ++Old)
    {
        if (MaliJobMapSame(JobMap, Old, Mapping, Stamp))
            break;
    }
    return Old;
}

static NTSTATUS
MaliJobMapWrite(
    _Inout_ PMALI_PGT Pgt,
    _In_ const MALI_DMA_MAPPING *Mappings,
    _In_ ULONG Count,
    _In_ const ULONG *Present,
    _In_ MALI_JOBMAP_MAP *Map,
    _In_ PVOID Context,
    _Out_ ULONG *Mapped)
{
    ULONG Index;

    *Mapped = 0;
    for (Index = 0; Index < Count; ++Index)
    {
        NTSTATUS Status;

        if (BIT_IS_SET(Present, Index))
            continue;
        Status = Map(Context, Pgt, &Mappings[Index]);
        if (!NT_SUCCESS(Status))
            return Status;
        ++*Mapped;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
MaliJobMapUpdate(
    _Inout_ PMALI_JOBMAP JobMap,
    _Inout_ PMALI_PGT Pgt,
    _In_ const MALI_DMA_MAPPING *Mappings,
    _In_ ULONG Count,
    _In_ MALI_JOBMAP_STAMP *Stamp,
    _In_ MALI_JOBMAP_MAP *Map,
    _In_ PVOID Context,
    _Out_ ULONG *Mapped)
{
    ULONG Kept[MALI_JOBMAP_WORDS] = {0};
    ULONG Present[MALI_JOBMAP_WORDS] = {0};
    ULONG Index;
    NTSTATUS Status;

    ASSERT(Count <= MALI_MAX_MAPPINGS);
    ASSERT(JobMap->Count <= MALI_MAX_MAPPINGS);
    for (Index = 0; Index < Count; ++Index)
    {
        ULONG Old;

        JobMap->NewStamps[Index] = Stamp(Context, &Mappings[Index]);
        Old = MaliJobMapFind(JobMap, Index, &Mappings[Index], JobMap->NewStamps[Index]);
        if (Old == JobMap->Count)
            continue;
        ASSERT(!BIT_IS_SET(Kept, Old));
        BIT_SET(Kept, Old);
        BIT_SET(Present, Index);
    }

    /* A page table from before the first job or after a failure holds nothing to keep */
    if (JobMap->Count == 0)
        (VOID)MaliPgtReset(Pgt);
    for (Index = 0; Index < JobMap->Count; ++Index)
    {
        if (!BIT_IS_SET(Kept, Index))
            MaliPgtUnmap(Pgt, JobMap->Mappings[Index].GpuVa, JobMap->Mappings[Index].Size);
    }
    JobMap->Count = 0;

    Status = MaliJobMapWrite(Pgt, Mappings, Count, Present, Map, Context, Mapped);
    if (Status == STATUS_INSUFFICIENT_RESOURCES)
    {
        /* Tables that earlier jobs left empty use up the pool */
        RtlZeroMemory(Present, sizeof(Present));
        (VOID)MaliPgtReset(Pgt);
        Status = MaliJobMapWrite(Pgt, Mappings, Count, Present, Map, Context, Mapped);
    }
    if (!NT_SUCCESS(Status))
        return Status;

    RtlCopyMemory(JobMap->Mappings, Mappings, Count * sizeof(*Mappings));
    RtlCopyMemory(JobMap->Stamps, JobMap->NewStamps, Count * sizeof(*JobMap->Stamps));
    JobMap->Count = Count;
    return STATUS_SUCCESS;
}
