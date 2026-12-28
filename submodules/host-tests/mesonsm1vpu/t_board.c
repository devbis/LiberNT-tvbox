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
#define IDLE 0x000b4242
#define PLL_ENABLE (1UL << 28)
#define PLL_RUN (3UL << 28)
#define PLL_LOCK (3UL << 30)
#define ENCODER_ENABLE 0x1b80
#define ENCODER_ROUTE 0x271b
#define AUDIO_CLOCK_OFF 0x08

typedef struct _HOST_BOARD
{
    PCSTR File;
    ULONG64 Vpu, Phy, HotPlug, Clock;
    ULONG ClockBit;
    BOOLEAN Resets;
    ULONG64 Pll;
} HOST_BOARD;

typedef struct _HOST_WINDOW { ULONG64 Physical; ULONG Size; PUCHAR Registers; } HOST_WINDOW;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG Value; BOOLEAN Written; } HOST_CELL;

static HOST_WINDOW Windows[64];
static HOST_CELL Cells[1024];
static ULONG WindowCount, CellCount;
static const HOST_BOARD *Board;
static UCHAR Blob[131072];
static ULONG BlobSize;
static BOOLEAN PllBroken, Switching;
static ULONG PllStarts, BrokenStarts;

static HOST_CELL *VpuCell(ULONG Register);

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
    if (Board->Pll != 0 && Read->Physical == Board->Pll)
        return Read->Value | (!PllBroken && (Read->Value & PLL_RUN) == PLL_ENABLE ? PLL_LOCK : 0);
    return Read->Value;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    HOST_CELL *Write = CellOf(Register);

    if (Switching && Write->Physical == Board->Phy)
        HOST_CHECK_MSG(Value != 0, "the PHY loses the supply it shares");
    if (Switching && Write->Physical == Board->Pll && (Value & PLL_RUN) == PLL_ENABLE &&
        (Write->Value & PLL_RUN) == PLL_RUN)
    {
        HOST_CHECK_MSG(Cell(Board->Phy)->Value == IDLE, "the TV sees the PLL start");
        HOST_CHECK_MSG(VpuCell(ENCODER_ENABLE)->Value == 0, "the encoder runs without a clock");
        if (++PllStarts == BrokenStarts)
            PllBroken = FALSE;
    }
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

/* Register values of the vendor driver: set_hpll_clk_out_sc2, set_phy_by_mode_sc2 and hdmitx_set_clk_ */
static VOID CheckRunning(ULONG Dividers)
{
    static const ULONG Pll[] = { 0x00018000, 0, 0x0a691c00, 0x33771290, 0x39270008, 0x50540000 };
    ULONG Index;

    HOST_CHECK_MSG((Cell(Board->Pll)->Value & ~PLL_LOCK) == (0x1b00047b | Dividers), "PLL %08x", Cell(Board->Pll)->Value);
    for (Index = 0; Index < RTL_NUMBER_OF(Pll); ++Index)
        HOST_CHECK_MSG(Cell(Board->Pll + 4 + Index * 4)->Value == Pll[Index], "PLL register %u", Index + 1);
    HOST_CHECK(Cell(Board->Phy)->Value == LIVE);
    HOST_CHECK(Cell(Board->Phy + 0x04)->Value == 0x0390000e);
    HOST_CHECK(Cell(Board->Phy + 0x0c)->Value == 0x2ab0ff3b);
    HOST_CHECK(Cell(Board->Phy + 0x14)->Value == 0x00000003);
    HOST_CHECK((Cell(0xFE0000E4)->Value & 0xfffff) == (0x80000 | (2 << 16) | 0x739c));
    HOST_CHECK((Cell(0xFE0000C0)->Value & 0xf0001) == 0x80001);
    HOST_CHECK((Cell(0xFE0000C4)->Value & 0x224) == 0x224);
    HOST_CHECK((Cell(0xFE0000C8)->Value & 0x0f0000ff) == 0);
    HOST_CHECK((Cell(0xFE0000E0)->Value & 0x00ff0fff) == 0x100);
    HOST_CHECK(VpuCell(ENCODER_ENABLE)->Value == 1 && (VpuCell(ENCODER_ROUTE)->Value & 0xff) == 0x8e);
}

static VOID CheckSwitch(PFDT_DRIVER_TREE Tree, PUCHAR Vpu, ULONG Size)
{
    static const ULONG Allowed[] = { 0x00c0, 0x00c4, 0x00c8, 0x00e0, 0x00e4, 0x81c0, 0x81c4, 0x81c8, 0x81cc, 0x81d0,
                                     0x81d4, 0x81d8, 0x8200, 0x8204, 0x820c, 0x8214 };
    const ULONG64 Transmitter = Board->HotPlug & ~0xffffULL;
    static HOST_CELL Before[RTL_NUMBER_OF(Cells)];
    ULONG Index, Entry, Count, Attempt;

    for (Index = 0; Index < CellCount; ++Index)
        Cells[Index].Written = FALSE;
    Cell(Transmitter)->Value = 0x21;
    Cell(Transmitter + 0x8004)->Value = 0x2000;
    Cell(0xFE0000C4)->Value = 0x80000000;
    Switching = TRUE;

    HOST_CHECK(NT_SUCCESS(Msm1HdmiSetMode(Tree, Vpu, Size, 1280, 720)));
    CheckRunning((1 << 16) | (1 << 18) | (1 << 20));
    HOST_CHECK(VpuCell(0x1da5)->Value == ((1280 << 16) | 720));
    HOST_CHECK(VpuCell(0x1b97)->Value == 1649 && VpuCell(0x1bae)->Value == 749);
    HOST_CHECK(Cell(Transmitter + 0x101c)->Value == 4);
    HOST_CHECK_MSG(!(Cell(Transmitter + 0x4001)->Value & AUDIO_CLOCK_OFF), "the sound stops");
    HOST_CHECK_MSG(Cell(Transmitter + 0x8004)->Value == 0x2033, "the other transmitter clocks change");
    HOST_CHECK_MSG(Cell(0xFE0000C4)->Value & 0x80000000, "the other video clocks change");

    Cell(Transmitter + 0x4001)->Value |= AUDIO_CLOCK_OFF;
    HOST_CHECK(NT_SUCCESS(Msm1HdmiSetMode(Tree, Vpu, Size, 1920, 1080)));
    CheckRunning((1 << 18) | (1 << 20));
    HOST_CHECK(VpuCell(0x1da5)->Value == ((1920 << 16) | 1080));
    HOST_CHECK(Cell(Transmitter + 0x101c)->Value == 16);
    HOST_CHECK(Cell(Transmitter + 0x4001)->Value & AUDIO_CLOCK_OFF);

    /* The loader's own PLL setting comes back when the new one does not lock */
    for (Index = 0; Index < 7; ++Index)
        Cell(Board->Pll + Index * 4)->Value = 0x1b0104f7 + (Index ? 0x01000000 * Index : 0);
    for (Attempt = 0; Attempt < 2; ++Attempt)
    {
        RtlCopyMemory(Before, Cells, sizeof(Cells));
        Count = CellCount;
        PllBroken = TRUE;
        PllStarts = 0;
        BrokenStarts = Attempt == 0 ? HDMI_PLL_LOCK_TRIES + 1 : 0;
        HOST_CHECK(!NT_SUCCESS(Msm1HdmiSetMode(Tree, Vpu, Size, 1280, 720)));
        HOST_CHECK(CellCount == Count);
        for (Index = 0; Index < Count; ++Index)
            HOST_CHECK_MSG(Cells[Index].Value == Before[Index].Value, "0x%llx is left at %08x, not %08x",
                           (unsigned long long)Cells[Index].Physical, Cells[Index].Value, Before[Index].Value);
        PllBroken = FALSE;
    }
    Switching = FALSE;

    for (Index = 0; Index < CellCount; ++Index)
    {
        if (!Cells[Index].Written || Cells[Index].Physical >> 18 == Board->Vpu >> 18 ||
            Cells[Index].Physical >> 16 == Transmitter >> 16)
            continue;
        for (Entry = 0; Entry < RTL_NUMBER_OF(Allowed) && Cells[Index].Physical != 0xFE000000 + Allowed[Entry];)
            ++Entry;
        HOST_CHECK_MSG(Entry < RTL_NUMBER_OF(Allowed), "%s: a mode change writes 0x%llx", Board->File,
                       (unsigned long long)Cells[Index].Physical);
    }
    HOST_CHECK(NT_SUCCESS(Msm1HdmiSetMode(Tree, Vpu, Size, 1920, 1080)));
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
    HOST_CHECK_MSG(Cell(Board->Phy)->Value == (Board->Resets ? 0 : IDLE) && Saved == LIVE, "%s: the signal stays on",
                   Board->File);
    HOST_CHECK(NT_SUCCESS(Msm1HdmiSetSignal(&Tree, &Saved, TRUE)));
    HOST_CHECK_MSG(Cell(Board->Phy)->Value == LIVE && Saved == 0, "%s: the signal stays off", Board->File);
    HOST_CHECK(Cell(Board->Phy + 4)->Value == 0x0390000e);

    HOST_CHECK(Msm1HdmiModeSupported(&Tree, 1920, 1080));
    HOST_CHECK(Msm1HdmiModeSupported(&Tree, 1280, 720));
    HOST_CHECK(!Msm1HdmiModeSupported(&Tree, 1024, 768));
    if (!Board->Resets)
    {
        Vpu = FdtDriverMapReg(&Tree, Tree.Node, 0, NULL, &Size);
        HOST_CHECK(Vpu != NULL);
        HOST_CHECK(Msm1HdmiColdStart(&Tree, Vpu, Size, &Width, &Height) == STATUS_NOT_SUPPORTED);
        CheckLoaderSize(&Tree, Vpu, Size);
        HostUnmap(Vpu, Size);
    }

    for (Index = 0; Index < CellCount; ++Index)
        HOST_CHECK_MSG(!Cells[Index].Written || Cells[Index].Physical == Board->Phy ||
                       Cells[Index].Physical == Board->Phy + 4 || Cells[Index].Physical == Board->Clock,
                       "%s: writes 0x%llx", Board->File, (unsigned long long)Cells[Index].Physical);
    if (!Board->Resets)
    {
        Vpu = FdtDriverMapReg(&Tree, Tree.Node, 0, NULL, &Size);
        CheckSwitch(&Tree, Vpu, Size);
        HostUnmap(Vpu, Size);
    }
    for (Index = 0; Index < WindowCount; ++Index)
        HOST_CHECK(Windows[Index].Registers == NULL);
}

int main(void)
{
    static const HOST_BOARD Boards[] =
    {
        { VONTAR_X3_DTB, 0xFF900000, 0xFF63C3A0, 0xFF608038, 0, 0, TRUE, 0 },
        { VONTAR_X4_DTB, 0xFF000000, 0xFE008200, 0xFE308038, 0xFE00004C, 4, FALSE, 0xFE0081C0 },
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Boards); ++Index)
        Check(&Boards[Index]);
    return HOST_CHECK_DONE();
}
