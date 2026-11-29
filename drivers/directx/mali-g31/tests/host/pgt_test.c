/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the Mali AArch64 page-table builder
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include "mali_pgt.h"
#include "mali_regs.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void)
{
    MALI_PGT Pgt;
    ULONGLONG Phys, Entry;

    CHECK(MaliPgtInitialize(&Pgt, 8) == STATUS_SUCCESS);

    CHECK(MaliPgtMap(&Pgt, 0x1000000, 0x80000000, 3 * 4096, MALI_MAP_READ | MALI_MAP_WRITE) == STATUS_SUCCESS);
    CHECK(MaliPgtTranslate(&Pgt, 0x1000000 + 4096 + 0x123, &Phys, &Entry));
    CHECK(Phys == 0x80000000ULL + 4096 + 0x123);
    CHECK((Entry & MALI_PTE_XN) == MALI_PTE_XN);
    CHECK((Entry & MALI_PTE_AP_RDONLY) == 0);
    CHECK((Entry & (7ULL << 2)) == MALI_PTE_ATTRIDX(MALI_ATTR_INDEX_WRITEBACK));
    CHECK((Entry & (3ULL << 8)) == MALI_PTE_SH_IS);
    CHECK(!MaliPgtTranslate(&Pgt, 0x1000000 + 3 * 4096, &Phys, &Entry));

    CHECK(MaliPgtMap(&Pgt, 0x1001000, 0x90000000, 4096, MALI_MAP_READ) == STATUS_OBJECT_NAME_COLLISION);
    CHECK(MaliPgtMap(&Pgt, 0x2000001, 0x90000000, 4096, MALI_MAP_READ) == STATUS_INVALID_PARAMETER);
    CHECK(MaliPgtMap(&Pgt, 0x2000000, 0x90000000, 4096, MALI_MAP_WRITE) == STATUS_INVALID_PARAMETER);
    CHECK(MaliPgtMap(&Pgt, MALI_GPU_VA_LIMIT, 0x90000000, 4096, MALI_MAP_READ) == STATUS_INVALID_PARAMETER);

    CHECK(MaliPgtMap(&Pgt, 0x3000000, 0x90000000, 4096, MALI_MAP_READ | MALI_MAP_EXECUTE) == STATUS_SUCCESS);
    CHECK(MaliPgtTranslate(&Pgt, 0x3000000, &Phys, &Entry));
    CHECK((Entry & MALI_PTE_XN) == 0);
    CHECK((Entry & MALI_PTE_AP_RDONLY) != 0);

    CHECK(MaliPgtPagesForMapping(0, 4096) == 2);
    CHECK(MaliPgtPagesForMapping(0x1FFFF000, 0x2000) == 3);
    CHECK(MaliPgtPagesForMapping(0, 0) == 0);

    {
        MALI_DMA_MAPPING Maps[3] = {
            { 0x400000, 0, 0x200000, MALI_MAP_READ, 0 },
            { 0x0, 0, 0x1000, MALI_MAP_READ, 0 },
            { 0x200000, 0, 0x200000, MALI_MAP_READ, 0 },
        };
        CHECK(MaliPgtPagesForMappings(Maps, 3) == 4);
        CHECK(MaliPgtPagesForMappings(Maps, 0) == 0);
        Maps[0].GpuVa = 0x40000000;
        CHECK(MaliPgtPagesForMappings(Maps, 3) == 5);
    }

    CHECK(MaliPgtMap(&Pgt, 0x40000000, 0x90000000, 4096, MALI_MAP_READ) == STATUS_SUCCESS);
    CHECK(MaliPgtMap(&Pgt, 0x80000000ULL, 0x90000000, 4096, MALI_MAP_READ) == STATUS_SUCCESS);
    CHECK(MaliPgtMap(&Pgt, 0xC0000000ULL, 0x90000000, 4096, MALI_MAP_READ) == STATUS_INSUFFICIENT_RESOURCES);

    CHECK(MaliPgtReset(&Pgt) == STATUS_SUCCESS);
    CHECK(!MaliPgtTranslate(&Pgt, 0x1000000, &Phys, &Entry));
    MaliPgtDestroy(&Pgt);

    printf(failures ? "pgt_test: %d failure(s)\n" : "pgt_test: ok\n", failures);
    return failures != 0;
}
