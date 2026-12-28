/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Amlogic Ethernet driver powers, clocks and wires the MAC and PHY of each board
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define NDIS620_MINIPORT
#define NDIS_MINIPORT_DRIVER
#define NDIS_LEGACY_DRIVER 1
#define NDIS_LEGACY_MINIPORT 1
#include <ntddk.h>

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
static PVOID HostMap(ULONG64 Physical, ULONG Size);
static VOID HostUnmap(PVOID Address, ULONG Size);
static VOID HostDelay(PLARGE_INTEGER Interval);
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "sdk/lib/drivers/mesonsc2/mesonsc2.c"
#include "drivers/network/dd/mesong12dwmac/mesong12dwmac.h"
#include <stdio.h>
#include <stdlib.h>
#include <hostrt.h>

#ifndef MAXULONG64
#define MAXULONG64 (~0ULL)
#endif
#define EFUSE_MEMORY 0x05000000ULL

typedef struct _HOST_WINDOW { ULONG64 Physical; ULONG Size; PUCHAR Registers; } HOST_WINDOW;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG Value; } HOST_CELL;
typedef struct _HOST_REGISTER { PCSTR Name; ULONG64 Physical; ULONG Mask, Value; } HOST_REGISTER;
typedef struct _HOST_BOARD
{
    PCSTR File, Path;
    ULONG64 Mac, ResetDirection, ResetOutput;
    ULONG PowerDomain, AssertUs, DeassertUs;
    HOST_REGISTER Expected[11];
} HOST_BOARD;

static HOST_WINDOW Windows[32];
static HOST_CELL Cells[64];
static ULONG WindowCount, CellCount, Fill, Delays, PowerSets, EfuseReads, ResetHeld;
static const HOST_BOARD *Board;
static ULONG Microseconds, ClockAfter;
static UCHAR Blob[131072];
static UCHAR ChipId[16];
static BOOLEAN EfuseBlank;
static const UCHAR EfuseMac[ETH_LENGTH_OF_ADDRESS] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

static PUCHAR SecureMemory;

static PVOID HostMap(ULONG64 Physical, ULONG Size)
{
    HOST_CHECK(WindowCount < RTL_NUMBER_OF(Windows));
    Windows[WindowCount].Physical = Physical;
    Windows[WindowCount].Size = Size;
    Windows[WindowCount].Registers = calloc(1, Size);
    if (Physical == EFUSE_MEMORY)
        SecureMemory = Windows[WindowCount].Registers;
    return Windows[WindowCount++].Registers;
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

ULONG64 NTAPI MesonSc2SecureCall(ULONG Function, ULONG Argument0, ULONG Argument1, ULONG Argument2,
                                 ULONG Argument3)
{
    HOST_CHECK_MSG(Argument0 == Board->PowerDomain, "power domain %u", (unsigned)Argument0);
    if (Function == SC2_SMC_POWER_SET)
        ++PowerSets;
    return Function == SC2_SMC_POWER_IS_OFF && PowerSets == 0;
}

NTSTATUS NTAPI FdtDriverOpen(PDEVICE_OBJECT Device, PFDT_DRIVER_TREE Tree)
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
    HOST_CHECK_MSG(FdtFindNode(&Tree->Fdt, Board->Path, &Tree->Node, NULL), "no %s", Board->Path);
    return STATUS_SUCCESS;
}

VOID NTAPI FdtDriverClose(PFDT_DRIVER_TREE Tree) { }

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

static PULONG CellOf(PULONG Register)
{
    ULONG Index;

    for (Index = 0; Index < WindowCount; ++Index)
        if (Windows[Index].Registers != NULL && (PUCHAR)Register >= Windows[Index].Registers &&
            (PUCHAR)Register < Windows[Index].Registers + Windows[Index].Size)
            return Cell(Windows[Index].Physical + ((PUCHAR)Register - Windows[Index].Registers));
    HOST_CHECK_MSG(FALSE, "access outside every mapping");
    return NULL;
}

static ULONG HostRead(PULONG Register) { return *CellOf(Register); }
static VOID HostWrite(PULONG Register, ULONG Value) { *CellOf(Register) = Value; }

static VOID HostDelay(PLARGE_INTEGER Interval)
{
    Microseconds += (ULONG)(-Interval->QuadPart / 10);
    if (ClockAfter != 0)
        return;
    ULONG Low = !(*Cell(Board->ResetDirection) & (1UL << 15)) && !(*Cell(Board->ResetOutput) & (1UL << 15));

    HOST_CHECK(Interval->QuadPart == -10LL * (Delays == 0 ? Board->AssertUs : Board->DeassertUs));
    if (Delays++ == 0)
        ResetHeld = Low;
    else
        HOST_CHECK_MSG(*Cell(Board->ResetDirection) & (1UL << 15), "%s: the PHY stays in reset", Board->Path);
}

static ULONGLONG HostSmc(ULONGLONG Function, ULONGLONG Offset, ULONGLONG Length)
{
    if (Function == MESON_EFUSE_SHMEM_OUT_SMC)
        return EFUSE_MEMORY;
    if (Function == MESON_CHIP_ID_SMC)
    {
        memcpy(SecureMemory, ChipId, sizeof(ChipId));
        return 0;
    }
    HOST_CHECK(Function == MESON_EFUSE_READ_SMC && Offset == 0);
    ++EfuseReads;
    memset(SecureMemory, 0, (size_t)Length);
    if (!EfuseBlank)
        memcpy(SecureMemory, EfuseMac, sizeof(EfuseMac));
    return Length;
}

#undef MmMapIoSpace
#undef MmUnmapIoSpace
#undef KeStallExecutionProcessor
#undef KeDelayExecutionThread
#undef NdisOpenConfiguration
#undef NdisReadNetworkAddress
#undef NdisCloseConfiguration
#define MmMapIoSpace(Physical, Size, Caching) HostMap((Physical).QuadPart, (ULONG)(Size))
#define MmUnmapIoSpace(Address, Size) HostUnmap(Address, (ULONG)(Size))
#define KeStallExecutionProcessor(Time) ((VOID)(Microseconds += (Time)))
#define KeDelayExecutionThread(Mode, Alertable, Interval) HostDelay(Interval)
#define NdisOpenConfiguration(Status, Handle, Miniport) (*(Status) = NDIS_STATUS_FAILURE)
#define NdisReadNetworkAddress(Status, Address, Length, Handle) ((VOID)(Address), (VOID)(Length))
#define NdisCloseConfiguration(Handle) ((VOID)(Handle))
#define MesonGmacCallSmc(Function, A0, A1, A2, A3, A4) HostSmc(Function, A0, A1)
#define MesonGmacReadRockchipConfiguration(Tree, Adapter) NDIS_STATUS_FAILURE
#define MesonGmacRkPowerOn(Adapter) NDIS_STATUS_FAILURE

static ULONG MesonGmacRead32(PMESONG12_DWMAC_ADAPTER Adapter, ULONG Offset)
{
    return Offset == MESON_DMA_BUS_MODE && Microseconds < ClockAfter ? MESON_DMA_BUS_MODE_SWR : 0;
}

static VOID MesonGmacWrite32(PMESONG12_DWMAC_ADAPTER Adapter, ULONG Offset, ULONG Value) { }
static VOID MesonGmacWriteMacAddress(PMESONG12_DWMAC_ADAPTER Adapter) { }
static VOID MesonGmacApplyPacketFilter(PMESONG12_DWMAC_ADAPTER Adapter) { }
#include "dwmac_board.h"

/* The reset of the DMA ends only when the PHY sends its clock */
static VOID CheckLateClock(VOID)
{
    static MESONG12_DWMAC_ADAPTER Adapter;

    Microseconds = 0;
    ClockAfter = 500000;
    HOST_CHECK_MSG(MesonGmacInitializeHardware(&Adapter) == NDIS_STATUS_SUCCESS, "gives up before the PHY clock runs");
    Microseconds = 0;
    ClockAfter = MAXULONG;
    HOST_CHECK(MesonGmacInitializeHardware(&Adapter) == NDIS_STATUS_ADAPTER_NOT_FOUND);
    HOST_CHECK(Microseconds < 2000000);
    ClockAfter = 0;
}

static VOID Check(const HOST_BOARD *Tested, ULONG Initial)
{
    static MESONG12_DWMAC_ADAPTER Adapter;
    const HOST_REGISTER *Expected;
    ULONG Index, Used = 0, Value;

    Board = Tested;
    Fill = Initial;
    WindowCount = CellCount = Delays = PowerSets = EfuseReads = ResetHeld = 0;
    RtlZeroMemory(&Adapter, sizeof(Adapter));
    Adapter.RegisterPhysical.QuadPart = Board->Mac;
    Adapter.RegisterLength = 0x10000;
    HOST_CHECK_MSG(MesonGmacReadConfiguration(&Adapter) == NDIS_STATUS_SUCCESS, "%s is refused", Board->Path);
    HOST_CHECK(EfuseReads == 1 && memcmp(Adapter.CurrentMacAddress, EfuseMac, sizeof(EfuseMac)) == 0);
    HOST_CHECK(PowerSets == (Board->PowerDomain != 0));
    HOST_CHECK(Adapter.PhyAddress == 0);
    HOST_CHECK(MesonGmacPowerOn(&Adapter) == NDIS_STATUS_SUCCESS);
    MesonGmacResetPhy(&Adapter);
    HOST_CHECK_MSG(Delays == 2 && ResetHeld, "%s: the PHY is not reset", Board->Path);

    for (Expected = Board->Expected; Expected->Name != NULL; ++Expected)
    {
        Value = (Fill & ~Expected->Mask) | Expected->Value;
        HOST_CHECK_MSG(*Cell(Expected->Physical) == Value, "%s: %s at 0x%llx is 0x%08x, not 0x%08x", Board->Path,
                       Expected->Name, (unsigned long long)Expected->Physical, (unsigned)*Cell(Expected->Physical),
                       (unsigned)Value);
        ++Used;
    }
    for (Index = 0; Index < CellCount; ++Index)
    {
        if (Cells[Index].Physical == Board->ResetDirection || Cells[Index].Physical == Board->ResetOutput)
            continue;
        for (Expected = Board->Expected; Expected->Name != NULL && Expected->Physical != Cells[Index].Physical;)
            ++Expected;
        HOST_CHECK_MSG(Expected->Name != NULL, "%s: touches 0x%llx", Board->Path, (unsigned long long)Cells[Index].Physical);
    }
    HOST_CHECK(Used >= 8);
}

static VOID CheckBlankEfuse(const HOST_BOARD *Tested)
{
    static MESONG12_DWMAC_ADAPTER Adapters[3];
    ULONG Index;

    Board = Tested;
    EfuseBlank = TRUE;
    for (Index = 0; Index < RTL_NUMBER_OF(Adapters); ++Index)
    {
        WindowCount = CellCount = PowerSets = 0;
        memset(ChipId, 0x5A, sizeof(ChipId));
        ChipId[15] = (UCHAR)(Index / 2);
        Adapters[Index].RegisterPhysical.QuadPart = Board->Mac;
        Adapters[Index].RegisterLength = 0x10000;
        HOST_CHECK_MSG(MesonGmacReadConfiguration(&Adapters[Index]) == NDIS_STATUS_SUCCESS, "a blank efuse stops the card");
        HOST_CHECK((Adapters[Index].PermanentMacAddress[0] & 3) == 2);
        HOST_CHECK(MesonGmacIsValidMacAddress(Adapters[Index].PermanentMacAddress));
    }
    HOST_CHECK(memcmp(Adapters[0].PermanentMacAddress, Adapters[1].PermanentMacAddress, ETH_LENGTH_OF_ADDRESS) == 0);
    HOST_CHECK(memcmp(Adapters[0].PermanentMacAddress, Adapters[2].PermanentMacAddress, ETH_LENGTH_OF_ADDRESS) != 0);

    WindowCount = CellCount = PowerSets = 0;
    memset(ChipId, 0, sizeof(ChipId));
    RtlZeroMemory(&Adapters[0], sizeof(Adapters[0]));
    Adapters[0].RegisterPhysical.QuadPart = Board->Mac;
    Adapters[0].RegisterLength = 0x10000;
    HOST_CHECK(MesonGmacReadConfiguration(&Adapters[0]) != NDIS_STATUS_SUCCESS);
    EfuseBlank = FALSE;
}

int main(void)
{
    static const HOST_BOARD Boards[] =
    {
        {
            VONTAR_X3_DTB, "/soc/ethernet@ff3f0000", 0xFF3F0000, 0xFF634470, 0xFF634474, 0, 30000, 80000,
            {
                { "power", 0xFF63C100, 0xC, 0 },
                { "clock", 0xFF63C144, 0x8, 0x8 },
                { "PHY clock", 0xFF63C140, 0x10, 0x10 },
                { "pins 0-7", 0xFF6346D8, 0xFFFFFFFF, 0x11111111 },
                { "pins 8-13", 0xFF6346DC, 0xF0FFFFFF, 0x00111111 },
                { "pull", 0xFF634530, 0x3FFF, 0 },
                { "drive", 0xFF634754, 0x0FFFFFFF, 0x0FFFFFFF },
                { "MDIO mux", 0xFF64C088, 0xFFFFFFFF, 0 },
                { "mode", 0xFF634540, 0x17F7, 0x1621 },
                { "receive delay", 0xFF634544, 0x000F0000, 0 },
            }
        },
        {
            VONTAR_X4_DTB, "/soc/ethernet@fdc00000", 0xFDC00000, 0xFE0040C8, 0xFE0040C4, 9, 20000, 50000,
            {
                { "clock", 0xFE000048, 0x8, 0x8 },
                { "PHY clock", 0xFE000044, 0x10, 0x10 },
                { "pins 0-7", 0xFE004018, 0xFFFFFFFF, 0x11111111 },
                { "pins 8-13", 0xFE00401C, 0xF0FFFFFF, 0x00111111 },
                { "pull", 0xFE0040CC, 0x3FFF, 0 },
                { "drive", 0xFE0040DC, 0x0FFFFFFF, 0x0FFFFFFF },
                { "MDIO mux", 0xFE028088, 0xFFFFFFFF, 0 },
                { "mode", 0xFE024000, 0x17F7, 0x1621 },
                { "receive delay", 0xFE024004, 0x000F0000, 0x00080000 },
            }
        },
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Boards); ++Index)
    {
        Check(&Boards[Index], 0);
        Check(&Boards[Index], MAXULONG);
        CheckBlankEfuse(&Boards[Index]);
    }
    CheckLateClock();
    return HOST_CHECK_DONE();
}
