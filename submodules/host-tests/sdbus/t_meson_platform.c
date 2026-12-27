/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Meson SDIO host powers the radio of each board through the clocks and pins of its own SoC
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bus/sd/sdbus.h"

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
static PVOID HostMap(PHYSICAL_ADDRESS Physical, SIZE_T Size);
static VOID HostUnmap(PVOID Address, SIZE_T Size);
static VOID HostDelay(PLARGE_INTEGER Interval);
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define MmMapIoSpace(Physical, Size, Caching) HostMap(Physical, Size)
#define MmUnmapIoSpace(Address, Size) HostUnmap(Address, Size)
#define KeDelayExecutionThread(Mode, Alertable, Interval) (HostDelay(Interval), STATUS_SUCCESS)

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "drivers/bus/sd/meson.c"
#include <stdio.h>
#include <hostrt.h>

typedef struct _HOST_WINDOW { ULONG64 Physical; SIZE_T Size; PULONG Registers; } HOST_WINDOW;
typedef struct _HOST_REGISTER { ULONG64 Physical; ULONG FromOnes, FromZeros; } HOST_REGISTER;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG After; } HOST_CELL;
typedef struct _HOST_BOARD
{
    PCSTR File, Host;
    ULONG64 CardInput;
    ULONG CardPin;
    ULONG64 ResetOutput;
    ULONG ResetMask;
    const HOST_REGISTER *Expected;
    ULONG ExpectedCount;
} HOST_BOARD;

static HOST_WINDOW Windows[16];
static HOST_CELL Memory[64];
static ULONG WindowCount, MemoryCount, Delays, Fill;
static const HOST_BOARD *Board;
static UCHAR Tree[131072];

static HOST_CELL *At(ULONG64 Physical)
{
    ULONG Index;

    for (Index = 0; Index < MemoryCount; ++Index)
        if (Memory[Index].Physical == Physical)
            return &Memory[Index];
    HOST_CHECK(MemoryCount < RTL_NUMBER_OF(Memory));
    Memory[MemoryCount].Physical = Physical;
    Memory[MemoryCount].After = Fill;
    return &Memory[MemoryCount++];
}

static ULONG64 PhysicalOf(PULONG Register)
{
    for (ULONG Index = 0; Index < WindowCount; ++Index)
        if (Windows[Index].Registers != NULL && Register >= Windows[Index].Registers &&
            Register < Windows[Index].Registers + Windows[Index].Size / 4)
            return Windows[Index].Physical + (ULONG64)(Register - Windows[Index].Registers) * 4;
    HOST_CHECK_MSG(FALSE, "access outside every mapping");
    return 0;
}

static ULONG64 Controller;

static VOID CheckControllerClock(ULONG64 Physical)
{
    if (Controller == 0 || Physical <= Controller || Physical >= Controller + 0x1000)
        return;
    HOST_CHECK_MSG((At(Controller)->After & MESON_CLOCK_DIV_MASK) != 0,
                   "register 0x%llx is used before the controller clock runs", (unsigned long long)Physical);
}

static ULONG HostRead(PULONG Register)
{
    CheckControllerClock(PhysicalOf(Register));
    return At(PhysicalOf(Register))->After;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    CheckControllerClock(PhysicalOf(Register));
    At(PhysicalOf(Register))->After = Value;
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
    for (ULONG Index = 0; Index < WindowCount; ++Index)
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

static VOID HostDelay(PLARGE_INTEGER Interval)
{
    ULONG Reset = At(Board->ResetOutput)->After & Board->ResetMask;

    HOST_CHECK(Interval->QuadPart <= -10 * 10000);
    HOST_CHECK_MSG(Delays == 0 ? Reset == 0 : Reset != 0, "wait %u with the radio %s", (unsigned)Delays, Reset ? "on" : "off");
    ++Delays;
}

static VOID Open(PCSTR File, PCSTR Path, PFDT_DRIVER_TREE Device)
{
    FILE *Stream = fopen(File, "rb");
    ULONG Size;

    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", File);
    Size = (ULONG)fread(Tree, 1, sizeof(Tree), Stream);
    fclose(Stream);
    RtlZeroMemory(Device, sizeof(*Device));
    Device->Blob = Tree;
    HOST_CHECK(FdtOpen(Tree, Size, &Device->Fdt));
    HOST_CHECK_MSG(FdtFindNode(&Device->Fdt, Path, &Device->Node, NULL), "no %s", Path);
    WindowCount = MemoryCount = Delays = 0;
}

static NTSTATUS Map(PFDT_DRIVER_TREE Device, PSDBUS_MESON_EXTENSION Extension)
{
    ULONG Length;
    const UCHAR *Clocks = FdtGetProperty(&Device->Fdt, Device->Node, "clocks", &Length);
    NTSTATUS Status;

    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->ClockHz = MESON_XTAL_CLOCK_HZ;
    HOST_CHECK(Clocks != NULL);
    Status = MesonMapClockProvider(Device, FdtReadBigEndian32(Clocks), Extension);
    if (NT_SUCCESS(Status))
        Status = MesonMapPowerSequence(Device, Extension);
    return Status;
}

static VOID Release(PSDBUS_MESON_EXTENSION Extension)
{
    if (Extension->ClockRegisters != NULL)
        MmUnmapIoSpace(Extension->ClockRegisters, Extension->ClockRegisterLength);
    MesonUnmapGpioRegisters(Extension);
    for (ULONG Index = 0; Index < WindowCount; ++Index)
        HOST_CHECK_MSG(Windows[Index].Registers == NULL, "0x%llx stays mapped", (unsigned long long)Windows[Index].Physical);
}

static VOID TestRadio(const HOST_BOARD *Which, ULONG Before)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;
    ULONG Index, Expected;

    Board = Which;
    Fill = Before;
    Open(Which->File, Which->Host, &Device);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MemoryCount == 0);
    HOST_CHECK(Extension.WifiPowerSequencePresent && Extension.WifiClockPresent && Extension.WifiResetActiveLow);
    HOST_CHECK(Extension.ClockHz == MESON_XTAL_CLOCK_HZ);
    HOST_CHECK(MesonEnablePlatformControls(&Fdo, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonEnableWifiPowerSequence(&Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonCompleteWifiPowerSequence(&Extension) == STATUS_SUCCESS);
    HOST_CHECK(Delays == 2);

    for (Index = 0; Index < MemoryCount; ++Index)
    {
        for (Expected = 0; Expected < Which->ExpectedCount; ++Expected)
            if (Which->Expected[Expected].Physical == Memory[Index].Physical)
                break;
        if (Expected == Which->ExpectedCount)
            HOST_CHECK_MSG(FALSE, "touches 0x%llx: 0x%x", (unsigned long long)Memory[Index].Physical, (unsigned)Memory[Index].After);
        else
            HOST_CHECK_MSG(Memory[Index].After == (Before ? Which->Expected[Expected].FromOnes : Which->Expected[Expected].FromZeros), "0x%llx is 0x%x",
                           (unsigned long long)Memory[Index].Physical, (unsigned)Memory[Index].After);
    }
    HOST_CHECK_MSG(MemoryCount == Which->ExpectedCount, "%u registers", (unsigned)MemoryCount);

    Extension.CardDetectPresent = TRUE;
    Extension.CardDetectPin = Which->CardPin;
    Fdo.HardwareExtension = &Extension;
    At(Which->CardInput)->After = 1UL << 6;
    HOST_CHECK(MesonMmcCardPresent(&Fdo));
    At(Which->CardInput)->After = 0xFFFFFFBF;
    HOST_CHECK(!MesonMmcCardPresent(&Fdo));
    Release(&Extension);
}

static VOID TestControllerClockComesFirst(const HOST_BOARD *Which, ULONG64 Base)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;
    PHYSICAL_ADDRESS Physical;

    Board = Which;
    Fill = 0;
    Open(Which->File, Which->Host, &Device);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    RtlZeroMemory(&Fdo, sizeof(Fdo));
    Physical.QuadPart = Base;
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterLength = 0x800;
    Fdo.RegisterBase = HostMap(Physical, Fdo.RegisterLength);
    Extension.BounceBuffer = &Extension;
    Controller = Base;
    HOST_CHECK(MesonMmcInitializeController(&Fdo) == STATUS_SUCCESS);
    HOST_CHECK(Delays == 2);
    HOST_CHECK(Fdo.CurrentClockKhz != 0 && Fdo.CurrentClockKhz <= SD_INIT_CLOCK_KHZ);
    Controller = 0;
    HostUnmap(Fdo.RegisterBase, Fdo.RegisterLength);
    Release(&Extension);
}

static VOID UseClocks(PFDT_DRIVER_TREE Device, UCHAR HighCore, UCHAR LowCore, UCHAR Input)
{
    ULONG Length;
    PUCHAR Clocks = (PUCHAR)FdtGetProperty(&Device->Fdt, Device->Node, "clocks", &Length);

    HOST_CHECK(Clocks != NULL && Length == 16);
    Clocks[6] = HighCore;
    Clocks[7] = LowCore;
    Clocks[15] = Input;
}

static VOID TestCardSlotClocks(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;

    Fill = 0;
    Open(VONTAR_X4_DTB, "/soc/mmc@fe088000", &Device);
    UseClocks(&Device, 1, 0x12, 0xDF);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonEnablePlatformControls(&Fdo, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(At(0xFE000044)->After == 1UL << 25);
    HOST_CHECK(At(0xFE00016C)->After == 1UL << 23);
    HOST_CHECK(MemoryCount == 2);
    Release(&Extension);
}

static VOID TestEmmcIsRefused(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    FDT_DRIVER_TREE Device;

    Open(VONTAR_X4_DTB, "/soc/mmc@fe08c000", &Device);
    HOST_CHECK(!NT_SUCCESS(Map(&Device, &Extension)));
    HOST_CHECK(MemoryCount == 0);
    Release(&Extension);

    Open(VONTAR_X4_DTB, "/soc/mmc@fe088000", &Device);
    UseClocks(&Device, 1, 0x13, 0xD9);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_NOT_SUPPORTED);
    HOST_CHECK_MSG(MemoryCount == 0, "touches the registers of a host it refuses");
    Release(&Extension);
}

static const HOST_REGISTER VontarX3[] =
{
    { 0xFF63C140, 0xFFFFFFFF, 0x00000010 }, { 0xFF63C264, 0xFFFFF180, 0x00000080 },
    { 0xFF6346CC, 0xF0111111, 0x00111111 }, { 0xFF6346D4, 0xFFFFFFF1, 0x00000001 },
    { 0xFF63445C, 0xFFFFFFFF, 0x00000040 }, { 0xFF634458, 0xFFFFFFBF, 0x00000000 },
    { 0xFF6344F0, 0xFFFFFFFF, 0x0000003F }, { 0xFF634528, 0xFFFEFFFF, 0x0000003F },
    { 0xFF634748, 0xFFFFFFFF, 0x00000FFF },
    { 0xFFD19008, 0xFFFF80CF, 0x00008001 }, { 0xFFD19000, 0x016E016E, 0x016E016E },
};
static const HOST_REGISTER VontarX4[] =
{
    { 0xFE000044, 0xFFFFFFFF, 0x01000000 }, { 0xFE00016C, 0xFFFFF180, 0x00000080 }, { 0xFE000188, 0xFFFFF900, 0x00000100 },
    { 0xFE00400C, 0xF0111111, 0x00111111 }, { 0xFE004014, 0xFFFFFFF1, 0x00000001 },
    { 0xFE004104, 0xFFFFFFFF, 0x00000040 }, { 0xFE004108, 0xFFFFFFBF, 0x00000000 },
    { 0xFE00410C, 0xFFFEFFC0, 0x00000000 }, { 0xFE00411C, 0xFFFFFFFF, 0x00000FFF },
    { 0xFE05C008, 0xFFFF80CF, 0x00008001 }, { 0xFE05C000, 0x016E016E, 0x016E016E },
};
static const HOST_BOARD X3 = { VONTAR_X3_DTB, "/soc/mmc@ffe03000", 0xFF634454, 47, 0xFF63445C, 1UL << 6, VontarX3, RTL_NUMBER_OF(VontarX3) };
static const HOST_BOARD X4 = { VONTAR_X4_DTB, "/soc/mmc@fe088000", 0xFE004200, 24, 0xFE004104, 1UL << 6, VontarX4, RTL_NUMBER_OF(VontarX4) };

int main(void)
{
    TestRadio(&X3, 0xFFFFFFFF);
    TestRadio(&X3, 0);
    TestRadio(&X4, 0xFFFFFFFF);
    TestRadio(&X4, 0);
    TestControllerClockComesFirst(&X3, 0xFFE03000);
    TestControllerClockComesFirst(&X4, 0xFE088000);
    TestCardSlotClocks();
    TestEmmcIsRefused();
    return HOST_CHECK_DONE();
}
