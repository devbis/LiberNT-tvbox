/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the Mali-450 two-level page-table builder
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include "mali450_pgt.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void)
{
    M450_PGT Pgt;
    ULONGLONG Phys;
    ULONG Entry;
    M450_DMA_MAPPING Maps[3] = {
        { 0x800000, 0, 0x400000, M450_MAP_READ, 0 },
        { 0x0, 0, 0x1000, M450_MAP_READ, 0 },
        { 0x400000, 0, 0x400000, M450_MAP_READ, 0 },
    };

    CHECK(M450PgtInitialize(&Pgt, 4) == STATUS_SUCCESS);
    CHECK(M450PgtMap(&Pgt, 0x1000000, 0x80000000, 3 * 4096, M450_MAP_READ | M450_MAP_WRITE) == STATUS_SUCCESS);
    CHECK(M450PgtTranslate(&Pgt, 0x1000000 + 4096 + 0x123, &Phys, &Entry));
    CHECK(Phys == 0x80000000ULL + 4096 + 0x123);
    CHECK((Entry & 0xFFF) == (M450_PTE_PRESENT | M450_PTE_READ | M450_PTE_WRITE));
    CHECK(!M450PgtTranslate(&Pgt, 0x1000000 + 3 * 4096, &Phys, &Entry));

    CHECK(M450PgtMap(&Pgt, 0x1001000, 0x90000000, 4096, M450_MAP_READ) == STATUS_OBJECT_NAME_COLLISION);
    CHECK(M450PgtMap(&Pgt, 0x2000001, 0x90000000, 4096, M450_MAP_READ) == STATUS_INVALID_PARAMETER);
    CHECK(M450PgtMap(&Pgt, 0x2000000, 0x90000000, 4096, M450_MAP_WRITE) == STATUS_INVALID_PARAMETER);
    CHECK(M450PgtMap(&Pgt, M450_GPU_VA_LIMIT, 0x90000000, 4096, M450_MAP_READ) == STATUS_INVALID_PARAMETER);
    CHECK(M450PgtMap(&Pgt, 0x2000000, 0xFFFFF000ULL, 8192, M450_MAP_READ) == STATUS_INVALID_PARAMETER);
    CHECK(M450PgtMap(&Pgt, 0x2000000, 0x1FFFFF000ULL, 4096, M450_MAP_READ) == STATUS_INVALID_PARAMETER);

    CHECK(M450PgtMap(&Pgt, 0x3000000, 0x90000000, 4096, M450_MAP_READ) == STATUS_SUCCESS);
    CHECK(M450PgtMap(&Pgt, 0x5000000, 0x90000000, 4096, M450_MAP_READ) == STATUS_SUCCESS);
    CHECK(M450PgtMap(&Pgt, 0x7000000, 0x90000000, 4096, M450_MAP_READ) == STATUS_INSUFFICIENT_RESOURCES);
    CHECK((M450PgtRootPhysical(&Pgt) & 0xFFF) == 0);

    CHECK(M450PgtPagesForMappings(Maps, 3) == 4);
    CHECK(M450PgtPagesForMappings(Maps, 0) == 1);
    Maps[2].GpuVa = 0x1000;
    Maps[2].Size = 0x1000;
    CHECK(M450PgtPagesForMappings(Maps, 3) == 3);
    Maps[0].GpuVa = 0x400000;
    CHECK(M450PgtPagesForMappings(Maps, 3) == 3);

    M450PgtReset(&Pgt);
    CHECK(!M450PgtTranslate(&Pgt, 0x1000000, &Phys, &Entry));
    M450PgtDestroy(&Pgt);
    printf(failures ? "FAILED\n" : "OK\n");
    return failures != 0;
}
