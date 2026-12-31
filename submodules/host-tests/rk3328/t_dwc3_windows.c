/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The DWC3 glue forwards its memory to the xHCI device below it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <stdio.h>
#include <hostrt.h>
#include "dwc3_windows.h"

int main(void)
{
    ULONG64 Storage[64] = { 0 };
    PIO_RESOURCE_REQUIREMENTS_LIST List = (PVOID)Storage;
    PIO_RESOURCE_LIST Alternative = List->List;

    List->AlternativeLists = 2;
    Alternative->Count = 2;
    Alternative->Descriptors[0].Type = CmResourceTypeMemory;
    Alternative->Descriptors[0].Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Alternative->Descriptors[1].Type = CmResourceTypeInterrupt;
    Alternative->Descriptors[1].Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
    Alternative = (PIO_RESOURCE_LIST)&Alternative->Descriptors[2];
    Alternative->Count = 1;
    Alternative->Descriptors[0].Type = CmResourceTypeMemory;

    Arm64Dwc3OpenWindows(List);

    HOST_CHECK(List->List[0].Descriptors[0].Flags == (CM_RESOURCE_MEMORY_READ_WRITE | CM_RESOURCE_MEMORY_WINDOW_DECODE));
    HOST_CHECK(List->List[0].Descriptors[1].Flags == CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE);
    HOST_CHECK(Alternative->Descriptors[0].Flags == CM_RESOURCE_MEMORY_WINDOW_DECODE);
    return HOST_CHECK_DONE();
}
