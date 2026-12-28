/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The device tree of the Vontar X4 starts the USB host of the SC2 and touches nothing else
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <stdio.h>
#include <hostrt.h>
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define UNIT_TEST
#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "sdk/lib/drivers/mesonsc2/mesonsc2.c"
#include "sc2usb.c"

#define CLOCKS 0xFE000000ULL
#define RESETS 0xFE002000ULL
#define GLUE   0xFE03A000ULL
#define PHY0   0xFE03C000ULL
#define PHY1   0xFE03E000ULL
#define CORE   0xFDE00000ULL
#define PHY3   0xFE02A000ULL
#define REFPLL 0xFE008140ULL

typedef struct _HOST_BLOCK { ULONG64 Physical; ULONG Size; ULONG Mapped; PULONG Registers; } HOST_BLOCK;
typedef struct _HOST_WRITE { ULONG64 Physical; ULONG Value; } HOST_WRITE;

static HOST_BLOCK Blocks[] =
{
    { CLOCKS, 0x49C }, { RESETS, 0x98 }, { GLUE, 0xA0 }, { PHY0, 0x2000 }, { PHY1, 0x2000 }, { CORE, 0x100000 },
    { PHY3, 0x2000 }, { REFPLL, 0x1C },
};
static HOST_WRITE Writes[256];
static ULONG WriteCount, PowerSets;
static LONG PowerIsOff;
static BOOLEAN PowerObeys, PhysReady, PllLocks, LaneAnswers;
static ULONG LaneAddress, LaneData;
static USHORT Lane[0x1100];
static UCHAR Tree[16384];

static ULONG64 PhysicalOf(PULONG Register)
{
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Blocks); ++Index)
    {
        if (Register >= Blocks[Index].Registers && Register < Blocks[Index].Registers + Blocks[Index].Size / 4)
        {
            HOST_CHECK_MSG(Blocks[Index].Mapped, "access to an unmapped block");
            return Blocks[Index].Physical + (ULONG64)(Register - Blocks[Index].Registers) * 4;
        }
    }
    HOST_CHECK_MSG(FALSE, "access outside every block");
    return 0;
}

static PULONG At(ULONG64 Physical)
{
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Blocks); ++Index)
        if (Physical >= Blocks[Index].Physical && Physical < Blocks[Index].Physical + Blocks[Index].Size)
            return Blocks[Index].Registers + (Physical - Blocks[Index].Physical) / 4;
    HOST_CHECK_MSG(FALSE, "no block at 0x%llx", (unsigned long long)Physical);
    return NULL;
}

static ULONG HostRead(PULONG Register) { PhysicalOf(Register); return *Register; }

static VOID HostLane(ULONG Value)
{
    ULONG Data = (Value >> 2) & 0xFFFF, Reply = 0;

    if (!LaneAnswers)
        return;
    HOST_CHECK_MSG(*At(REFPLL) & (1UL << 31), "the lane is used without its clock");
    if (Value & (1UL << 19))
        LaneAddress = Data;
    if (Value & (1UL << 18))
        LaneData = Data;
    HOST_CHECK(LaneAddress < RTL_NUMBER_OF(Lane));
    if (Value & (1UL << 0))
        Lane[LaneAddress] = (USHORT)LaneData;
    if (Value & (1UL << 1))
        Reply = Lane[LaneAddress];
    *At(PHY3 + 0x14) = Reply | ((Value & ((3UL << 18) | 3UL)) ? 1UL << 16 : 0);
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    ULONG64 Physical = PhysicalOf(Register);

    HOST_CHECK(WriteCount < RTL_NUMBER_OF(Writes));
    Writes[WriteCount].Physical = Physical;
    Writes[WriteCount++].Value = Value;
    if (Physical >= RESETS && Physical < RESETS + 0x40)
    {
        if (Physical == RESETS && PhysReady && (Value & (1UL << 8)))
            *At(GLUE + 0x04) |= 1;
        if (Physical == RESETS && PhysReady && (Value & (1UL << 9)))
            *At(GLUE + 0x24) |= 1;
        return;
    }
    *Register = Value;
    if (Physical == REFPLL && PllLocks && Value == 0x140C04C8)
        *Register |= 1UL << 31;
    if (Physical == PHY3 + 0x10)
        HostLane(Value);
}

#define CORE_RESET (1UL << 11)
#define PHY_RESET  (1UL << 31)

static ULONG Sleeps;

static ULONG PhysInReset(VOID)
{
    return !!(*At(CORE + 0xC200) & PHY_RESET) + !!(*At(CORE + 0xC204) & PHY_RESET) + !!(*At(CORE + 0xC2C0) & PHY_RESET);
}

static VOID NTAPI HostSleep(ULONG Milliseconds)
{
    HOST_CHECK(Milliseconds >= 100);
    HOST_CHECK_MSG(*At(CORE + 0xC110) & CORE_RESET, "the core leaves reset before its PHYs are stable");
    HOST_CHECK_MSG(PhysInReset() == (Sleeps == 0 ? 3u : 0u), "wait %u with %u PHYs in reset", (unsigned)Sleeps,
                   (unsigned)PhysInReset());
    ++Sleeps;
}

static ULONG FindWrite(ULONG64 Physical, ULONG Value)
{
    for (ULONG Index = 0; Index < WriteCount; ++Index)
        if (Writes[Index].Physical == Physical && Writes[Index].Value == Value)
            return Index;
    HOST_CHECK_MSG(FALSE, "0x%x was not written to 0x%llx", (unsigned)Value, (unsigned long long)Physical);
    return 0;
}

static PVOID NTAPI HostMap(ULONG64 Physical, ULONG Size)
{
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Blocks); ++Index)
    {
        if (Blocks[Index].Physical == Physical)
        {
            HOST_CHECK_MSG(Size == Blocks[Index].Size, "0x%llx: size 0x%x", (unsigned long long)Physical, (unsigned)Size);
            ++Blocks[Index].Mapped;
            return Blocks[Index].Registers;
        }
    }
    HOST_CHECK_MSG(FALSE, "maps 0x%llx", (unsigned long long)Physical);
    return NULL;
}

static VOID NTAPI HostUnmap(PVOID Address, ULONG Size)
{
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Blocks); ++Index)
    {
        if (Blocks[Index].Registers == Address)
        {
            HOST_CHECK(Blocks[Index].Mapped != 0 && Blocks[Index].Size == Size);
            --Blocks[Index].Mapped;
            return;
        }
    }
    HOST_CHECK_MSG(FALSE, "unmaps an unknown address");
}

static VOID NTAPI HostStall(ULONG Microseconds) { HOST_CHECK(Microseconds != 0); }
static VOID NTAPI HostSleep(ULONG Milliseconds);
static VOID __cdecl HostPrint(PCSTR Format, ...) { HOST_CHECK(Format != NULL); }
static const FDT_DRIVER_IO HostIo = { .Map = HostMap, .Unmap = HostUnmap, .Stall = HostStall, .Sleep = HostSleep, .Print = HostPrint };

ULONG64 NTAPI MesonSc2SecureCall(ULONG Function, ULONG Argument0, ULONG Argument1, ULONG Argument2,
                                 ULONG Argument3)
{
    HOST_CHECK_MSG(Argument0 == 6, "power domain %u", (unsigned)Argument0);
    if (Function == 0x82000095)
        return (ULONG64)PowerIsOff;
    HOST_CHECK(Function == 0x82000093 && Argument1 == 1);
    ++PowerSets;
    if (PowerObeys)
        PowerIsOff = 0;
    return 0;
}

static VOID Open(PFDT_DRIVER_TREE Device)
{
    static ULONG Size;

    if (Size == 0)
    {
        FILE *File = fopen(VONTAR_X4_DTB, "rb");

        HOST_CHECK_MSG(File != NULL, "cannot open the device tree");
        Size = (ULONG)fread(Tree, 1, sizeof(Tree), File);
        fclose(File);
    }
    Device->Blob = Tree;
    Device->Io = &HostIo;
    HOST_CHECK(FdtOpen(Tree, Size, &Device->Fdt));
    HOST_CHECK(FdtFindNode(&Device->Fdt, "/soc/usb@fe03a000", &Device->Node, NULL));
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Blocks); ++Index)
    {
        free(Blocks[Index].Registers);
        Blocks[Index].Registers = calloc(1, Blocks[Index].Size + 4);
        Blocks[Index].Mapped = 0;
    }
    WriteCount = PowerSets = 0;
    PowerIsOff = 0;
    PowerObeys = PhysReady = PllLocks = LaneAnswers = TRUE;
    LaneAddress = LaneData = 0;
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Lane); ++Index)
        Lane[Index] = 0xFFFF;
}

static VOID CheckUnmapped(VOID)
{
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Blocks); ++Index)
        HOST_CHECK_MSG(Blocks[Index].Mapped == 0, "0x%llx stays mapped", (unsigned long long)Blocks[Index].Physical);
}

static VOID TestStart(VOID)
{
    FDT_DRIVER_TREE Device;
    ULONG Core, Release, Controller, Port;

    Open(&Device);
    *At(CLOCKS + 0x48) = 0x00000020;
    *At(RESETS + 0x40) = 0x80000001;
    *At(GLUE + 0x00) = 0x00000008;
    *At(GLUE + 0x20) = 0x00000008;
    *At(GLUE + 0x84) = 0x00818003;
    *At(PHY3) = 0x1D;
    *At(PHY0 + 0x08) = 0xABCDE1FF;
    *At(PHY0 + 0x10) = 0x04000000;
    HOST_CHECK(Sc2UsbInitializePhys(&Device) == STATUS_SUCCESS);
    CheckUnmapped();

    HOST_CHECK_MSG(PowerSets == 0, "switches on a domain that is on");
    HOST_CHECK(*At(CLOCKS + 0x48) == 0x04000020);
    HOST_CHECK(*At(RESETS + 0x40) == 0x80000301);
    HOST_CHECK(*At(GLUE + 0x00) == 0x00000001);
    HOST_CHECK(*At(GLUE + 0x20) == 0x00000031);
    HOST_CHECK_MSG(*At(GLUE + 0x84) == 0xFF020003, "the USB3 port stays off: 0x%08x", (unsigned)*At(GLUE + 0x84));
    HOST_CHECK(*At(GLUE + 0x88) == 0x81500000 && *At(GLUE + 0x8C) == 0x00002005);
    HOST_CHECK(*At(PHY3) == 0x7C && *At(PHY3 + 0x04) == 0x00890000 && *At(PHY3 + 0x08) == 0x00100000);
    HOST_CHECK(*At(REFPLL + 0x04) == 0x30000000 && *At(REFPLL + 0x08) == 0x1000 && *At(REFPLL + 0x0C) == 0x10058E00);
    HOST_CHECK(*At(REFPLL + 0x10) == 0x008100C0 && *At(REFPLL + 0x14) == 0x68000060);
    HOST_CHECK(FindWrite(PHY3, 0x7C) < FindWrite(REFPLL, 0x200C04C8));
    HOST_CHECK(Lane[0x102D] == 0xFFFF && Lane[0x1010] == 0xF02F && Lane[0x1006] == 0xFBBF);
    HOST_CHECK(Lane[0x1002] == 0xCB7F && Lane[0x30] == 0xFF8F);
    HOST_CHECK(*At(PHY0 + 0x10) == 0x040001FF);
    HOST_CHECK(*At(PHY1 + 0x10) == 0x0800001F);
    for (Port = 0; Port < 2; ++Port)
    {
        ULONG64 Phy = Port ? PHY1 : PHY0;

        HOST_CHECK(FindWrite(Phy + 0x40, 0x39400414) < FindWrite(Phy + 0x40, 0x19400414));
        HOST_CHECK(*At(Phy + 0x40) == 0x19400414);
        HOST_CHECK(*At(Phy + 0x44) == 0x927E0000);
        HOST_CHECK(*At(Phy + 0x48) == 0xAC5F69E5);
        HOST_CHECK(*At(Phy + 0x0C) == 0x3C);
        HOST_CHECK(*At(Phy + 0x34) == 0x70000);
        HOST_CHECK(*At(Phy + 0x50) == 0xFE18);
        HOST_CHECK(*At(Phy + 0x54) == 0x2A);
        HOST_CHECK_MSG(FindWrite(RESETS, 1UL << (8 + Port)) < FindWrite(Phy + 0x40, 0x39400414),
                       "the PLL of port %u starts before its reset", (unsigned)Port);
    }
    Release = FindWrite(RESETS + 0x40, 0x80000301);
    Controller = FindWrite(RESETS, 1UL << 4);
    HOST_CHECK(FindWrite(CLOCKS + 0x48, 0x04000020) < Release);
    HOST_CHECK(Release < Controller && Controller < FindWrite(RESETS, 1UL << 8));

    Core = FdtDriverFindChild(&Device, Device.Node, "snps,dwc3");
    HOST_CHECK(Core != FDT_NO_NODE);
    *At(CORE + 0xC110) = 0x30C01004;
    *At(CORE + 0xC200) = *At(CORE + 0xC204) = 0x40101548;
    *At(CORE + 0xC2C0) = 0x01080002;
    Sleeps = 0;
    HOST_CHECK(Sc2UsbResetCore(&Device, Core) == STATUS_SUCCESS);
    CheckUnmapped();
    HOST_CHECK(Sleeps == 2);
    HOST_CHECK(*At(CORE + 0xC110) == 0x30C01004 && *At(CORE + 0xC2C0) == 0x01080002);
    HOST_CHECK(*At(CORE + 0xC200) == 0x40101548 && *At(CORE + 0xC204) == 0x40101548);

    *At(CORE + 0xC200) = 0x40101548;
    *At(CORE + 0xC204) = 0x40101548;
    *At(CORE + 0xC11C) = 0x00000001;
    *At(CORE + 0xC2C0) = 0x010E0002;
    HOST_CHECK(Sc2UsbConfigureCore(&Device, Core) == STATUS_SUCCESS);
    CheckUnmapped();
    HOST_CHECK(*At(CORE + 0xC200) == 0x00102400);
    HOST_CHECK(*At(CORE + 0xC204) == 0x00102400);
    HOST_CHECK(*At(CORE + 0xC11C) == 0x10000001);
    HOST_CHECK(*At(CORE + 0xC2C0) == 0x01080002);
}

static VOID TestPower(VOID)
{
    FDT_DRIVER_TREE Device;

    Open(&Device);
    PowerIsOff = 1;
    HOST_CHECK(Sc2UsbInitializePhys(&Device) == STATUS_SUCCESS);
    HOST_CHECK(PowerSets == 1);

    Open(&Device);
    PowerIsOff = 1;
    PowerObeys = FALSE;
    HOST_CHECK(Sc2UsbInitializePhys(&Device) == STATUS_DEVICE_POWER_FAILURE);
    HOST_CHECK_MSG(WriteCount == 0, "writes registers of a block without power");
    CheckUnmapped();
}

static VOID TestSilentPhy(VOID)
{
    FDT_DRIVER_TREE Device;

    Open(&Device);
    PhysReady = FALSE;
    HOST_CHECK(Sc2UsbInitializePhys(&Device) == STATUS_SUCCESS);
    CheckUnmapped();
    FindWrite(PHY1 + 0x40, 0x19400414);
}

static VOID TestSilentUsb3(VOID)
{
    FDT_DRIVER_TREE Device;

    for (ULONG Silent = 0; Silent < 2; ++Silent)
    {
        Open(&Device);
        *At(GLUE + 0x84) = 0x00800003;
        PllLocks = Silent != 0;
        LaneAnswers = FALSE;
        HOST_CHECK_MSG(Sc2UsbInitializePhys(&Device) == STATUS_SUCCESS, "USB2 stops without USB3");
        HOST_CHECK_MSG(*At(GLUE + 0x84) & (1UL << 16), "the USB3 port without a PHY stays on");
        CheckUnmapped();
    }
}

static VOID TestSpecifiers(VOID)
{
    FDT_DRIVER_TREE Device;
    ULONG Phy, Uart;

    Open(&Device);
    HOST_CHECK(MesonSc2EnableClock(&Device, Device.Node, 1) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(MesonSc2PulseReset(&Device, Device.Node, 0x7FFFFFFF) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(FdtFindNode(&Device.Fdt, "/soc/phy@fe03c000", &Phy, NULL));
    HOST_CHECK(MesonSc2PowerOn(&Device, Phy, 0) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(FdtFindNode(&Device.Fdt, "/soc/serial@fe07a000", &Uart, NULL));
    HOST_CHECK(MesonSc2EnableClock(&Device, Uart, 0) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(WriteCount == 0);
    CheckUnmapped();
}

static VOID TestStorageStaysOff(VOID)
{
    static const PCSTR Nodes[] = { "/soc/mmc@fe08a000", "/soc/mmc@fe08c000" };
    FDT_DRIVER_TREE Device;
    const CHAR *Status;
    ULONG Node, Length;

    Open(&Device);
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Nodes); ++Index)
    {
        HOST_CHECK(FdtFindNode(&Device.Fdt, Nodes[Index], &Node, NULL));
        Status = FdtGetProperty(&Device.Fdt, Node, "status", &Length);
        HOST_CHECK_MSG(Status && FdtStringListContains(Status, Length, "disabled"), "%s is enabled", Nodes[Index]);
    }
}

int main(void)
{
    TestStart();
    TestPower();
    TestSilentPhy();
    TestSilentUsb3();
    TestSpecifiers();
    TestStorageStaysOff();
    return HOST_CHECK_DONE();
}
