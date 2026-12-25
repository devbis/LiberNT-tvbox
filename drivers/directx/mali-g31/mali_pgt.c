/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel-built AArch64 4K page table of one Mali job slot
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "mali_pgt.h"
#include "mali_regs.h"

#define MALI_PGT_L1_SHIFT   30
#define MALI_PGT_L2_SHIFT   21
#define MALI_PGT_L3_SHIFT   12
#define MALI_PGT_INDEX(va, shift)   ((ULONG)(((va) >> (shift)) & (MALI_PGT_ENTRIES - 1)))

static VOID
MaliPgtMarkDirty(_Inout_ PMALI_PGT Pgt, _In_ const ULONGLONG *Table)
{
    ULONG Page = (ULONG)((Table - Pgt->Base) / MALI_PGT_ENTRIES);

    ASSERT(Page < Pgt->Used);
    Pgt->Dirty[Page / 32] |= 1UL << (Page % 32);
}

NTSTATUS
MaliPgtInitialize(
    _Out_ PMALI_PGT Pgt,
    _In_ ULONG Pages)
{
    PHYSICAL_ADDRESS Low;
    PHYSICAL_ADDRESS High;
    PHYSICAL_ADDRESS Boundary;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    ASSERT(Pages >= 4 && Pages <= MALI_PGT_POOL_PAGES);
    RtlZeroMemory(Pgt, sizeof(*Pgt));
    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFULL;
    Boundary.QuadPart = 0;
    Pgt->Base = MmAllocateContiguousMemorySpecifyCache(
        (SIZE_T)Pages * MALI_PGT_PAGE_SIZE, Low, High, Boundary, MmCached);
    if (Pgt->Base == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Pgt->BasePhys = MmGetPhysicalAddress(Pgt->Base);
    ASSERT((Pgt->BasePhys.QuadPart & (MALI_PGT_PAGE_SIZE - 1)) == 0);
    RtlZeroMemory(Pgt->Base, (SIZE_T)Pages * MALI_PGT_PAGE_SIZE);
    Pgt->Capacity = Pages;
    Pgt->Used = 1;
    MaliPgtMarkDirty(Pgt, Pgt->Base);
    return STATUS_SUCCESS;
}

VOID
MaliPgtDestroy(_Inout_ PMALI_PGT Pgt)
{
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    if (Pgt->Base != NULL)
        MmFreeContiguousMemorySpecifyCache(Pgt->Base, (SIZE_T)Pgt->Capacity * MALI_PGT_PAGE_SIZE, MmCached);
    RtlZeroMemory(Pgt, sizeof(*Pgt));
}

/*
 * The tables are ordinary cached memory (building 128 MB of tiler heap mappings in non-cached memory took 23 ms per
 * job), and the GPU does not snoop the CPU caches, so the tables that changed are cleaned to memory before the GPU walks them.
 */
VOID
MaliPgtSync(_Inout_ PMALI_PGT Pgt)
{
#if defined(__aarch64__) || defined(_M_ARM64)
    ULONG Page;

    for (Page = 0; Page < Pgt->Used; ++Page)
    {
        PUCHAR Va = (PUCHAR)Pgt->Base + (SIZE_T)Page * MALI_PGT_PAGE_SIZE;
        PUCHAR End = Va + MALI_PGT_PAGE_SIZE;

        if (!(Pgt->Dirty[Page / 32] & (1UL << (Page % 32))))
            continue;
        for (; Va < End; Va += 64)
            __asm__ volatile("dc civac, %0" : : "r"(Va) : "memory");
    }
    __asm__ volatile("dsb sy" : : : "memory");
#endif
    RtlZeroMemory(Pgt->Dirty, sizeof(Pgt->Dirty));
}

NTSTATUS
MaliPgtReset(_Inout_ PMALI_PGT Pgt)
{
    ASSERT(Pgt->Base != NULL);
    ASSERT(Pgt->Used >= 1 && Pgt->Used <= Pgt->Capacity);
    RtlZeroMemory(Pgt->Base, (SIZE_T)Pgt->Used * MALI_PGT_PAGE_SIZE);
    Pgt->Used = 1;
    RtlZeroMemory(Pgt->Dirty, sizeof(Pgt->Dirty));
    MaliPgtMarkDirty(Pgt, Pgt->Base);
    return STATUS_SUCCESS;
}

ULONGLONG
MaliPgtRootPhysical(_In_ const MALI_PGT *Pgt)
{
    return (ULONGLONG)Pgt->BasePhys.QuadPart;
}

static PULONGLONG
MaliPgtTableVa(_In_ const MALI_PGT *Pgt, _In_ ULONGLONG Entry)
{
    ULONGLONG Offset = (Entry & MALI_PTE_ADDRESS_MASK) - (ULONGLONG)Pgt->BasePhys.QuadPart;

    ASSERT(Offset < (ULONGLONG)Pgt->Capacity * MALI_PGT_PAGE_SIZE);
    return (PULONGLONG)((PUCHAR)Pgt->Base + Offset);
}

static PULONGLONG
MaliPgtNextTable(_Inout_ PMALI_PGT Pgt, _Inout_ PULONGLONG Parent, _In_ ULONG Index)
{
    PULONGLONG Slot = &Parent[Index];
    PULONGLONG Table;

    if (*Slot != 0)
        return MaliPgtTableVa(Pgt, *Slot);
    if (Pgt->Used >= Pgt->Capacity)
        return NULL;
    Table = Pgt->Base + (ULONGLONG)Pgt->Used * (MALI_PGT_PAGE_SIZE / sizeof(ULONGLONG));
    *Slot = ((ULONGLONG)Pgt->BasePhys.QuadPart + (ULONGLONG)Pgt->Used * MALI_PGT_PAGE_SIZE) | MALI_PTE_TYPE_TABLE;
    ++Pgt->Used;
    MaliPgtMarkDirty(Pgt, Parent);
    MaliPgtMarkDirty(Pgt, Table);
    return Table;
}

NTSTATUS
MaliPgtMap(
    _Inout_ PMALI_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Physical,
    _In_ ULONGLONG Size,
    _In_ ULONG Flags)
{
    ULONGLONG Pte;
    ULONGLONG Offset;

    ASSERT(Pgt->Base != NULL);
    if (Size == 0 || ((GpuVa | Physical | Size) & (MALI_PGT_PAGE_SIZE - 1)) != 0 ||
        GpuVa >= MALI_GPU_VA_LIMIT || Size > MALI_GPU_VA_LIMIT - GpuVa ||
        (Flags & ~MALI_MAP_ALL) != 0 || (Flags & MALI_MAP_READ) == 0 ||
        Physical + Size < Physical || (Physical + Size) > (1ULL << 48))
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Cached in the GPU L2 like the Linux driver; CPU mappings are write combined and jobs clean and invalidate at their boundaries */
    Pte = MALI_PTE_TYPE_PAGE | MALI_PTE_AP_UNPRIV | MALI_PTE_SH_IS | MALI_PTE_ATTRIDX(MALI_ATTR_INDEX_WRITEBACK) |
          MALI_PTE_AF | MALI_PTE_NG;
    if (!(Flags & MALI_MAP_WRITE))
        Pte |= MALI_PTE_AP_RDONLY;
    if (!(Flags & MALI_MAP_EXECUTE))
        Pte |= MALI_PTE_XN;

    for (Offset = 0; Offset < Size;)
    {
        ULONGLONG Va = GpuVa + Offset;
        PULONGLONG L1 = Pgt->Base;
        PULONGLONG L2;
        PULONGLONG L3;
        ULONG Index = MALI_PGT_INDEX(Va, MALI_PGT_L3_SHIFT);
        ULONGLONG Count = min((ULONGLONG)(MALI_PGT_ENTRIES - Index), (Size - Offset) / MALI_PGT_PAGE_SIZE);

        L2 = MaliPgtNextTable(Pgt, L1, MALI_PGT_INDEX(Va, MALI_PGT_L1_SHIFT));
        if (L2 == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        L3 = MaliPgtNextTable(Pgt, L2, MALI_PGT_INDEX(Va, MALI_PGT_L2_SHIFT));
        if (L3 == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        MaliPgtMarkDirty(Pgt, L3);
        /* One leaf table covers 2 MiB: fill its run of entries without walking from the root again */
        for (; Count != 0; --Count, ++Index, Offset += MALI_PGT_PAGE_SIZE)
        {
            if (L3[Index] != 0)
                return STATUS_OBJECT_NAME_COLLISION;
            L3[Index] = ((Physical + Offset) & MALI_PTE_ADDRESS_MASK) | Pte;
        }
    }
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

VOID
MaliPgtUnmap(
    _Inout_ PMALI_PGT Pgt,
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Size)
{
    ULONGLONG Offset;

    ASSERT(((GpuVa | Size) & (MALI_PGT_PAGE_SIZE - 1)) == 0);
    ASSERT(GpuVa < MALI_GPU_VA_LIMIT && Size <= MALI_GPU_VA_LIMIT - GpuVa);
    for (Offset = 0; Offset < Size;)
    {
        ULONGLONG Va = GpuVa + Offset;
        ULONG Index = MALI_PGT_INDEX(Va, MALI_PGT_L3_SHIFT);
        ULONGLONG Count = min((ULONGLONG)(MALI_PGT_ENTRIES - Index), (Size - Offset) / MALI_PGT_PAGE_SIZE);
        ULONGLONG Entry = Pgt->Base[MALI_PGT_INDEX(Va, MALI_PGT_L1_SHIFT)];
        PULONGLONG L3;

        ASSERT(Entry != 0);
        Entry = MaliPgtTableVa(Pgt, Entry)[MALI_PGT_INDEX(Va, MALI_PGT_L2_SHIFT)];
        ASSERT(Entry != 0);
        L3 = MaliPgtTableVa(Pgt, Entry);
        MaliPgtMarkDirty(Pgt, L3);
        for (; Count != 0; --Count, ++Index, Offset += MALI_PGT_PAGE_SIZE)
        {
            ASSERT(L3[Index] != 0);
            L3[Index] = 0;
        }
    }
}

ULONG
MaliPgtPagesForMapping(
    _In_ ULONGLONG GpuVa,
    _In_ ULONGLONG Size)
{
    ULONGLONG Last;
    ULONGLONG L2Count;
    ULONGLONG L3Count;

    if (Size == 0)
        return 0;
    Last = GpuVa + Size - 1;
    L2Count = (Last >> MALI_PGT_L1_SHIFT) - (GpuVa >> MALI_PGT_L1_SHIFT) + 1;
    L3Count = (Last >> MALI_PGT_L2_SHIFT) - (GpuVa >> MALI_PGT_L2_SHIFT) + 1;
    return (ULONG)(L2Count + L3Count);
}

/* Exact table count for a set of non-overlapping mappings: tables shared by several mappings are counted once. */
ULONG
MaliPgtPagesForMappings(
    _In_ const MALI_DMA_MAPPING *Mappings,
    _In_ ULONG Count)
{
    ULONG Order[MALI_MAX_MAPPINGS];
    ULONGLONG NextL2 = 0;
    ULONGLONG NextL3 = 0;
    ULONGLONG Pages = 0;
    ULONG Index;
    ULONG Pos;

    ASSERT(Count <= MALI_MAX_MAPPINGS);
    for (Index = 0; Index < Count; ++Index)
    {
        for (Pos = Index; Pos > 0 && Mappings[Order[Pos - 1]].GpuVa > Mappings[Index].GpuVa; --Pos)
            Order[Pos] = Order[Pos - 1];
        Order[Pos] = Index;
    }

    for (Index = 0; Index < Count; ++Index)
    {
        const MALI_DMA_MAPPING *Map = &Mappings[Order[Index]];
        ULONGLONG Last;
        ULONGLONG First;

        if (Map->Size == 0)
            continue;
        Last = Map->GpuVa + Map->Size - 1;

        First = Map->GpuVa >> MALI_PGT_L1_SHIFT;
        if (First < NextL2)
            First = NextL2;
        if ((Last >> MALI_PGT_L1_SHIFT) >= First)
        {
            Pages += (Last >> MALI_PGT_L1_SHIFT) - First + 1;
            NextL2 = (Last >> MALI_PGT_L1_SHIFT) + 1;
        }
        First = Map->GpuVa >> MALI_PGT_L2_SHIFT;
        if (First < NextL3)
            First = NextL3;
        if ((Last >> MALI_PGT_L2_SHIFT) >= First)
        {
            Pages += (Last >> MALI_PGT_L2_SHIFT) - First + 1;
            NextL3 = (Last >> MALI_PGT_L2_SHIFT) + 1;
        }
    }
    return (ULONG)Pages;
}

BOOLEAN
MaliPgtTranslate(
    _In_ const MALI_PGT *Pgt,
    _In_ ULONGLONG GpuVa,
    _Out_ PULONGLONG Physical,
    _Out_ PULONGLONG Entry)
{
    ULONGLONG E;
    PULONGLONG Table = Pgt->Base;

    *Physical = 0;
    *Entry = 0;
    if (GpuVa >= MALI_GPU_VA_LIMIT)
        return FALSE;
    E = Table[MALI_PGT_INDEX(GpuVa, MALI_PGT_L1_SHIFT)];
    if (E == 0)
        return FALSE;
    Table = MaliPgtTableVa(Pgt, E);
    E = Table[MALI_PGT_INDEX(GpuVa, MALI_PGT_L2_SHIFT)];
    if (E == 0)
        return FALSE;
    Table = MaliPgtTableVa(Pgt, E);
    E = Table[MALI_PGT_INDEX(GpuVa, MALI_PGT_L3_SHIFT)];
    if (E == 0)
        return FALSE;
    *Entry = E;
    *Physical = (E & MALI_PTE_ADDRESS_MASK) | (GpuVa & (MALI_PGT_PAGE_SIZE - 1));
    return TRUE;
}
