/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali-G31 per-submission page table: mapping, isolation and table accounting
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <kmt_test.h>
#include "../../../../drivers/directx/mali-g31/mali_pgt.h"
#include "../../../../drivers/directx/mali-g31/mali_regs.h"

START_TEST(MaliPgt)
{
    MALI_PGT Pgt;
    MALI_DMA_MAPPING Maps[3];
    ULONGLONG Phys;
    ULONGLONG Entry;
    NTSTATUS Status;

    ok_irql(PASSIVE_LEVEL);
    Status = MaliPgtInitialize(&Pgt, 8);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        skip(FALSE, "Cannot allocate the page-table pool\n");
        return;
    }

    ok_eq_hex(MaliPgtMap(&Pgt, 0x1000000, 0x80000000ULL, 3 * 4096, MALI_MAP_READ | MALI_MAP_WRITE), STATUS_SUCCESS);
    ok(MaliPgtTranslate(&Pgt, 0x1000000 + 4096 + 0x123, &Phys, &Entry), "Mapped address does not translate\n");
    ok_eq_ulonglong(Phys, 0x80000000ULL + 4096 + 0x123);
    ok((Entry & MALI_PTE_XN) == MALI_PTE_XN, "Non-executable mapping lacks XN\n");
    ok((Entry & MALI_PTE_AP_RDONLY) == 0, "Writable mapping is read-only\n");
    ok(!MaliPgtTranslate(&Pgt, 0x1000000 + 3 * 4096, &Phys, &Entry), "Unmapped page translates\n");

    ok_eq_hex(MaliPgtMap(&Pgt, 0x1001000, 0x90000000ULL, 4096, MALI_MAP_READ), STATUS_OBJECT_NAME_COLLISION);
    ok_eq_hex(MaliPgtMap(&Pgt, 0x2000001, 0x90000000ULL, 4096, MALI_MAP_READ), STATUS_INVALID_PARAMETER);
    ok_eq_hex(MaliPgtMap(&Pgt, 0x2000000, 0x90000000ULL, 4096, MALI_MAP_WRITE), STATUS_INVALID_PARAMETER);
    ok_eq_hex(MaliPgtMap(&Pgt, MALI_GPU_VA_LIMIT, 0x90000000ULL, 4096, MALI_MAP_READ), STATUS_INVALID_PARAMETER);

    ok_eq_hex(MaliPgtMap(&Pgt, 0x3000000, 0x90000000ULL, 4096, MALI_MAP_READ | MALI_MAP_EXECUTE), STATUS_SUCCESS);
    ok(MaliPgtTranslate(&Pgt, 0x3000000, &Phys, &Entry), "Executable mapping does not translate\n");
    ok((Entry & MALI_PTE_XN) == 0, "Executable mapping has XN\n");
    ok((Entry & MALI_PTE_AP_RDONLY) != 0, "Read-only mapping is writable\n");

    RtlZeroMemory(Maps, sizeof(Maps));
    Maps[0].GpuVa = 0x400000;
    Maps[0].Size = 0x200000;
    Maps[1].GpuVa = 0;
    Maps[1].Size = 0x1000;
    Maps[2].GpuVa = 0x200000;
    Maps[2].Size = 0x200000;
    ok_eq_ulong(MaliPgtPagesForMappings(Maps, 3), 4);
    ok_eq_ulong(MaliPgtPagesForMappings(Maps, 0), 0);
    Maps[0].GpuVa = 0x40000000ULL;
    ok_eq_ulong(MaliPgtPagesForMappings(Maps, 3), 5);

    ok_eq_hex(MaliPgtReset(&Pgt), STATUS_SUCCESS);
    ok(!MaliPgtTranslate(&Pgt, 0x1000000, &Phys, &Entry), "Reset kept a mapping\n");
    MaliPgtDestroy(&Pgt);
}
