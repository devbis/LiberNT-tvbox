/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Broadcom Bluetooth driver uses the serial port, pins and clock gate of each board
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "sdk/lib/drivers/mesonsc2/mesonsc2.c"
#include "drivers/bluetooth/brcmbtuart/hardware.c"
#include <stdio.h>
#include <stdlib.h>
#include <hostrt.h>
#include <hostwdf.h>

typedef struct _HOST_WINDOW { ULONG64 Physical; ULONG Size; PUCHAR Registers; } HOST_WINDOW;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG Value; } HOST_CELL;
typedef struct _HOST_BOARD
{
    PCSTR File, Path;
    ULONG64 Uart, Gate, UartMux, PowerMux, PowerOutput, PowerDirection;
    ULONG GateBit;
} HOST_BOARD;

static HOST_WINDOW Windows[16];
static HOST_CELL Cells[32];
static ULONG WindowCount, CellCount, Fill;
static const HOST_BOARD *Board;
static UCHAR Blob[131072];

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

PCFDT_DRIVER_IO NTAPI FdtDriverGetSystemIo(VOID) { return &HostIo; }

ULONG64 NTAPI MesonSc2SecureCall(ULONG Function, ULONG Argument0, ULONG Argument1, ULONG Argument2,
                                 ULONG Argument3) { return 0; }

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

static PVOID NTAPI GetTypedContext(PWDF_DRIVER_GLOBALS Globals, WDFOBJECT Handle, PCWDF_OBJECT_CONTEXT_TYPE_INFO Type)
{
    return Handle;
}

static PDEVICE_OBJECT NTAPI GetPhysicalDevice(PWDF_DRIVER_GLOBALS Globals, WDFDEVICE Device) { return NULL; }

static VOID CheckCell(PCSTR Name, ULONG64 Physical, ULONG Mask, ULONG Value)
{
    ULONG Expected = (Fill & ~Mask) | Value;

    HOST_CHECK_MSG(*Cell(Physical) == Expected, "%s: %s at 0x%llx is 0x%08x, not 0x%08x", Board->Path, Name,
                   (unsigned long long)Physical, (unsigned)*Cell(Physical), (unsigned)Expected);
}

static VOID Check(const HOST_BOARD *Tested, ULONG Initial)
{
    static BRCMBT_DEVICE Dev;
    ULONG Used, Index;

    Board = Tested;
    Fill = Initial;
    WindowCount = CellCount = 0;
    RtlZeroMemory(&Dev, sizeof(Dev));
    HOST_CHECK(BrcmBtPrepareHardware((WDFDEVICE)&Dev) == STATUS_SUCCESS);
    CheckCell("clock gate", Board->Gate, 1UL << Board->GateBit, 1UL << Board->GateBit);
    HOST_CHECK(BrcmBtMuxUartPins(&Dev) == STATUS_SUCCESS);
    CheckCell("serial pins", Board->UartMux, 0xFFFF0000, 0x11110000);
    HOST_CHECK(BrcmBtSetShutdown(&Dev, FALSE) == STATUS_SUCCESS);
    CheckCell("power pin mux", Board->PowerMux, 0xF0, 0);
    CheckCell("power off", Board->PowerOutput, 1UL << 17, 0);
    CheckCell("power pin direction", Board->PowerDirection, 1UL << 17, 0);
    HOST_CHECK(BrcmBtSetShutdown(&Dev, TRUE) == STATUS_SUCCESS);
    CheckCell("power on", Board->PowerOutput, 1UL << 17, 1UL << 17);
    Used = CellCount;
    HOST_CHECK_MSG(Used == 5, "%s: %u registers used, not 5", Board->Path, (unsigned)Used);

    HOST_CHECK(BrcmBtConfigureUart(&Dev, BRCMBT_OPER_BAUD) == STATUS_SUCCESS);
    CheckCell("2 Mbaud from 12 MHz", Board->Uart + BRCM_UART_REG5, MAXULONG,
              5 | BRCM_UART_BAUD_USE | BRCM_UART_BAUD_XTAL | BRCM_UART_BAUD_XTAL_DIV2);
    for (Index = Used; Index < CellCount; ++Index)
        HOST_CHECK_MSG(Cells[Index].Physical >= Board->Uart && Cells[Index].Physical < Board->Uart + 0x18,
                       "0x%llx is not the serial port", (unsigned long long)Cells[Index].Physical);

    BrcmBtReleaseHardware(&Dev);
    for (Index = 0; Index < WindowCount; ++Index)
        HOST_CHECK_MSG(Windows[Index].Registers == NULL, "0x%llx stays mapped", (unsigned long long)Windows[Index].Physical);
}

int main(void)
{
    static const HOST_BOARD Boards[] =
    {
        { VONTAR_X3_DTB, "/soc/bus@ffd00000/serial@24000/bluetooth", 0xFFD24000, 0xFF63C140, 0xFF6346D0, 0xFF6346D4,
          0xFF63445C, 0xFF634458, 13 },
        { VONTAR_X4_DTB, "/soc/serial@fe080000/bluetooth", 0xFE080000, 0xFE000048, 0xFE004010, 0xFE004014,
          0xFE004104, 0xFE004108, 9 },
    };
    ULONG Index;

    HostWdfSet(WdfObjectGetTypedContextWorker, GetTypedContext);
    HostWdfSet(WdfDeviceWdmGetPhysicalDevice, GetPhysicalDevice);
    for (Index = 0; Index < RTL_NUMBER_OF(Boards); ++Index)
    {
        Check(&Boards[Index], 0);
        Check(&Boards[Index], MAXULONG);
    }
    return HOST_CHECK_DONE();
}
