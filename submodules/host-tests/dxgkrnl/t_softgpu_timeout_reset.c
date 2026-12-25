/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dxgkrnl can map aperture pages again after a timeout reset or a map command it never submitted
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "sdk/lib/drivers/softgpu/softgpu.c"
#include "sdk/lib/drivers/softgpu/dma.c"
#include <hostrt.h>

#define PAGES 4

static SOFTGPU_DEVICE Device;
static UCHAR Memory[2][PAGES * PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static struct { MDL Mdl; PFN_NUMBER Pages[PAGES]; } Mdls[2];

static NTSTATUS
Map(ULONG Index, SIZE_T OffsetInPages)
{
    DXGK_BUILDPAGINGBUFFER_MAP_APERTURE Request = { 0 };

    Request.SegmentId = SOFTGPU_SEGMENT_ID;
    Request.OffsetInPages = OffsetInPages;
    Request.NumberOfPages = PAGES;
    Request.pMdl = &Mdls[Index].Mdl;
    return SoftGpuMapAperture(&Device, &Request);
}

static NTSTATUS
CountPages(PVOID Context, ULONGLONG Offset, PUCHAR SystemVa, const ULONG_PTR *Pfns, ULONG Count)
{
    HOST_CHECK_MSG(SystemVa == Memory[1] && Pfns[0] == Mdls[1].Pages[0], "the pages from before the reset are still used");
    *(PULONG)Context += Count;
    return STATUS_SUCCESS;
}

static ULONGLONG
Stamp(ULONG FirstPage, ULONG Pages)
{
    return SoftGpuApertureQueryStamp(&Device, SOFTGPU_APERTURE_BASE + FirstPage * PAGE_SIZE, Pages * PAGE_SIZE);
}

int
main(void)
{
    ULONG Index, Page, Count = 0;
    ULONGLONG First;

    Device.Magic = SOFTGPU_DEVICE_MAGIC;
    Device.RenderOnly = TRUE;
    Device.ApertureSize = 64 * PAGE_SIZE;
    KeInitializeSpinLock(&Device.FenceLock);
    KeInitializeSpinLock(&Device.ApertureLock);
    InitializeListHead(&Device.ApertureRanges);
    InitializeListHead(&Device.ProcessListHead);
    for (Index = 0; Index < 2; Index++)
    {
        MmInitializeMdl(&Mdls[Index].Mdl, Memory[Index], sizeof(Memory[Index]));
        Mdls[Index].Mdl.MappedSystemVa = Memory[Index];
        Mdls[Index].Mdl.MdlFlags |= MDL_MAPPED_TO_SYSTEM_VA;
        for (Page = 0; Page < PAGES; Page++)
            Mdls[Index].Pages[Page] = 0x100 * (Index + 1) + Page;
    }

    HOST_CHECK(Map(0, 8) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuDdiResetFromTimeout(&Device) == STATUS_SUCCESS && Device.Resetting);
    HOST_CHECK_MSG(HostPoolAllocations == HostPoolFrees, "the reset left a mapping over");
    if (!IsListEmpty(&Device.ApertureRanges))
        return HOST_CHECK_DONE();
    HOST_CHECK(SoftGpuDdiRestartFromTimeout(&Device) == STATUS_SUCCESS && !Device.Resetting);
    HOST_CHECK_MSG(Map(1, 8) == STATUS_SUCCESS, "the address cannot be mapped again after a reset");
    HOST_CHECK(SoftGpuApertureEnumeratePages(&Device, SOFTGPU_APERTURE_BASE + 8 * PAGE_SIZE, PAGES * PAGE_SIZE, CountPages, &Count) == STATUS_SUCCESS);
    HOST_CHECK(Count == PAGES);

    HOST_CHECK(Map(0, 16) == STATUS_SUCCESS && Map(0, 20) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Map(1, 18) == STATUS_SUCCESS, "pages of a map command that was never submitted cannot be mapped again");
    Count = 0;
    HOST_CHECK(SoftGpuApertureEnumeratePages(&Device, SOFTGPU_APERTURE_BASE + 18 * PAGE_SIZE, PAGES * PAGE_SIZE, CountPages, &Count) == STATUS_SUCCESS);
    HOST_CHECK(Count == PAGES);
    HOST_CHECK_MSG(HostPoolAllocations - HostPoolFrees == 2, "%u mappings are left, not 2", HostPoolAllocations - HostPoolFrees);
    SoftGpuReleaseApertureRanges(&Device);
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);

    HOST_CHECK(Stamp(32, PAGES) == 0);
    HOST_CHECK(Map(0, 32) == STATUS_SUCCESS && Map(1, 32 + PAGES) == STATUS_SUCCESS);
    First = Stamp(32, PAGES);
    HOST_CHECK(First != 0 && Stamp(33, PAGES - 1) == First);
    HOST_CHECK(Stamp(32 + PAGES, PAGES) != 0 && Stamp(32 + PAGES, PAGES) != First);
    HOST_CHECK_MSG(Stamp(32, PAGES + 1) == 0, "one stamp names the pages of two mappings");
    HOST_CHECK(Map(0, 32) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Stamp(32, PAGES) != 0 && Stamp(32, PAGES) != First, "new pages have the stamp of the old ones");
    SoftGpuReleaseApertureRanges(&Device);
    return HOST_CHECK_DONE();
}
