/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host test for the page table that is kept between the jobs of a slot
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include "mali_jobmap.h"
#include "mali_regs.h"

enum { Buffers = 24, PoolPages = 40, Rounds = 20000 };

static int failures;

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* The pages of a buffer are named by its stamp: another stamp stands for other pages at the same address. */
typedef struct { MALI_DMA_MAPPING Map; ULONGLONG Stamp; ULONGLONG Pages; } BUFFER;

static BUFFER All[Buffers];
static ULONGLONG LastStamp;
static MALI_PGT Pgt;
static MALI_JOBMAP JobMap;
static ULONGLONG Seen[PoolPages][MALI_PGT_ENTRIES];
static ULONG Random = 1;
static int FailAt = -1;

static ULONG Next(ULONG Limit)
{
    Random = Random * 1103515245u + 12345u;
    return (Random >> 16) % Limit;
}

static BUFFER *FindBuffer(ULONGLONG Physical)
{
    for (int i = 0; i < Buffers; ++i)
    {
        if (All[i].Map.Physical == Physical)
            return &All[i];
    }
    abort();
}

static void NewPages(BUFFER *Buffer)
{
    Buffer->Stamp = ++LastStamp;
    Buffer->Pages = 0x100000000ull + LastStamp * 0x1000000ull;
}

static ULONGLONG Stamp(PVOID Context, const MALI_DMA_MAPPING *Mapping)
{
    (void)Context;
    return FindBuffer(Mapping->Physical)->Stamp;
}

static NTSTATUS Map(PVOID Context, PMALI_PGT Table, const MALI_DMA_MAPPING *Mapping)
{
    (void)Context;
    if (FailAt >= 0 && FailAt-- == 0)
        return STATUS_INVALID_PARAMETER;
    return MaliPgtMap(Table, Mapping->GpuVa, FindBuffer(Mapping->Physical)->Pages, Mapping->Size, Mapping->Flags);
}

/* The GPU sees only the tables that were cleaned out of the CPU cache */
static void SyncToGpu(void)
{
    for (ULONG Page = 0; Page < Pgt.Used; ++Page)
    {
        if (Pgt.Dirty[Page / 32] >> (Page % 32) & 1)
            memcpy(Seen[Page], Pgt.Base + (size_t)Page * MALI_PGT_ENTRIES, sizeof(Seen[Page]));
    }
    CHECK(memcmp(Seen, Pgt.Base, Pgt.Used * sizeof(Seen[0])) == 0);
    MaliPgtSync(&Pgt);
}

static ULONGLONG CountPages(void)
{
    ULONGLONG Count = 0;

    for (ULONG Page = 0; Page < Pgt.Used; ++Page)
    {
        for (ULONG Index = 0; Index < MALI_PGT_ENTRIES; ++Index)
            Count += (Seen[Page][Index] & MALI_PTE_AF) != 0;
    }
    return Count;
}

static ULONG Run(const MALI_DMA_MAPPING *Mappings, ULONG Count)
{
    ULONGLONG Expected = 0, Physical, Entry;
    ULONG Mapped = 0;

    CHECK(MaliJobMapUpdate(&JobMap, &Pgt, Mappings, Count, Stamp, Map, NULL, &Mapped) == STATUS_SUCCESS);
    SyncToGpu();
    for (ULONG i = 0; i < Count; ++i)
    {
        const BUFFER *Buffer = FindBuffer(Mappings[i].Physical);

        for (ULONGLONG Offset = 0; Offset < Mappings[i].Size; Offset += 4096, ++Expected)
        {
            if (!MaliPgtTranslate(&Pgt, Mappings[i].GpuVa + Offset, &Physical, &Entry) || Physical != Buffer->Pages + Offset ||
                !(Entry & MALI_PTE_AP_RDONLY) != !!(Mappings[i].Flags & MALI_MAP_WRITE))
            {
                CHECK(!"a page of the job is wrong");
                return Mapped;
            }
        }
    }
    CHECK(CountPages() == Expected);
    return Mapped;
}

int main(void)
{
    MALI_DMA_MAPPING Job[Buffers], Swap;
    ULONG Mapped, Remapped = 0, Resets = 0;

    CHECK(MaliPgtInitialize(&Pgt, PoolPages) == STATUS_SUCCESS);
    for (int i = 0; i < Buffers; ++i)
    {
        All[i].Map = (MALI_DMA_MAPPING){0x100000ull + i * 0x1ff000ull, 0xC0000000ull + i * 0x1000000ull, (1 + i * 3) * 4096ull,
                                        i % 2 ? MALI_MAP_READ : MALI_MAP_READ | MALI_MAP_WRITE, 0};
        NewPages(&All[i]);
        Job[i] = All[i].Map;
    }

    CHECK(Run(Job, 8) == 8);
    CHECK(Run(Job, 8) == 0);
    Swap = Job[1];
    Job[1] = Job[6];
    Job[6] = Swap;
    CHECK(Run(Job, 8) == 0);
    CHECK(Run(Job, 3) == 0);
    CHECK(Run(Job, 8) == 5);
    NewPages(FindBuffer(Job[2].Physical));
    CHECK(Run(Job, 8) == 1);
    Job[3].Flags ^= MALI_MAP_WRITE;
    CHECK(Run(Job, 8) == 1);
    Job[4].Size += 4096;
    CHECK(Run(Job, 8) == 1);

    FindBuffer(Job[5].Physical)->Stamp = 0;
    CHECK(Run(Job, 8) == 1);
    CHECK(Run(Job, 8) == 1);
    NewPages(FindBuffer(Job[5].Physical));

    FailAt = 0;
    CHECK(MaliJobMapUpdate(&JobMap, &Pgt, Job, 8, Stamp, Map, NULL, &Mapped) == STATUS_INVALID_PARAMETER);
    FailAt = -1;
    CHECK(Run(Job, 8) == 8);

    for (int Round = 0; Round < Rounds && failures == 0; ++Round)
    {
        ULONG Count = 0, Used = Pgt.Used;

        for (int i = 0; i < Buffers; ++i)
        {
            if (Next(50) == 0)
                NewPages(&All[i]);
            if (Next(200) == 0)
                All[i].Map.GpuVa = 0x100000ull + i * 0x1ff000ull + Next(4) * 0x10000000ull;
            if (Next(4) != 0)
                Job[Count++] = All[i].Map;
        }
        for (ULONG i = 0; i + 1 < Count && Next(3) == 0; ++i)
        {
            Swap = Job[i];
            Job[i] = Job[i + 1];
            Job[i + 1] = Swap;
        }
        Remapped += Run(Job, Count);
        Resets += Pgt.Used < Used;
    }
    CHECK(Resets != 0);
    CHECK(Remapped < Rounds * Buffers / 2);
    MaliPgtDestroy(&Pgt);
    printf("jobmap_test: %s (%lu mappings written, %lu pool resets)\n", failures ? "FAILED" : "OK", (unsigned long)Remapped, (unsigned long)Resets);
    return failures != 0;
}
