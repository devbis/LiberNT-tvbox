/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Two-level 32-bit Utgard MMU page table built per job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "mali450_pgt.h"

#define M450_PGT_PD_SHIFT   22
#define M450_PGT_PT_SHIFT   12
#define M450_PGT_PD_INDEX(va)   ((ULONG)(((va) >> M450_PGT_PD_SHIFT) & (M450_PGT_ENTRIES - 1)))
#define M450_PGT_PT_INDEX(va)   ((ULONG)(((va) >> M450_PGT_PT_SHIFT) & (M450_PGT_ENTRIES - 1)))

NTSTATUS
M450PgtInitialize(
    _Out_ PM450_PGT Pgt,
    _In_ ULONG Pages)
{
    PHYSICAL_ADDRESS Low;
    PHYSICAL_ADDRESS High;
    PHYSICAL_ADDRESS Boundary;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    ASSERT(Pages >= 2);
    RtlZeroMemory(Pgt, sizeof(*Pgt));
    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFULL;
    Boundary.QuadPart = 0;
    Pgt->Base = MmAllocateContiguousMemorySpecifyCache(
        (SIZE_T)Pages * M450_PGT_PAGE_SIZE, Low, High, Boundary, MmNonCached);
    if (Pgt->Base == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Pgt->BasePhys = MmGetPhysicalAddress(Pgt->Base);
    ASSERT((Pgt->BasePhys.QuadPart & (M450_PGT_PAGE_SIZE - 1)) == 0);
    RtlZeroMemory(Pgt->Base, (SIZE_T)Pages * M450_PGT_PAGE_SIZE);
    Pgt->Capacity = Pages;
    Pgt->Used = 1;
    return STATUS_SUCCESS;
}

VOID
M450PgtDestroy(_Inout_ PM450_PGT Pgt)
{
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    if (Pgt->Base != NULL)
        MmFreeContiguousMemorySpecifyCache(Pgt->Base, (SIZE_T)Pgt->Capacity * M450_PGT_PAGE_SIZE, MmNonCached);
    RtlZeroMemory(Pgt, sizeof(*Pgt));
}

VOID
M450PgtReset(_Inout_ PM450_PGT Pgt)
{
    ASSERT(Pgt->Base != NULL);
    ASSERT(Pgt->Used >= 1 && Pgt->Used <= Pgt->Capacity);
    RtlZeroMemory(Pgt->Base, (SIZE_T)Pgt->Used * M450_PGT_PAGE_SIZE);
    Pgt->Used = 1;
}

ULONG
M450PgtRootPhysical(_In_ const M450_PGT *Pgt)
{
    return (ULONG)Pgt->BasePhys.QuadPart;
}

static PULONG
M450PgtTableVa(_In_ const M450_PGT *Pgt, _In_ ULONG Entry)
{
    ULONGLONG Offset = (ULONGLONG)(Entry & M450_PTE_ADDRESS_MASK) - (ULONGLONG)Pgt->BasePhys.QuadPart;

    ASSERT(Offset < (ULONGLONG)Pgt->Capacity * M450_PGT_PAGE_SIZE);
    return (PULONG)((PUCHAR)Pgt->Base + Offset);
}

NTSTATUS
M450PgtMap(
    _Inout_ PM450_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Physical,
    _In_ ULONGLONG Size,
    _In_ ULONG Flags)
{
    ULONG Pte;
    ULONGLONG Offset;

    ASSERT(Pgt->Base != NULL);
    if (Size == 0 || ((GpuVa | Physical | Size) & (M450_PGT_PAGE_SIZE - 1)) != 0 ||
        GpuVa >= M450_GPU_VA_LIMIT || Size > M450_GPU_VA_LIMIT - GpuVa ||
        (Flags & ~M450_MAP_ALL) != 0 || (Flags & M450_MAP_READ) == 0 ||
        Physical > 0x100000000ULL || Size > 0x100000000ULL - Physical)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Pte = (ULONG)(M450_PTE_PRESENT | M450_PTE_READ);
    if (Flags & M450_MAP_WRITE)
        Pte |= (ULONG)M450_PTE_WRITE;

    for (Offset = 0; Offset < Size; Offset += M450_PGT_PAGE_SIZE)
    {
        ULONGLONG Va = GpuVa + Offset;
        PULONG Pde = &Pgt->Base[M450_PGT_PD_INDEX(Va)];
        PULONG Table;
        PULONG Slot;

        if (*Pde == 0)
        {
            if (Pgt->Used >= Pgt->Capacity)
                return STATUS_INSUFFICIENT_RESOURCES;
            Table = Pgt->Base + (SIZE_T)Pgt->Used * (M450_PGT_PAGE_SIZE / sizeof(ULONG));
            *Pde = (ULONG)((ULONGLONG)Pgt->BasePhys.QuadPart + (ULONGLONG)Pgt->Used * M450_PGT_PAGE_SIZE) |
                   (ULONG)M450_PTE_PRESENT;
            ++Pgt->Used;
        }
        else
        {
            Table = M450PgtTableVa(Pgt, *Pde);
        }
        Slot = &Table[M450_PGT_PT_INDEX(Va)];
        if (*Slot != 0)
            return STATUS_OBJECT_NAME_COLLISION;
        *Slot = (ULONG)(Physical + Offset) | Pte;
    }
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

VOID
M450PgtUnmap(_Inout_ PM450_PGT Pgt, _In_ ULONGLONG GpuVa, _In_ ULONGLONG Size)
{
    ULONGLONG Offset;

    for (Offset = 0; Offset < Size; Offset += M450_PGT_PAGE_SIZE)
    {
        ULONGLONG Va = GpuVa + Offset;
        ULONG Pde = Pgt->Base[M450_PGT_PD_INDEX(Va)];

        if (Pde != 0)
            M450PgtTableVa(Pgt, Pde)[M450_PGT_PT_INDEX(Va)] = 0;
    }
    KeMemoryBarrier();
}

/* Exact table count for non-overlapping mappings: page tables shared by several mappings are counted once. */
ULONG
M450PgtPagesForMappings(
    _In_reads_(Count) const M450_DMA_MAPPING *Mappings,
    _In_ ULONG Count)
{
    ULONG Order[M450_MAX_MAPPINGS];
    ULONGLONG Next = 0;
    ULONGLONG Pages = 1;
    ULONG Index;
    ULONG Pos;

    ASSERT(Count <= M450_MAX_MAPPINGS);
    for (Index = 0; Index < Count; ++Index)
    {
        for (Pos = Index; Pos > 0 && Mappings[Order[Pos - 1]].GpuVa > Mappings[Index].GpuVa; --Pos)
            Order[Pos] = Order[Pos - 1];
        Order[Pos] = Index;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        const M450_DMA_MAPPING *Map = &Mappings[Order[Index]];
        ULONGLONG First;
        ULONGLONG Last;

        if (Map->Size == 0)
            continue;
        First = Map->GpuVa >> M450_PGT_PD_SHIFT;
        Last = (Map->GpuVa + Map->Size - 1) >> M450_PGT_PD_SHIFT;
        if (First < Next)
            First = Next;
        if (Last >= First)
        {
            Pages += Last - First + 1;
            Next = Last + 1;
        }
    }
    return (ULONG)Pages;
}

BOOLEAN
M450PgtTranslate(
    _In_ const M450_PGT *Pgt,
    _In_ ULONGLONG GpuVa,
    _Out_ PULONGLONG Physical,
    _Out_ PULONG Entry)
{
    ULONG E;
    PULONG Table;

    *Physical = 0;
    *Entry = 0;
    if (GpuVa >= M450_GPU_VA_LIMIT)
        return FALSE;
    E = Pgt->Base[M450_PGT_PD_INDEX(GpuVa)];
    if (E == 0)
        return FALSE;
    Table = M450PgtTableVa(Pgt, E);
    E = Table[M450_PGT_PT_INDEX(GpuVa)];
    if (E == 0)
        return FALSE;
    *Entry = E;
    *Physical = (E & M450_PTE_ADDRESS_MASK) | (GpuVa & (M450_PGT_PAGE_SIZE - 1));
    return TRUE;
}
