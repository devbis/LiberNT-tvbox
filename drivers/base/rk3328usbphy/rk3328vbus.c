/*
 * PROJECT:     LiberNT RK3328 USB host power helper
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Enables the fixed USB VBUS regulators in the H96 rk3318-box DT
 */

#include <ntddk.h>
#include <libernt/drivers/fdtdrv.h>
#include "rk3328vbus.h"

#define RK3328_VBUS_GPIO_CLOCK_ID        200 /* PCLK_GPIO0 */
#define RK3328_VBUS_GPIO_GATE_OFFSET     0x240 /* CLKGATE_CON(16) */
#define RK3328_VBUS_GPIO_GATE_BIT        (1U << 7)
#define RK3328_VBUS_GPIO_DATA_OFFSET     0x00
#define RK3328_VBUS_GPIO_DIRECTION       0x04
#define RK3328_VBUS_GPIO0A_IOMUX         0x00
#define RK3328_VBUS_GPIO0_ADDRESS        0xFF210000ULL

static BOOLEAN
Rk3328VbusNodeCompatible(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_z_ PCSTR Compatible)
{
    ULONG Length;
    const VOID *Value = FdtGetProperty(&Tree->Fdt, Node, "compatible", &Length);

    return Value && FdtStringListContains(Value, Length, Compatible);
}

static BOOLEAN
Rk3328VbusStringEquals(
    _In_reads_bytes_(Length) const UCHAR *Value,
    _In_ ULONG Length,
    _In_z_ PCSTR String)
{
    ULONG StringLength = (ULONG)strlen(String) + 1;

    return Value && Length == StringLength && RtlEqualMemory(Value, String, StringLength);
}

static VOID
Rk3328VbusWriteMasked(
    _In_ PUCHAR Registers,
    _In_ ULONG Offset,
    _In_ USHORT Mask,
    _In_ USHORT Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset), ((ULONG)Mask << 16) | (Value & Mask));
}

static NTSTATUS
Rk3328VbusEnableGpioClock(
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG GpioNode)
{
    const UCHAR *Clocks;
    ULONG Length, Offset = 0;
    PUCHAR Cru = NULL;
    ULONG CruSize = 0;
    BOOLEAN Enabled = FALSE;
    NTSTATUS Status = STATUS_DEVICE_CONFIGURATION_ERROR;

    Clocks = FdtGetProperty(&Tree->Fdt, GpioNode, "clocks", &Length);
    if (!Clocks || Length % sizeof(ULONG) != 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    while (Offset + sizeof(ULONG) <= Length)
    {
        ULONG Phandle = FdtReadBigEndian32(Clocks + Offset);
        ULONG Provider = FdtDriverFindPhandle(Tree, Phandle);
        ULONG CellCount;
        ULONG ClockId;

        if (Provider == FDT_NO_NODE ||
            !FdtReadU32(&Tree->Fdt, Provider, "#clock-cells", &CellCount) ||
            CellCount > 2 || Offset + (CellCount + 1) * sizeof(ULONG) > Length)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        Offset += sizeof(ULONG);
        if (CellCount == 1 &&
            Rk3328VbusNodeCompatible(Tree, Provider, "rockchip,rk3328-cru"))
        {
            ClockId = FdtReadBigEndian32(Clocks + Offset);
            if (ClockId == RK3328_VBUS_GPIO_CLOCK_ID)
            {
                if (!Cru)
                {
                    Cru = FdtDriverMapReg(Tree, Provider, 0, NULL, &CruSize);
                    if (!Cru || CruSize < RK3328_VBUS_GPIO_GATE_OFFSET + sizeof(ULONG))
                    {
                        Status = STATUS_INSUFFICIENT_RESOURCES;
                        goto Done;
                    }
                }

                Rk3328VbusWriteMasked(Cru,
                                      RK3328_VBUS_GPIO_GATE_OFFSET,
                                      RK3328_VBUS_GPIO_GATE_BIT,
                                      0);
                Enabled = TRUE;
            }
        }

        Offset += CellCount * sizeof(ULONG);
    }

    Status = Enabled ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;

Done:
    if (Cru)
        Tree->Io->Unmap(Cru, CruSize);
    return Status;
}

static BOOLEAN
Rk3328VbusPinctrlContainsGpio(
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Regulator,
    _In_ ULONG Pin)
{
    const UCHAR *States;
    ULONG StatesLength, StateOffset;

    States = FdtGetProperty(&Tree->Fdt, Regulator, "pinctrl-0", &StatesLength);
    if (!States || StatesLength % sizeof(ULONG) != 0)
        return FALSE;

    for (StateOffset = 0; StateOffset < StatesLength; StateOffset += sizeof(ULONG))
    {
        ULONG Group = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(States + StateOffset));
        const UCHAR *Pins;
        ULONG PinsLength, PinOffset;

        if (Group == FDT_NO_NODE)
            return FALSE;
        Pins = FdtGetProperty(&Tree->Fdt, Group, "rockchip,pins", &PinsLength);
        if (!Pins || PinsLength % (4 * sizeof(ULONG)) != 0)
            continue;

        for (PinOffset = 0; PinOffset < PinsLength; PinOffset += 4 * sizeof(ULONG))
        {
            ULONG Bank = FdtReadBigEndian32(Pins + PinOffset);
            ULONG GroupPin = FdtReadBigEndian32(Pins + PinOffset + sizeof(ULONG));
            ULONG Function = FdtReadBigEndian32(Pins + PinOffset + 2 * sizeof(ULONG));

            if (Bank == 0 && GroupPin == Pin && Function == 0)
                return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS
Rk3328VbusEnableRail(
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Regulator)
{
    const UCHAR *Gpio;
    ULONG Length, Phandle, Pin, Flags, Provider, Pinctrl, GrfNode, PinControllerPhandle;
    ULONG CellCount, MuxShift, GpioSize = 0, GrfSize = 0;
    ULONG64 GpioAddress, GpioRegionSize;
    ULONG ActiveHighLength = 0;
    BOOLEAN EnableActiveHigh;
    PUCHAR GpioRegisters = NULL, GrfRegisters = NULL;
    NTSTATUS Status;

    Gpio = FdtGetProperty(&Tree->Fdt, Regulator, "gpio", &Length);
    if (!Gpio || Length != 3 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Phandle = FdtReadBigEndian32(Gpio);
    Pin = FdtReadBigEndian32(Gpio + sizeof(ULONG));
    Flags = FdtReadBigEndian32(Gpio + 2 * sizeof(ULONG));
    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE || Pin >= 32 || (Pin != 0 && Pin != 2) || (Flags & ~1UL) ||
        !FdtReadU32(&Tree->Fdt, Provider, "#gpio-cells", &CellCount) || CellCount != 2 ||
        !Rk3328VbusNodeCompatible(Tree, Provider, "rockchip,gpio-bank") ||
        !FdtDriverReadReg(Tree, Provider, 0, &GpioAddress, &GpioRegionSize) ||
        GpioAddress != RK3328_VBUS_GPIO0_ADDRESS ||
        GpioRegionSize < RK3328_VBUS_GPIO_DIRECTION + sizeof(ULONG))
    {
        return STATUS_NOT_SUPPORTED;
    }

    Pinctrl = FdtDriverFindParentNode(Tree, Provider);
    if (Pinctrl == FDT_NO_NODE ||
        !Rk3328VbusNodeCompatible(Tree, Pinctrl, "rockchip,rk3328-pinctrl") ||
        !FdtReadU32(&Tree->Fdt, Pinctrl, "rockchip,grf", &PinControllerPhandle) ||
        !Rk3328VbusPinctrlContainsGpio(Tree, Regulator, Pin))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    GrfNode = FdtDriverFindPhandle(Tree, PinControllerPhandle);
    if (GrfNode == FDT_NO_NODE ||
        !Rk3328VbusNodeCompatible(Tree, GrfNode, "rockchip,rk3328-grf"))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Status = Rk3328VbusEnableGpioClock(Tree, Provider);
    if (!NT_SUCCESS(Status))
        return Status;

    GpioRegisters = FdtDriverMapReg(Tree, Provider, 0, NULL, &GpioSize);
    GrfRegisters = FdtDriverMapReg(Tree, GrfNode, 0, NULL, &GrfSize);
    if (!GpioRegisters || !GrfRegisters || GpioSize < RK3328_VBUS_GPIO_DIRECTION + sizeof(ULONG) ||
        GrfSize < RK3328_VBUS_GPIO0A_IOMUX + sizeof(ULONG))
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }

    EnableActiveHigh = FdtGetProperty(&Tree->Fdt, Regulator, "enable-active-high", &ActiveHighLength) != NULL;
    {
        BOOLEAN OutputHigh = EnableActiveHigh != ((Flags & 1) != 0);
        ULONG Mask = 1U << Pin;
        ULONG Value = READ_REGISTER_ULONG((PULONG)(GpioRegisters + RK3328_VBUS_GPIO_DATA_OFFSET));

        Value = OutputHigh ? (Value | Mask) : (Value & ~Mask);
        WRITE_REGISTER_ULONG((PULONG)(GpioRegisters + RK3328_VBUS_GPIO_DATA_OFFSET), Value);
        Value = READ_REGISTER_ULONG((PULONG)(GpioRegisters + RK3328_VBUS_GPIO_DIRECTION));
        WRITE_REGISTER_ULONG((PULONG)(GpioRegisters + RK3328_VBUS_GPIO_DIRECTION), Value | Mask);
    }

    /* GPIO0A uses two-bit mux fields; the regulator's pinctrl group selected function zero. */
    MuxShift = Pin * 2;
    Rk3328VbusWriteMasked(GrfRegisters,
                          RK3328_VBUS_GPIO0A_IOMUX,
                          (USHORT)(3U << MuxShift),
                          0);
    KeMemoryBarrier();
    Status = STATUS_SUCCESS;

Done:
    if (GrfRegisters)
        Tree->Io->Unmap(GrfRegisters, GrfSize);
    if (GpioRegisters)
        Tree->Io->Unmap(GpioRegisters, GpioSize);
    return Status;
}

NTSTATUS
Rk3328EnableH96UsbVbus(
    _Inout_ PFDT_DRIVER_TREE Tree)
{
    ULONG Offset;

    for (Offset = FdtRootNode(&Tree->Fdt); Offset != FDT_NO_NODE; Offset = FdtSkipToken(&Tree->Fdt, Offset))
    {
        const UCHAR *Name;
        ULONG Length = 0;
        NTSTATUS Status;

        if (FdtReadToken(&Tree->Fdt, Offset) != FDT_BEGIN_NODE ||
            !Rk3328VbusNodeCompatible(Tree, Offset, "regulator-fixed"))
        {
            continue;
        }

        Name = FdtGetProperty(&Tree->Fdt, Offset, "regulator-name", &Length);
        if (!Rk3328VbusStringEquals(Name, Length, "vcc_host_vbus") &&
            !Rk3328VbusStringEquals(Name, Length, "vcc_otg_vbus"))
        {
            continue;
        }

        Status = Rk3328VbusEnableRail(Tree, Offset);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    return STATUS_SUCCESS;
}
