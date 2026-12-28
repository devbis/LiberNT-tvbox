/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Amlogic display driver finds the HDMI transmitter and PHY of each board and drives nothing else
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <stdio.h>
#include <stdlib.h>
#include <hostrt.h>

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#undef READ_REGISTER_UCHAR
#undef WRITE_REGISTER_UCHAR
#undef KeStallExecutionProcessor
#undef KeDelayExecutionThread
#undef KeGetCurrentIrql
#undef DbgPrintEx
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define READ_REGISTER_UCHAR(Register) ((UCHAR)HostRead((PULONG)(Register)))
#define WRITE_REGISTER_UCHAR(Register, Value) HostWrite((PULONG)(Register), Value)
#define KeStallExecutionProcessor(Time) ((VOID)(Time))
#define KeDelayExecutionThread(Mode, Alertable, Interval) ((VOID)(Interval))
#define KeGetCurrentIrql() PASSIVE_LEVEL
#define DbgPrintEx(...) ((VOID)0)

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "sdk/lib/drivers/mesonsc2/mesonsc2.c"
#include "drivers/directx/mesonsm1vpu/hdmi_meson.c"

#define LIVE 0x33eb4252

typedef struct _HOST_BOARD
{
    PCSTR File;
    ULONG64 Vpu, Phy, HotPlug, Clock;
    ULONG ClockBit;
    BOOLEAN Retimes;
} HOST_BOARD;

typedef struct _HOST_WINDOW { ULONG64 Physical; ULONG Size; PUCHAR Registers; } HOST_WINDOW;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG Value; BOOLEAN Written; } HOST_CELL;

static HOST_WINDOW Windows[64];
static HOST_CELL Cells[64];
static ULONG WindowCount, CellCount;
static const HOST_BOARD *Board;
static UCHAR Blob[131072];
static ULONG BlobSize;

static HOST_CELL *Cell(ULONG64 Physical)
{
    ULONG Index;

    for (Index = 0; Index < CellCount; ++Index)
        if (Cells[Index].Physical == Physical)
            return &Cells[Index];
    HOST_CHECK(CellCount < RTL_NUMBER_OF(Cells));
    Cells[CellCount].Physical = Physical;
    return &Cells[CellCount++];
}

static HOST_CELL *CellOf(PULONG Register)
{
    ULONG Index;

    for (Index = 0; Index < WindowCount; ++Index)
        if (Windows[Index].Registers != NULL && (PUCHAR)Register >= Windows[Index].Registers &&
            (PUCHAR)Register < Windows[Index].Registers + Windows[Index].Size)
            return Cell(Windows[Index].Physical + ((PUCHAR)Register - Windows[Index].Registers));
    HOST_CHECK_MSG(FALSE, "access outside every mapping");
    return &Cells[0];
}

static ULONG HostRead(PULONG Register)
{
    HOST_CELL *Read = CellOf(Register);

    HOST_CHECK_MSG(Board->Clock == 0 || Read->Physical >> 16 != Board->HotPlug >> 16 ||
                   (Cell(Board->Clock)->Value & (1UL << Board->ClockBit)), "reads the transmitter without its clock");
    return Read->Value;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    HOST_CELL *Write = CellOf(Register);

    Write->Value = Value;
    Write->Written = TRUE;
}

static PVOID HostMap(ULONG64 Physical, ULONG Size)
{
    ULONG Index;

    for (Index = 0; Index < WindowCount && Windows[Index].Registers != NULL;)
        ++Index;
    HOST_CHECK(Index < RTL_NUMBER_OF(Windows));
    Windows[Index].Physical = Physical;
    Windows[Index].Size = Size;
    Windows[Index].Registers = calloc(1, Size);
    WindowCount = max(WindowCount, Index + 1);
    return Windows[Index].Registers;
}

static VOID HostUnmap(PVOID Address, ULONG Size)
{
    ULONG Index;

    for (Index = 0; Index < WindowCount; ++Index)
    {
        if (Windows[Index].Registers == Address)
        {
            HOST_CHECK(Windows[Index].Size == Size);
            free(Address);
            Windows[Index].Registers = NULL;
            return;
        }
    }
    HOST_CHECK_MSG(FALSE, "unmaps an unknown address");
}

static const FDT_DRIVER_IO HostIo = { .Map = HostMap, .Unmap = HostUnmap };

static NTSTATUS HostOpen(PCSTR Compatible, ULONG64 Address, PFDT_DRIVER_TREE Tree)
{
    const VOID *List;
    ULONG Offset, Length;
    ULONG64 Found, Size;

    RtlZeroMemory(Tree, sizeof(*Tree));
    Tree->Blob = Blob;
    Tree->Io = &HostIo;
    HOST_CHECK(FdtOpen(Blob, BlobSize, &Tree->Fdt));
    for (Offset = FdtRootNode(&Tree->Fdt); Offset != FDT_NO_NODE; Offset = FdtSkipToken(&Tree->Fdt, Offset))
    {
        if (FdtReadToken(&Tree->Fdt, Offset) != FDT_BEGIN_NODE)
            continue;
        List = FdtGetProperty(&Tree->Fdt, Offset, "compatible", &Length);
        if (List == NULL || !FdtStringListContains(List, Length, Compatible))
            continue;
        Tree->Node = Offset;
        if (Address == 0 || (FdtDriverReadReg(Tree, Offset, 0, &Found, &Size) && Found == Address))
            return STATUS_SUCCESS;
    }
    return STATUS_NOT_FOUND;
}

NTSTATUS NTAPI FdtDriverOpenByAddress(PCSTR Compatible, ULONG64 Address, PFDT_DRIVER_TREE Tree)
{
    return HostOpen(Compatible, Address, Tree);
}

NTSTATUS NTAPI FdtDriverOpenByCompatible(PCSTR Compatible, PFDT_DRIVER_TREE Tree)
{
    return HostOpen(Compatible, 0, Tree);
}

VOID NTAPI FdtDriverClose(PFDT_DRIVER_TREE Tree) { }
ULONG64 NTAPI MesonSc2SecureCall(ULONG Function, ULONG Argument0, ULONG Argument1, ULONG Argument2,
                                 ULONG Argument3) { return 0; }

static HOST_CELL *VpuCell(ULONG Register) { return Cell(Board->Vpu + Register * 4); }

/* The vendor boot loader of the Vontar X4 leaves a smaller output area than the mode it drives */
static VOID CheckLoaderSize(PFDT_DRIVER_TREE Tree, PUCHAR Vpu, ULONG Size)
{
    ULONG Width, Height, Index;
    static const ULONG Registers[] = { 0x1d21, 0x1df5, 0x1df6, 0x1da5 };

    VpuCell(0x271b)->Value = 0x8e;
    VpuCell(0x1da5)->Value = (1882 << 16) | 1060;
    VpuCell(0x1ba4)->Value = 192;
    VpuCell(0x1ba3)->Value = 192 + 1919;
    VpuCell(0x1ba6)->Value = 41;
    VpuCell(0x1baf)->Value = 41 + 1079;
    HOST_CHECK(NT_SUCCESS(Msm1HdmiColdStart(Tree, Vpu, Size, &Width, &Height)));
    HOST_CHECK_MSG(Width == 1920 && Height == 1080, "the desktop is %ux%u", (unsigned)Width, (unsigned)Height);
    HOST_CHECK(VpuCell(0x1da5)->Value == ((1920 << 16) | 1080));
    HOST_CHECK(VpuCell(0x1d21)->Value == (1920 | (1080 << 16)));
    HOST_CHECK(VpuCell(0x1df5)->Value == 1919 && VpuCell(0x1df6)->Value == 1079);
    for (Index = 0; Index < RTL_NUMBER_OF(Registers); ++Index)
        VpuCell(Registers[Index])->Written = FALSE;

    VpuCell(0x1ba3)->Value = 192 + 3839;
    VpuCell(0x1da5)->Value = (3840 << 16) | 2160;
    HOST_CHECK(NT_SUCCESS(Msm1HdmiColdStart(Tree, Vpu, Size, &Width, &Height)));
    HOST_CHECK(Width == 3840 && Height == 2160);
}

static VOID Check(const HOST_BOARD *Tested)
{
    FDT_DRIVER_TREE Tree;
    ULONG Saved = 0, Index, Width, Height, Size;
    ULONG64 Address;
    PUCHAR Vpu;
    FILE *Stream;

    Board = Tested;
    WindowCount = CellCount = 0;
    RtlZeroMemory(Cells, sizeof(Cells));
    Stream = fopen(Board->File, "rb");
    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", Board->File);
    BlobSize = (ULONG)fread(Blob, 1, sizeof(Blob), Stream);
    fclose(Stream);

    HOST_CHECK_MSG(NT_SUCCESS(Msm1OpenDisplayNode(&Tree)), "%s: no display node", Board->File);
    HOST_CHECK(Msm1FindSoc(&Tree) != NULL);
    Vpu = FdtDriverMapReg(&Tree, Tree.Node, 0, &Address, &Size);
    HOST_CHECK_MSG(Vpu != NULL && Address == Board->Vpu, "%s: the display is not at 0x%llx", Board->File,
                   (unsigned long long)Address);
    HostUnmap(Vpu, Size);
    HOST_CHECK_MSG(NT_SUCCESS(Msm1HdmiPrepare(&Tree)), "%s: no transmitter", Board->File);

    HOST_CHECK(!Msm1HdmiSinkPresent(&Tree));
    Cell(Board->HotPlug)->Value = 1;
    HOST_CHECK_MSG(Msm1HdmiSinkPresent(&Tree), "%s: misses the hot-plug line", Board->File);

    Cell(Board->Phy)->Value = LIVE;
    Cell(Board->Phy + 4)->Value = 0x0390000e;
    HOST_CHECK(NT_SUCCESS(Msm1HdmiSetSignal(&Tree, &Saved, FALSE)));
    HOST_CHECK_MSG(Cell(Board->Phy)->Value == (Board->Retimes ? 0 : 0x000b4242) && Saved == LIVE, "%s: the signal stays on", Board->File);
    HOST_CHECK(NT_SUCCESS(Msm1HdmiSetSignal(&Tree, &Saved, TRUE)));
    HOST_CHECK_MSG(Cell(Board->Phy)->Value == LIVE && Saved == 0, "%s: the signal stays off", Board->File);
    HOST_CHECK(Cell(Board->Phy + 4)->Value == 0x0390000e);

    HOST_CHECK(Msm1HdmiModeSupported(&Tree, 1920, 1080) == Board->Retimes);
    HOST_CHECK(Msm1HdmiModeSupported(&Tree, 1280, 720) == Board->Retimes);
    if (!Board->Retimes)
    {
        Vpu = FdtDriverMapReg(&Tree, Tree.Node, 0, NULL, &Size);
        HOST_CHECK(Vpu != NULL);
        HOST_CHECK(Msm1HdmiSetMode(&Tree, Vpu, Size, 1280, 720) == STATUS_NOT_SUPPORTED);
        HOST_CHECK(Msm1HdmiColdStart(&Tree, Vpu, Size, &Width, &Height) == STATUS_NOT_SUPPORTED);
        CheckLoaderSize(&Tree, Vpu, Size);
        HostUnmap(Vpu, Size);
    }

    for (Index = 0; Index < CellCount; ++Index)
        HOST_CHECK_MSG(!Cells[Index].Written || Cells[Index].Physical == Board->Phy ||
                       Cells[Index].Physical == Board->Phy + 4 || Cells[Index].Physical == Board->Clock,
                       "%s: writes 0x%llx", Board->File, (unsigned long long)Cells[Index].Physical);
    for (Index = 0; Index < WindowCount; ++Index)
        HOST_CHECK(Windows[Index].Registers == NULL);
}

int main(void)
{
    static const HOST_BOARD Boards[] =
    {
        { VONTAR_X3_DTB, 0xFF900000, 0xFF63C3A0, 0xFF608038, 0, 0, TRUE },
        { VONTAR_X4_DTB, 0xFF000000, 0xFE008200, 0xFE308038, 0xFE00004C, 4, FALSE },
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Boards); ++Index)
        Check(&Boards[Index]);
    return HOST_CHECK_DONE();
}
