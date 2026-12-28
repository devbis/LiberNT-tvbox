/*
 * PROJECT:     LiberNT Broadcom Bluetooth UART transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Meson UART, clock and GPIO access through the firmware device tree
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "brcmbtuart.h"
#include <libernt/drivers/mesonsc2.h>

#define NDEBUG
#include <debug.h>

#define BRCM_XTAL_HZ 24000000UL
#define BRCM_MESON_GPIO_FUNCTION 0UL

typedef struct _BRCM_GPIO_BANK
{
    ULONG FirstPin;
    ULONG PinCount;
    ULONG DirectionRegister;
    ULONG OutputRegister;
    ULONG PinMuxRegister;
} BRCM_GPIO_BANK;

struct _BRCM_PIN_LAYOUT
{
    PCSTR Compatible;
    ULONG GpioxFirst;
    const BRCM_GPIO_BANK *Banks;
    ULONG BankCount;
};

static const BRCM_GPIO_BANK BrcmG12aGpioBanks[] =
{
    { 0, 16, 12, 13, 6 },
    { 16, 9, 9, 10, 11 },
    { 25, 16, 0, 1, 0 },
    { 41, 8, 3, 4, 9 },
    { 49, 16, 16, 17, 13 },
    { 65, 20, 6, 7, 3 }
};

static const BRCM_GPIO_BANK BrcmSc2GpioBanks[] =
{
    { 50, 20, 0x12, 0x11, 0x03 }
};

static const BRCM_PIN_LAYOUT BrcmPinLayouts[] =
{
    { "amlogic,meson-g12a-periphs-pinctrl", 65, BrcmG12aGpioBanks, RTL_NUMBER_OF(BrcmG12aGpioBanks) },
    { "amlogic,meson-sc2-periphs-pinctrl", 50, BrcmSc2GpioBanks, RTL_NUMBER_OF(BrcmSc2GpioBanks) }
};

static
BOOLEAN
BrcmNodeIsCompatible(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_z_ PCSTR Compatible)
{
    ULONG Length;
    const VOID *List = FdtGetProperty(&Tree->Fdt, Node, "compatible", &Length);

    return List && FdtStringListContains(List, Length, Compatible);
}

static
const BRCM_GPIO_BANK *
BrcmFindGpioBank(
    _In_ const BRCM_PIN_LAYOUT *Pins,
    _In_ ULONG Pin)
{
    ULONG Index;

    for (Index = 0; Index < Pins->BankCount; Index++)
    {
        if (Pin >= Pins->Banks[Index].FirstPin &&
            Pin - Pins->Banks[Index].FirstPin < Pins->Banks[Index].PinCount)
        {
            return &Pins->Banks[Index];
        }
    }
    return NULL;
}

static
NTSTATUS
BrcmMapUartRegisters(
    _Inout_ PBRCMBT_DEVICE Dev,
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG UartNode)
{
    ULONG64 Address, Size;

    if (!BrcmNodeIsCompatible(Tree, UartNode, "amlogic,meson-g12a-uart") ||
        !FdtDriverReadReg(Tree, UartNode, 0, &Address, &Size) ||
        Size < BRCMBT_UART_REGION_SIZE || Size > MAXULONG)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Dev->UartRegisters = (PUCHAR)FdtDriverGetSystemIo()->Map(Address, (ULONG)Size);
    if (Dev->UartRegisters == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Dev->UartRegisterLength = (ULONG)Size;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BrcmEnableUartClock(
    _Inout_ PBRCMBT_DEVICE Dev,
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG UartNode)
{
    ULONG Length, Offset, Phandle, CellCount, ClockId, ClockNode, HhiNode;
    const UCHAR *Clocks;
    ULONG Value;

    Clocks = FdtGetProperty(&Tree->Fdt, UartNode, "clocks", &Length);
    if (Clocks == NULL || Length % sizeof(ULONG) != 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (Offset = 0; Offset + sizeof(ULONG) <= Length;)
    {
        Phandle = FdtReadBigEndian32(Clocks + Offset);
        ClockNode = FdtDriverFindPhandle(Tree, Phandle);
        if (ClockNode == FDT_NO_NODE)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (!FdtReadU32(&Tree->Fdt, ClockNode, "#clock-cells", &CellCount))
            CellCount = 0;
        Offset += sizeof(ULONG);
        if (Offset + CellCount * sizeof(ULONG) > Length)
            return STATUS_DEVICE_CONFIGURATION_ERROR;

        if (BrcmNodeIsCompatible(Tree, ClockNode, "amlogic,sc2-clkc"))
        {
            if (Offset != sizeof(ULONG))
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            return MesonSc2EnableClock(Tree, UartNode, 0);
        }
        if (BrcmNodeIsCompatible(Tree, ClockNode, "amlogic,sm1-clkc"))
        {
            if (CellCount != 1)
                return STATUS_NOT_SUPPORTED;
            ClockId = FdtReadBigEndian32(Clocks + Offset);
            if (ClockId != 0x1c) /* CLKID_UART0 (28) of the G12A/SM1 clock controller: uart_A, which carries the radio. */
                return STATUS_NOT_SUPPORTED;

            HhiNode = FdtDriverFindParentNode(Tree, ClockNode);
            if (HhiNode == FDT_NO_NODE)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            Dev->HhiRegisters = FdtDriverMapReg(Tree, HhiNode, 0, NULL, &Dev->HhiRegisterLength);
            if (Dev->HhiRegisters == NULL ||
                Dev->HhiRegisterLength < BRCM_UART_HHI_GCLK_MPEG0 + sizeof(ULONG))
            {
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            Value = READ_REGISTER_ULONG((PULONG)((PUCHAR)Dev->HhiRegisters + BRCM_UART_HHI_GCLK_MPEG0));
            WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Dev->HhiRegisters + BRCM_UART_HHI_GCLK_MPEG0),
                                 Value | BRCM_UART_HHI_UART0_GATE);
            KeMemoryBarrier();
            return STATUS_SUCCESS;
        }
        Offset += CellCount * sizeof(ULONG);
    }
    return STATUS_NOT_FOUND;
}

static
NTSTATUS
BrcmMapShutdownGpio(
    _Inout_ PBRCMBT_DEVICE Dev,
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG BluetoothNode)
{
    ULONG Length, Phandle, Pin, Flags, CellCount, Provider, Pinctrl;
    ULONG GpioIndex, MuxIndex, Index;
    const UCHAR *Gpios;

    Gpios = FdtGetProperty(&Tree->Fdt, BluetoothNode, "shutdown-gpios", &Length);
    if (Gpios == NULL || Length != 3 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Phandle = FdtReadBigEndian32(Gpios);
    Pin = FdtReadBigEndian32(Gpios + sizeof(ULONG));
    Flags = FdtReadBigEndian32(Gpios + 2 * sizeof(ULONG));
    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE || !FdtReadU32(&Tree->Fdt, Provider, "#gpio-cells", &CellCount) ||
        CellCount != 2 || (Flags & ~1UL) != 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Pinctrl = FdtDriverFindParentNode(Tree, Provider);
    if (Pinctrl == FDT_NO_NODE)
        return STATUS_NOT_SUPPORTED;
    for (Index = 0; Index < RTL_NUMBER_OF(BrcmPinLayouts); Index++)
    {
        if (BrcmNodeIsCompatible(Tree, Pinctrl, BrcmPinLayouts[Index].Compatible))
            Dev->Pins = &BrcmPinLayouts[Index];
    }
    if (Dev->Pins == NULL)
        return STATUS_NOT_SUPPORTED;
    if (BrcmFindGpioBank(Dev->Pins, Pin) == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    GpioIndex = FdtDriverFindRegIndex(Tree, Provider, "gpio");
    MuxIndex = FdtDriverFindRegIndex(Tree, Provider, "mux");
    if (GpioIndex == MAXULONG || MuxIndex == MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Dev->GpioRegisters = FdtDriverMapReg(Tree, Provider, GpioIndex, NULL, &Dev->GpioRegisterLength);
    Dev->MuxRegisters = FdtDriverMapReg(Tree, Provider, MuxIndex, NULL, &Dev->MuxRegisterLength);
    if (Dev->GpioRegisters == NULL || Dev->MuxRegisters == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Dev->ShutdownPin = Pin;
    Dev->ShutdownActiveLow = (Flags & 1) != 0;
    Dev->HasShutdown = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS
BrcmBtPrepareHardware(
    _In_ WDFDEVICE Device)
{
    PBRCMBT_DEVICE Dev = BrcmBtGetDevice(Device);
    FDT_DRIVER_TREE Tree;
    ULONG UartNode;
    NTSTATUS Status;

    Status = FdtDriverOpen(WdfDeviceWdmGetPhysicalDevice(Device), &Tree);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!BrcmNodeIsCompatible(&Tree, Tree.Node, "brcm,bcm43438-bt"))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Exit;
    }
    Dev->HasBluetoothNode = TRUE;
    UartNode = FdtDriverFindParentNode(&Tree, Tree.Node);
    if (UartNode == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }

    Status = BrcmMapUartRegisters(Dev, &Tree, UartNode);
    if (NT_SUCCESS(Status))
        Status = BrcmEnableUartClock(Dev, &Tree, UartNode);
    if (NT_SUCCESS(Status))
        Status = BrcmMapShutdownGpio(Dev, &Tree, Tree.Node);

Exit:
    FdtDriverClose(&Tree);
    return Status;
}

VOID
BrcmBtReleaseHardware(
    _In_ PBRCMBT_DEVICE Dev)
{
    PCFDT_DRIVER_IO Io = FdtDriverGetSystemIo();

    if (Dev->GpioRegisters)
        Io->Unmap(Dev->GpioRegisters, Dev->GpioRegisterLength);
    if (Dev->MuxRegisters)
        Io->Unmap(Dev->MuxRegisters, Dev->MuxRegisterLength);
    if (Dev->HhiRegisters)
        Io->Unmap(Dev->HhiRegisters, Dev->HhiRegisterLength);
    if (Dev->UartRegisters)
        Io->Unmap(Dev->UartRegisters, Dev->UartRegisterLength);
    Dev->GpioRegisters = NULL;
    Dev->MuxRegisters = NULL;
    Dev->HhiRegisters = NULL;
    Dev->UartRegisters = NULL;
}

static
NTSTATUS
BrcmWriteRegisterField(
    _In_ PVOID Registers,
    _In_ ULONG RegisterLength,
    _In_ ULONG Offset,
    _In_ ULONG Mask,
    _In_ ULONG Value)
{
    ULONG Current;

    if (Registers == NULL || Offset > RegisterLength || RegisterLength - Offset < sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Current = READ_REGISTER_ULONG((PULONG)((PUCHAR)Registers + Offset));
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Registers + Offset), (Current & ~Mask) | (Value & Mask));
    return STATUS_SUCCESS;
}

/*
 * Route the UART to the module: TX/RX/CTS/RTS are GPIOX_12..15, all function 1. The device tree asks for this through
 * pinctrl-0, and nothing applies it for us, so a UART left unmuxed by the earlier boot stage would stay deaf.
 */
NTSTATUS
BrcmBtMuxUartPins(
    _In_ PBRCMBT_DEVICE Dev)
{
    const BRCM_GPIO_BANK *Bank;
    ULONG Pin, RelativePin, MuxRegister, MuxShift;
    NTSTATUS Status = STATUS_SUCCESS;

    ASSERT(Dev->Pins != NULL);
    Bank = BrcmFindGpioBank(Dev->Pins, Dev->Pins->GpioxFirst);
    if (Bank == NULL)
        return STATUS_NOT_SUPPORTED;
    for (Pin = 12; Pin <= 15 && NT_SUCCESS(Status); Pin++)
    {
        RelativePin = Pin;
        MuxRegister = (Bank->PinMuxRegister + RelativePin / 8) * sizeof(ULONG);
        MuxShift = (RelativePin % 8) * 4;
        Status = BrcmWriteRegisterField(Dev->MuxRegisters, Dev->MuxRegisterLength, MuxRegister,
                                        0xFUL << MuxShift, 1UL << MuxShift);
    }
    return Status;
}

NTSTATUS
BrcmBtSetShutdown(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BOOLEAN Powered)
{
    const BRCM_GPIO_BANK *Bank;
    ULONG RelativePin, MuxRegister, MuxShift, GpioBit, PhysicalHigh;
    NTSTATUS Status;

    if (!Dev->HasShutdown)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Bank = BrcmFindGpioBank(Dev->Pins, Dev->ShutdownPin);
    if (Bank == NULL)
        return STATUS_NOT_SUPPORTED;
    RelativePin = Dev->ShutdownPin - Bank->FirstPin;
    MuxRegister = (Bank->PinMuxRegister + RelativePin / 8) * sizeof(ULONG);
    MuxShift = (RelativePin % 8) * 4;
    GpioBit = 1UL << (RelativePin % 32);
    PhysicalHigh = (Powered != Dev->ShutdownActiveLow) ? GpioBit : 0;

    Status = BrcmWriteRegisterField(Dev->MuxRegisters, Dev->MuxRegisterLength,
                                    MuxRegister, 0xFUL << MuxShift,
                                    BRCM_MESON_GPIO_FUNCTION << MuxShift);
    if (NT_SUCCESS(Status))
    {
        Status = BrcmWriteRegisterField(Dev->GpioRegisters, Dev->GpioRegisterLength,
                                        (Bank->OutputRegister + RelativePin / 32) * sizeof(ULONG),
                                        GpioBit, PhysicalHigh);
    }
    if (NT_SUCCESS(Status))
    {
        Status = BrcmWriteRegisterField(Dev->GpioRegisters, Dev->GpioRegisterLength,
                                        (Bank->DirectionRegister + RelativePin / 32) * sizeof(ULONG),
                                        GpioBit, 0);
    }
    return Status;
}

static
NTSTATUS
BrcmSetBaudRate(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ ULONG BaudRate)
{
    ULONG Divisor, Value;

    if (BaudRate == 0 || BRCM_XTAL_HZ / 2 < BaudRate)
        return STATUS_INVALID_PARAMETER;
    Divisor = ((BRCM_XTAL_HZ / 2) + BaudRate / 2) / BaudRate;
    if (Divisor == 0 || Divisor - 1 > 0x7fffff)
        return STATUS_INVALID_PARAMETER;

    Value = (Divisor - 1) | BRCM_UART_BAUD_USE | BRCM_UART_BAUD_XTAL | BRCM_UART_BAUD_XTAL_DIV2;
    WRITE_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_REG5), Value);
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

NTSTATUS
BrcmBtConfigureUart(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ ULONG BaudRate)
{
    ULONG Control;
    NTSTATUS Status;

    if (Dev->UartRegisters == NULL || Dev->UartRegisterLength < BRCMBT_UART_REGION_SIZE)
        return STATUS_DEVICE_NOT_READY;

    Control = READ_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_CONTROL));
    Control &= ~(BRCM_UART_TX_EN | BRCM_UART_RX_EN | BRCM_UART_TX_INT_EN | BRCM_UART_RX_INT_EN |
                 BRCM_UART_TWO_WIRE_EN |
                 (0x03UL << 16) | (1UL << 18) | (1UL << 19) | (0x03UL << 20));
    Control |= BRCM_UART_TX_RST | BRCM_UART_RX_RST | BRCM_UART_CLEAR_ERR;
    WRITE_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_CONTROL), Control);
    Control &= ~(BRCM_UART_TX_RST | BRCM_UART_RX_RST | BRCM_UART_CLEAR_ERR);
    WRITE_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_CONTROL), Control);
    WRITE_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_MISC), 1);

    Status = BrcmSetBaudRate(Dev, BaudRate);
    if (!NT_SUCCESS(Status))
        return Status;
    Control |= BRCM_UART_TX_EN | BRCM_UART_RX_EN;
    WRITE_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_CONTROL), Control);
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

NTSTATUS
BrcmBtUartWrite(
    _In_ PBRCMBT_DEVICE Dev,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    ULONG Index;
    ULONGLONG Start;
    LARGE_INTEGER Interval;

    if (Dev->UartRegisters == NULL || Data == NULL || Length == 0)
        return STATUS_INVALID_PARAMETER;
    Interval.QuadPart = -100;
    for (Index = 0; Index < Length; Index++)
    {
        Start = KeQueryInterruptTime();
        while (READ_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_STATUS)) & BRCM_UART_TX_FULL)
        {
            if (Dev->StopThread || (KeQueryInterruptTime() - Start) > 5 * 10000ULL)
                return Dev->StopThread ? STATUS_CANCELLED : STATUS_IO_TIMEOUT;
            KeStallExecutionProcessor(10);
        }
        WRITE_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_WFIFO), Data[Index]);
    }
    Start = KeQueryInterruptTime();
    for (;;)
    {
        ULONG State = READ_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_STATUS));

        if ((State & BRCM_UART_TX_EMPTY) && !(State & BRCM_UART_XMIT_BUSY))
            return STATUS_SUCCESS;
        if (Dev->StopThread || (KeQueryInterruptTime() - Start) > 250 * 10000ULL)
            return Dev->StopThread ? STATUS_CANCELLED : STATUS_IO_TIMEOUT;
        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
    }
}

NTSTATUS
BrcmBtUartReadByte(
    _In_ PBRCMBT_DEVICE Dev,
    _Out_ PUCHAR Byte,
    _In_ ULONG TimeoutMs)
{
    for (;;)
    {
        KIRQL OldIrql;
        NTSTATUS Status;

        KeAcquireSpinLock(&Dev->RxLock, &OldIrql);
        if (Dev->RxCount != 0)
        {
            *Byte = Dev->RxRing[Dev->RxHead];
            Dev->RxHead = (Dev->RxHead + 1) % RTL_NUMBER_OF(Dev->RxRing);
            Dev->RxCount--;
            if (Dev->RxCount == 0)
                KeClearEvent(&Dev->RxEvent);
            KeReleaseSpinLock(&Dev->RxLock, OldIrql);
            return STATUS_SUCCESS;
        }
        KeReleaseSpinLock(&Dev->RxLock, OldIrql);

        if (Dev->StopThread)
            return STATUS_CANCELLED;
        if (TimeoutMs == MAXULONG)
            Status = KeWaitForSingleObject(&Dev->RxEvent, Executive, KernelMode, FALSE, NULL);
        else
        {
            LARGE_INTEGER Timeout;

            Timeout.QuadPart = -(LONGLONG)TimeoutMs * 10000LL;
            Status = KeWaitForSingleObject(&Dev->RxEvent, Executive, KernelMode, FALSE, &Timeout);
        }
        if (Status == STATUS_TIMEOUT)
            return STATUS_IO_TIMEOUT;
        if (!NT_SUCCESS(Status))
            return Status;
    }
}

VOID
NTAPI
BrcmBtRxTimer(
    _In_ WDFTIMER Timer)
{
    WDFDEVICE Device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PBRCMBT_DEVICE Dev = BrcmBtGetDevice(Device);

    if (Dev->UartRegisters == NULL || Dev->StopThread)
        return;

    while (!(READ_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_STATUS)) & BRCM_UART_RX_EMPTY))
    {
        UCHAR Byte = (UCHAR)READ_REGISTER_ULONG((PULONG)(Dev->UartRegisters + BRCM_UART_RFIFO));
        KeAcquireSpinLockAtDpcLevel(&Dev->RxLock);
        if (Dev->RxCount < RTL_NUMBER_OF(Dev->RxRing))
        {
            ULONG Tail = (Dev->RxHead + Dev->RxCount) % RTL_NUMBER_OF(Dev->RxRing);

            Dev->RxRing[Tail] = Byte;
            Dev->RxCount++;
            KeSetEvent(&Dev->RxEvent, IO_NO_INCREMENT, FALSE);
        }
        else
        {
            Dev->RxDropped++;
        }
        KeReleaseSpinLockFromDpcLevel(&Dev->RxLock);
    }
}
