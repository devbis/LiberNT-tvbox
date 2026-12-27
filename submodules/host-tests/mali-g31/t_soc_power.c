/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Mali-G31 driver powers and clocks the GPU of each SoC before it touches the GPU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
static PVOID HostMap(PHYSICAL_ADDRESS Physical, SIZE_T Size);
static VOID HostUnmap(PVOID Address, SIZE_T Size);
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define MmMapIoSpace(Physical, Size, Caching) HostMap(Physical, Size)
#define MmUnmapIoSpace(Address, Size) HostUnmap(Address, Size)
#define KeDelayExecutionThread(Mode, Alertable, Interval) STATUS_SUCCESS
#define KeStallExecutionProcessor(Microseconds) ((VOID)0)

#include "mali_hw.c"
#include <stdio.h>
#include <stdlib.h>
#include <hostrt.h>

typedef struct _HOST_WINDOW { ULONG64 Physical; SIZE_T Size; PUCHAR Registers; } HOST_WINDOW;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG Value; } HOST_CELL;

static HOST_WINDOW Windows[8];
static HOST_CELL Cells[128];
static ULONG WindowCount, CellCount, Fill, ResetPulses;
static ULONG64 Gpu, Clock, ResetLevel;
static ULONG ResetBit;
static PCSTR File;
static NTSTATUS OpenStatus;
static UCHAR Blob[131072];
static LONG Opened;

NTSTATUS NTAPI FdtDriverOpenByCompatible(PCSTR Compatible, PFDT_DRIVER_TREE Tree)
{
    FILE *Stream = fopen(File, "rb");
    const VOID *List;
    ULONG Length;

    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", File);
    Length = (ULONG)fread(Blob, 1, sizeof(Blob), Stream);
    fclose(Stream);
    if (!NT_SUCCESS(OpenStatus))
        return OpenStatus;
    HOST_CHECK(FdtOpen(Blob, Length, &Tree->Fdt));
    List = FdtGetProperty(&Tree->Fdt, FdtRootNode(&Tree->Fdt), "compatible", &Length);
    if (List == NULL || !FdtStringListContains(List, Length, Compatible))
        return STATUS_NOT_FOUND;
    ++Opened;
    return STATUS_SUCCESS;
}

VOID NTAPI FdtDriverClose(PFDT_DRIVER_TREE Tree) { --Opened; }

static PULONG Cell(ULONG64 Physical)
{
    ULONG Index;

    for (Index = 0; Index < CellCount; ++Index)
        if (Cells[Index].Physical == Physical)
            return &Cells[Index].Value;
    HOST_CHECK(CellCount < RTL_NUMBER_OF(Cells));
    Cells[CellCount].Physical = Physical;
    Cells[CellCount].Value = Fill;
    return &Cells[CellCount++].Value;
}

static ULONG64 PhysicalOf(PULONG Register)
{
    ULONG Index;

    for (Index = 0; Index < WindowCount; ++Index)
        if (Windows[Index].Registers != NULL && (PUCHAR)Register >= Windows[Index].Registers &&
            (PUCHAR)Register < Windows[Index].Registers + Windows[Index].Size)
            return Windows[Index].Physical + ((PUCHAR)Register - Windows[Index].Registers);
    HOST_CHECK_MSG(FALSE, "access outside every mapping");
    return 0;
}

static ULONG GpuClockHz(VOID)
{
    static const ULONG Divisor10[8] = { 0, 0, 0, 25, 30, 40, 50, 70 };
    ULONG Value = *Cell(Clock), Branch = (Value >> 31) ? Value >> 16 : Value;
    ULONG Parent = (Branch >> 9) & 7;

    if (!(Branch & 0x100) || Divisor10[Parent] == 0)
        return 0;
    return (ULONG)(20000000000ULL / Divisor10[Parent] / ((Branch & 0x7F) + 1));
}

static ULONG GpuRead(ULONG Offset)
{
    switch (Offset)
    {
        case MALI_GPU_ID: return 0x70930000;
        case MALI_GPU_INT_RAWSTAT: return 0xFFFFFFFF;
        case MALI_GPU_MMU_FEATURES: return 0x2821;
        case MALI_GPU_AS_PRESENT: return 0xFF;
        case MALI_GPU_JS_PRESENT: return 7;
        case MALI_GPU_SHADER_PRESENT_LO: case MALI_GPU_TILER_PRESENT_LO: case MALI_GPU_L2_PRESENT_LO: return 1;
        case MALI_SHADER_READY_LO: case MALI_TILER_READY_LO: case MALI_L2_READY_LO: return 1;
        default: return 0;
    }
}

static BOOLEAN IsGpu(ULONG64 Physical)
{
    if (Physical < Gpu || Physical >= Gpu + 0x4000)
        return FALSE;
    HOST_CHECK_MSG(GpuClockHz() != 0, "GPU register 0x%llx without a clock", (unsigned long long)Physical);
    HOST_CHECK_MSG((*Cell(ResetLevel) & ResetBit) == ResetBit, "GPU register 0x%llx in reset", (unsigned long long)Physical);
    return TRUE;
}

static ULONG HostRead(PULONG Register)
{
    ULONG64 Physical = PhysicalOf(Register);

    return IsGpu(Physical) ? GpuRead((ULONG)(Physical - Gpu)) : *Cell(Physical);
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    ULONG64 Physical = PhysicalOf(Register);

    if (IsGpu(Physical))
        return;
    if (Physical == ResetLevel && (*Cell(Physical) & ResetBit) != ResetBit && (Value & ResetBit) == ResetBit)
        ++ResetPulses;
    *Cell(Physical) = Value;
}

static PVOID HostMap(PHYSICAL_ADDRESS Physical, SIZE_T Size)
{
    HOST_CHECK(WindowCount < RTL_NUMBER_OF(Windows));
    Windows[WindowCount].Physical = Physical.QuadPart;
    Windows[WindowCount].Size = Size;
    Windows[WindowCount].Registers = calloc(1, Size);
    return Windows[WindowCount++].Registers;
}

static VOID HostUnmap(PVOID Address, SIZE_T Size)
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

static BOOLEAN Touched(ULONG64 Physical)
{
    ULONG Index;

    for (Index = 0; Index < CellCount; ++Index)
        if (Cells[Index].Physical == Physical)
            return TRUE;
    return FALSE;
}

static VOID Prepare(PCSTR Tree, ULONG Before)
{
    File = Tree;
    Fill = Before;
    OpenStatus = STATUS_SUCCESS;
    WindowCount = CellCount = ResetPulses = 0;
}

static VOID TestStart(PCSTR Tree, ULONG Before, const ULONG64 *Allowed, ULONG AllowedCount)
{
    static const ULONG Rates[MALI_HW_LEVEL_COUNT] = { 125000000, 250000000, 285714285, 400000000, 500000000, 666666666, 800000000 };
    static MALI_HW Hw;
    ULONG Index, Other, Level;

    Prepare(Tree, Before);
    HOST_CHECK(MaliHwStart(&Hw) == STATUS_SUCCESS);
    HOST_CHECK(Opened == 0);
    HOST_CHECK_MSG(ResetPulses == 1, "%u resets", (unsigned)ResetPulses);
    HOST_CHECK_MSG(GpuClockHz() == 285714285, "starts at %u Hz", (unsigned)GpuClockHz());
    for (Level = 0; Level < MALI_HW_LEVEL_COUNT; ++Level)
    {
        MaliHwSetLevel(&Hw, Level);
        HOST_CHECK_MSG(GpuClockHz() == Rates[Level], "level %u runs at %u Hz", (unsigned)Level, (unsigned)GpuClockHz());
    }
    for (Index = 0; Index < CellCount; ++Index)
    {
        for (Other = 0; Other < AllowedCount && Allowed[Other] != Cells[Index].Physical; ++Other);
        HOST_CHECK_MSG(Other < AllowedCount, "touches 0x%llx", (unsigned long long)Cells[Index].Physical);
    }
    for (Other = 0; Other < AllowedCount; ++Other)
        HOST_CHECK_MSG(Touched(Allowed[Other]), "leaves 0x%llx alone", (unsigned long long)Allowed[Other]);
    MaliHwStop(&Hw);
    for (Index = 0; Index < WindowCount; ++Index)
        HOST_CHECK(Windows[Index].Registers == NULL);
}

static VOID TestUnreadableTree(VOID)
{
    static MALI_HW Hw;

    Prepare(VONTAR_X4_DTB, 0);
    OpenStatus = STATUS_INSUFFICIENT_RESOURCES;
    HOST_CHECK(!NT_SUCCESS(MaliHwStart(&Hw)));
    HOST_CHECK(WindowCount == 0 && CellCount == 0);
}

int main(void)
{
    static const ULONG64 Sm1[] = { 0xFF63C1B0, 0xFF63C2A4, 0xFF63C100, 0xFF8000E8, 0xFF8000EC, 0xFFD01080, 0xFFD01088 };
    static const ULONG64 Sc2[] = { 0xFE000044, 0xFE00015C, 0xFE002044, 0xFE002084, 0xFE008044 };

    Gpu = 0xFFE40000; Clock = 0xFF63C1B0; ResetLevel = 0xFFD01080; ResetBit = 1UL << 20;
    TestStart(VONTAR_X3_DTB, 0, Sm1, RTL_NUMBER_OF(Sm1));
    TestStart(VONTAR_X3_DTB, 0x7FFFFFFF, Sm1, RTL_NUMBER_OF(Sm1));

    Gpu = 0xFE400000; Clock = 0xFE00015C; ResetLevel = 0xFE002044; ResetBit = 1UL << 2;
    TestStart(VONTAR_X4_DTB, 0, Sc2, RTL_NUMBER_OF(Sc2));
    HOST_CHECK(*Cell(0xFE000044) == 1UL << 6);
    HOST_CHECK(*Cell(0xFE002044) == 6);
    TestStart(VONTAR_X4_DTB, 0x7FFFFFFF, Sc2, RTL_NUMBER_OF(Sc2));
    HOST_CHECK(*Cell(0xFE000044) == 0x7FFFFFFF);
    HOST_CHECK(*Cell(0xFE002044) == 0x7FFFFFFF);
    HOST_CHECK(*Cell(0xFE002084) == (0x7FFFFFFF & ~(1UL << 2)));
    TestUnreadableTree();
    return HOST_CHECK_DONE();
}
