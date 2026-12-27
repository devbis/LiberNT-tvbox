/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A BCM4339 radio gets the calibration of the board it is on
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "cyw43455.h"
#include <libernt/drivers/fdtdrv.h>
#include <stdio.h>
#include <hostrt.h>

static PCSTR File;
static UCHAR Blob[131072];
static LONG Opened;

NTSTATUS NTAPI FdtDriverOpenByCompatible(PCSTR Compatible, PFDT_DRIVER_TREE Tree)
{
    const VOID *List;
    ULONG Length;
    FILE *Stream;

    if (File == NULL)
        return STATUS_NOT_FOUND;
    Stream = fopen(File, "rb");
    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", File);
    Length = (ULONG)fread(Blob, 1, sizeof(Blob), Stream);
    fclose(Stream);
    HOST_CHECK(FdtOpen(Blob, Length, &Tree->Fdt));
    List = FdtGetProperty(&Tree->Fdt, FdtRootNode(&Tree->Fdt), "compatible", &Length);
    HOST_CHECK(List != NULL);
    if (!FdtStringListContains(List, Length, Compatible))
        return STATUS_NOT_FOUND;
    ++Opened;
    return STATUS_SUCCESS;
}

VOID NTAPI FdtDriverClose(PFDT_DRIVER_TREE Tree) { --Opened; }

#include "board_nvram.h"

static VOID Expect(PCSTR DeviceTree, PCWSTR Path)
{
    File = DeviceTree;
    HOST_CHECK(RtlCompareMemory(CywBcm4339NvramPath(), Path, (wcslen(Path) + 1) * sizeof(WCHAR)) == (wcslen(Path) + 1) * sizeof(WCHAR));
    HOST_CHECK(Opened == 0);
}

int main(void)
{
    Expect(VONTAR_X4_DTB, CYW_FW_4339_X4_NVRAM);
    Expect(VONTAR_X3_DTB, CYW_FW_4339_NVRAM);
    Expect(NULL, CYW_FW_4339_NVRAM);
    return HOST_CHECK_DONE();
}
