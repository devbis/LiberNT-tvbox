/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The CPU of each Amlogic board changes its clock only with enough voltage and from a running parking clock
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <stdio.h>
#include <stdlib.h>
#include <hostrt.h>

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
static NTSTATUS HostPower(PVOID Request);
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#undef KeStallExecutionProcessor
#undef KeDelayExecutionThread
#undef DbgPrintEx
#undef KeQueryActiveProcessorCountEx
#undef KeGetProcessorNumberFromIndex
#undef KeInitializeTimerEx
#undef KeInitializeDpc
#undef KeSetTimerEx
#undef IoAllocateWorkItem
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define KeStallExecutionProcessor(Time) (Stalled += (Time))
#define KeDelayExecutionThread(Mode, Alertable, Interval) ((VOID)(Interval))
#define DbgPrintEx(...) ((VOID)0)
#define ZwPowerInformation(Level, Request, Size, Output, OutputSize) HostPower(Request)
#define KeQueryActiveProcessorCountEx(Group) 4
#define KeGetProcessorNumberFromIndex(Index, Number) ((VOID)(Number), STATUS_SUCCESS)
#define KeInitializeTimerEx(Timer, Type) ((VOID)0)
#define KeInitializeDpc(Dpc, Routine, Context) ((VOID)0)
#define KeSetTimerEx(Timer, Due, Period, Dpc) ((VOID)(Due))
#define IoAllocateWorkItem(Device) NULL

static ULONG Stalled;

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "sdk/lib/drivers/mesonsc2/mesonsc2.c"
#include "drivers/processor/mesonsm1cpufreq/mesonsm1cpufreq.c"

typedef struct _HOST_BOARD
{
    PCSTR File, SensorPath;
    ULONG64 CpuClock, CoreClocks, SysPll, FixPll, Pwm, Sensor, Trim, SensorClock;
    ULONG MaxUv, MinUv, Bias, Fastest;
    BOOLEAN Secure;
} HOST_BOARD;

typedef struct _HOST_WINDOW { ULONG64 Physical; ULONG Size; PUCHAR Registers; } HOST_WINDOW;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG Value; } HOST_CELL;

static const HOST_BOARD Boards[] =
{
    { VONTAR_X3_DTB, "/soc/bus@ff600000/temperature-sensor@34800", 0xff63c19c, 0xff63c220, 0xff63c2f4, 0xff63c2a0,
      0xff802000, 0xff634800, 0xff800268, 0xff63c190, 1022000, 720000, 0, 2100, FALSE },
    { VONTAR_X4_DTB, "/soc/temperature-sensor@fe020000", 0xfe00e144, 0xfe00e15c, 0xfe008000, 0xfe008040,
      0xfe060000, 0xfe020000, 0xfe010328, 0xfe000158, 1049000, 689000, 1, 2004, TRUE },
};
#define DSU_CLOCK 0xfe00e158

static HOST_WINDOW Windows[64];
static HOST_CELL Cells[64];
static ULONG WindowCount, CellCount, PllRate, Changes;
static BOOLEAN PllLocks;
static const HOST_BOARD *Board;
static UCHAR Blob[131072];
static CPUFREQ_EXTENSION Freq;

static PULONG Cell(ULONG64 Physical)
{
    ULONG Index;

    for (Index = 0; Index < CellCount; ++Index)
        if (Cells[Index].Physical == Physical)
            return &Cells[Index].Value;
    HOST_CHECK(CellCount < RTL_NUMBER_OF(Cells));
    Cells[CellCount].Physical = Physical;
    return &Cells[CellCount++].Value;
}

static ULONG TreeMhz(ULONG Clock)
{
    ULONG Half = (Clock & (1UL << 10)) ? Clock >> 16 : Clock;
    ULONG Pll = *Cell(Board->SysPll);

    if (Clock & (1UL << 11))
    {
        HOST_CHECK_MSG((Pll & 0xb0000000) == 0x90000000, "runs from a PLL that is not locked (0x%08x)", (unsigned)Pll);
        return (24 * (Pll & 0xff) / ((Pll >> 10) & 0x1f)) >> ((Pll >> 16) & 7);
    }
    HOST_CHECK_MSG((Half & 3) != 0 && !(Half & 4), "runs from a clock that no operating point has");
    return (Half & 3) == 1 ? 1000 : (Half & 3) == 3 ? 1200 : 667;
}

static ULONG Voltage(VOID)
{
    ULONG Value = *Cell(Board->Pwm + 4);
    ULONG High = (Value >> 16) + Board->Bias, Low = (Value & 0xffff) + Board->Bias;

    return Board->MaxUv - (ULONG)((ULONG64)(Board->MaxUv - Board->MinUv) * High / (High + Low));
}

static VOID CheckSupply(VOID)
{
    ULONG Mhz = TreeMhz(*Cell(Board->CpuClock)), Needed = 0, Index;

    if (Board->Secure)
    {
        BOOLEAN Own = (*Cell(Board->CoreClocks) >> 27) & 1;
        ULONG Dsu = Own ? TreeMhz(*Cell(DSU_CLOCK)) : Mhz;

        HOST_CHECK_MSG(Dsu <= 1200 || Mhz == 1512, "the cluster logic runs at %u MHz", (unsigned)Dsu);
    }
    if (Mhz == 1512)
        return;
    for (Index = 0; Index < Freq.Soc->OppCount; ++Index)
        if (Freq.Soc->Opps[Index].Mhz == Mhz)
            Needed = Freq.Soc->Opps[Index].Microvolts;
    HOST_CHECK_MSG(Needed != 0, "%u MHz is no operating point", (unsigned)Mhz);
    HOST_CHECK_MSG(Voltage() >= Needed, "%u MHz at %u uV", (unsigned)Mhz, (unsigned)Voltage());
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

static ULONG HostRead(PULONG Register) { return *Cell(PhysicalOf(Register)); }

static VOID HostWrite(PULONG Register, ULONG Value)
{
    ULONG64 Physical = PhysicalOf(Register);

    if (Physical == Board->SysPll)
    {
        HOST_CHECK_MSG(!Board->Secure, "writes the PLL of the secure monitor");
        HOST_CHECK_MSG(!(*Cell(Board->CpuClock) & (1UL << 11)), "changes the PLL the CPU runs from");
        Value &= ~(1UL << 31);
        if ((Value & 0x30000000) == 0x10000000 && PllLocks)
            Value |= 1UL << 31;
    }
    else
    {
        HOST_CHECK_MSG(Physical == Board->Pwm + 4 || Physical == Board->Sensor + 4 || Physical == Board->SensorClock ||
                       (Physical == Board->CpuClock && !Board->Secure), "writes 0x%llx", (unsigned long long)Physical);
    }
    *Cell(Physical) = Value;
    if (Physical == Board->Pwm + 4 || Physical == Board->CpuClock)
        CheckSupply();
    Changes++;
}

ULONG64 NTAPI MesonSc2SecureCall(ULONG Function, ULONG Argument0, ULONG Argument1, ULONG Argument2, ULONG Argument3)
{
    PULONG Target;
    ULONG M, Od;

    HOST_CHECK_MSG(Board->Secure, "calls the secure monitor of another chip");
    if (Function == 0x8200009A)
    {
        HOST_CHECK(Argument0 <= 1 && Argument2 == 0 && Argument3 == 0);
        HOST_CHECK_MSG(!(*Cell(Board->CpuClock) & (1UL << 11)), "changes the PLL the CPU runs from");
        *Cell(Board->SysPll) = 0x20000000;
        if (Argument0 == 0)
        {
            PllRate = Argument1;
            return 0;
        }
        Od = PllRate >= 1500000000 ? 1 : 2;
        M = (ULONG)(((ULONG64)PllRate << Od) / 24000000);
        HOST_CHECK_MSG(M >= 125 && M <= 250, "the PLL cannot make %u Hz", (unsigned)PllRate);
        *Cell(Board->SysPll) = (PllLocks ? 0x90000000 : 0x10000000) | (Od << 16) | (1 << 10) | M;
        return 0;
    }
    HOST_CHECK_MSG(Function == 0x8200009B, "function 0x%08x", (unsigned)Function);
    Target = Cell(Argument0 == 0 || Argument0 == 7 ? Board->CpuClock :
                  Argument0 == 6 || Argument0 == 8 ? Board->CoreClocks : DSU_CLOCK);
    if (Argument0 == 0 || Argument0 == 1 || Argument0 == 6)
        return *Target;
    HOST_CHECK_MSG(Argument0 >= 7 && Argument0 <= 9 && (Argument1 & ~Argument2) == 0, "request %u", (unsigned)Argument0);
    if (Argument0 != 8)
    {
        BOOLEAN ActiveHalf = (*Target & (1UL << 11)) == 0 && ((*Target >> 10) & 1) == (Argument3 >= 16);

        HOST_CHECK_MSG(Argument3 == 10 || Argument3 == 11 || !ActiveHalf, "changes the half in use");
    }
    *Target = (*Target & ~(Argument2 << Argument3)) | (Argument1 << Argument3);
    CheckSupply();
    Changes++;
    return 0;
}

static NTSTATUS HostPower(PVOID Request) { return STATUS_SUCCESS; }

static PVOID HostMap(ULONG64 Physical, ULONG Size)
{
    HOST_CHECK(WindowCount < RTL_NUMBER_OF(Windows));
    Windows[WindowCount].Physical = Physical;
    Windows[WindowCount].Size = Size;
    Windows[WindowCount].Registers = calloc(1, Size);
    return Windows[WindowCount++].Registers;
}

static VOID HostUnmap(PVOID Address, ULONG Size)
{
    ULONG Index;

    for (Index = 0; Index < WindowCount && Windows[Index].Registers != Address; ++Index)
        ;
    HOST_CHECK(Index < WindowCount && Windows[Index].Size == Size);
    free(Address);
    Windows[Index].Registers = NULL;
}

static const FDT_DRIVER_IO HostIo = { .Map = HostMap, .Unmap = HostUnmap };

PCFDT_DRIVER_IO NTAPI FdtDriverGetSystemIo(VOID) { return &HostIo; }

static VOID OpenTree(PFDT_DRIVER_TREE Tree)
{
    FILE *Stream = fopen(Board->File, "rb");
    ULONG Size;

    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", Board->File);
    Size = (ULONG)fread(Blob, 1, sizeof(Blob), Stream);
    fclose(Stream);
    RtlZeroMemory(Tree, sizeof(*Tree));
    Tree->Blob = Blob;
    Tree->Io = &HostIo;
    HOST_CHECK(FdtOpen(Blob, Size, &Tree->Fdt));
}

NTSTATUS NTAPI FdtDriverOpen(PDEVICE_OBJECT Device, PFDT_DRIVER_TREE Tree)
{
    OpenTree(Tree);
    HOST_CHECK_MSG(FdtFindNode(&Tree->Fdt, Board->SensorPath, &Tree->Node, NULL), "no %s", Board->SensorPath);
    return STATUS_SUCCESS;
}

static NTSTATUS FindNode(PCSTR Compatible, const ULONG64 *Address, PFDT_DRIVER_TREE Tree)
{
    ULONG Offset, Length;

    OpenTree(Tree);
    for (Offset = FdtRootNode(&Tree->Fdt); Offset != FDT_NO_NODE; Offset = FdtSkipToken(&Tree->Fdt, Offset))
    {
        ULONG64 Found = 0, Size;
        const VOID *List;

        if (FdtReadToken(&Tree->Fdt, Offset) != FDT_BEGIN_NODE)
            continue;
        List = FdtGetProperty(&Tree->Fdt, Offset, "compatible", &Length);
        if (List == NULL || !FdtStringListContains(List, Length, Compatible))
            continue;
        if (Address != NULL && (!FdtDriverReadReg(Tree, Offset, 0, &Found, &Size) || Found != *Address))
            continue;
        Tree->Node = Offset;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_FOUND;
}

NTSTATUS NTAPI FdtDriverOpenByCompatible(PCSTR Compatible, PFDT_DRIVER_TREE Tree)
{
    return FindNode(Compatible, NULL, Tree);
}

NTSTATUS NTAPI FdtDriverOpenByAddress(PCSTR Compatible, ULONG64 Address, PFDT_DRIVER_TREE Tree)
{
    return FindNode(Compatible, &Address, Tree);
}

VOID NTAPI FdtDriverClose(PFDT_DRIVER_TREE Tree) { }

static VOID SetCode(ULONG Code) { *Cell(Board->Sensor + 0x40) = Code; }

static NTSTATUS Start(ULONG Clock, ULONG Pll, ULONG Uv)
{
    ULONG Total = Board->Secure ? 36 : 30, High = Total * (Board->MaxUv - Uv) / (Board->MaxUv - Board->MinUv);
    static DEVICE_OBJECT Device;

    CellCount = WindowCount = Changes = Stalled = 0;
    RtlZeroMemory(Cells, sizeof(Cells));
    RtlZeroMemory(&Freq, sizeof(Freq));
    CpuFreq = NULL;
    PllLocks = TRUE;
    Freq.Self = Freq.PhysicalDevice = &Device;
    KeInitializeSpinLock(&Freq.Lock);
    *Cell(Board->CpuClock) = Clock;
    *Cell(Board->SysPll) = Pll;
    *Cell(Board->FixPll) = 0x90000000;
    *Cell(Board->FixPll + 4) = 1UL << 24;
    *Cell(Board->Pwm + 4) = ((High - Board->Bias) << 16) | (Total - High - Board->Bias);
    *Cell(Board->Pwm + 8) = (1UL << 1) | (Board->Secure ? 0 : 1UL << 23);
    *Cell(Board->Trim) = 0x84000000;
    SetCode(8000);
    return CpuFreqStart(&Freq);
}

static VOID Ask(ULONG State)
{
    PEP_PPM_PERF_SET_STATE Set = { 0 };

    Set.DesiredPerformanceState = State;
    Set.MaximumPerformanceState = 0;
    Set.MinimumPerformanceState = Freq.Soc->OppCount - 1;
    HOST_CHECK(CpuFreqNotify(NULL, PEP_NOTIFY_PPM_PERF_SET_STATE, &Set));
}

static VOID TestStates(VOID)
{
    ULONG From, To;

    HOST_CHECK_MSG(Start(0x800 | 1, 0x90000000 | (1 << 16) | (1 << 10) | 126, 879000) == (Board->Secure ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR),
                   "1512 MHz is what the loader of the X4 leaves");
    if (!Board->Secure)
        HOST_CHECK(Start(1, 0, 779000) == STATUS_SUCCESS);
    HOST_CHECK(Freq.Millidegrees == 33100);
    if (Board->Secure)
    {
        HOST_CHECK_MSG(*Cell(Board->SensorClock) == 0x12f, "the sensor clock is 500 kHz");
        HOST_CHECK_MSG(*Cell(Board->CoreClocks) >> 27 & 1, "the cluster logic has its own clock");
    }
    for (From = 0; From < Freq.Soc->OppCount; ++From)
    {
        for (To = 0; To < Freq.Soc->OppCount; ++To)
        {
            Ask(From);
            HOST_CHECK(TreeMhz(*Cell(Board->CpuClock)) == Freq.Soc->Opps[From].Mhz);
            Stalled = 0;
            Ask(To);
            HOST_CHECK(TreeMhz(*Cell(Board->CpuClock)) == Freq.Soc->Opps[To].Mhz);
            HOST_CHECK_MSG(Voltage() < Freq.Soc->Opps[To].Microvolts + 12000, "%u MHz stays at %u uV",
                           (unsigned)Freq.Soc->Opps[To].Mhz, (unsigned)Voltage());
            HOST_CHECK_MSG(Stalled < 4000, "takes %u us", (unsigned)Stalled);
        }
    }
    Ask(0);
    HOST_CHECK(TreeMhz(*Cell(Board->CpuClock)) == Board->Fastest);
}

static VOID TestLoaderState(VOID)
{
    static DEVICE_OBJECT Device;

    HOST_CHECK(Start(1, 0, 809000) == STATUS_SUCCESS);
    RtlZeroMemory(&Freq, sizeof(Freq));
    CpuFreq = NULL;
    WindowCount = 0;
    Freq.Self = Freq.PhysicalDevice = &Device;
    *Cell(Board->CpuClock) = 0xa4010800;
    *Cell(DSU_CLOCK) = 0x00000003;
    *Cell(Board->CoreClocks) = 0x08000122;
    *Cell(Board->SysPll) = 0xd001047e;
    *Cell(Board->Pwm + 4) = 0x000a0018;
    *Cell(Board->Pwm + 8) = 0x00000002;
    HOST_CHECK_MSG(CpuFreqStart(&Freq) == STATUS_SUCCESS, "starts from the registers read on the box");
    HOST_CHECK_MSG(*Cell(DSU_CLOCK) == 3 && *Cell(Board->CoreClocks) == 0x08000122, "leaves the cluster clock of the loader");
    Ask(0);
    HOST_CHECK(TreeMhz(*Cell(Board->CpuClock)) == 2004);
}

static VOID TestHeat(VOID)
{
    ULONG Code, Last = Board->Fastest;
    LONG Tenths = 0;

    for (Code = 8000; Code < 12000; Code += 20)
    {
        SetCode(Code);
        ThermalDpc(NULL, &Freq, NULL, NULL);
        Tenths = Freq.Millidegrees / 100;
        Ask(0);
        if (TreeMhz(*Cell(Board->CpuClock)) > Last)
            HOST_CHECK_MSG(FALSE, "faster while it gets hotter");
        Last = TreeMhz(*Cell(Board->CpuClock));
        HOST_CHECK(Tenths >= 850 || Last == Board->Fastest);
        HOST_CHECK(Tenths < 850 || Last <= 1608);
        HOST_CHECK(Tenths < 950 || Last <= 1200);
        HOST_CHECK(Tenths < (Board->Secure ? 1000 : 1050) || Last == 1000);
    }
    HOST_CHECK(Last == 1000 && Tenths > 1050);
    SetCode(8000);
    ThermalDpc(NULL, &Freq, NULL, NULL);
    Ask(0);
    HOST_CHECK(TreeMhz(*Cell(Board->CpuClock)) == Board->Fastest);
    SetCode(0);
    for (Code = 0; Code < 3; ++Code)
        ThermalDpc(NULL, &Freq, NULL, NULL);
    HOST_CHECK_MSG(TreeMhz(*Cell(Board->CpuClock)) == 1000, "a silent sensor slows the CPU down");
}

static VOID TestFaults(VOID)
{
    HOST_CHECK(Start(1, 0, 809000) == STATUS_SUCCESS);
    PllLocks = FALSE;
    Ask(0);
    HOST_CHECK_MSG(TreeMhz(*Cell(Board->CpuClock)) == 1000, "stays on the parking clock without a lock");
    PllLocks = TRUE;
    Ask(0);
    HOST_CHECK_MSG(TreeMhz(*Cell(Board->CpuClock)) == Board->Fastest, "tries again later");

    HOST_CHECK_MSG(Start(0x800 | 1, 0x90000000 | (1 << 16) | (1 << 10) | 150, 799000) != STATUS_SUCCESS, "too little voltage");
    HOST_CHECK_MSG(TreeMhz(*Cell(Board->CpuClock)) == 1800, "the clock stays as it was");
    HOST_CHECK_MSG(Start(4 | (1 << 4) | 1, 0, 809000) != STATUS_SUCCESS, "a divided clock is no operating point");
}

int
main(void)
{
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Boards); ++Index)
    {
        Board = &Boards[Index];
        TestStates();
        if (Board->Secure)
            TestLoaderState();
        TestHeat();
        TestFaults();
    }
    return HOST_CHECK_DONE();
}
