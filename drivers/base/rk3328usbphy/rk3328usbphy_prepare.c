/*
 * PROJECT:     LiberNT RK3328/RK3318 USB host preparation
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Enables the RK3328 host clock, reset, VBUS, and USB2 PHY
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include <libernt/drivers/fdtdrv.h>
#include "rk3328usbphy_prepare.h"
#include "rk3328vbus.h"

#define NDEBUG
#include <debug.h>

#define RK3328_CRU_GATE_OFFSET        0x24C
#define RK3328_CRU_HOST_GATE          (1U << 6)
#define RK3328_CRU_HOST_ARB_GATE      (1U << 7)
#define RK3328_CRU_RESET_OFFSET       0x300
#define RK3328_USB2HOST_EHCIPHY_RESET 118
#define RK3328_HCLK_HOST0             334
#define RK3328_HCLK_HOST0_ARB         335
#define RK3328_USB2PHY_CLKOUT         0x108
#define RK3328_USB2PHY_HOST_SUS       0x104

static VOID
Rk3328UsbPhyWriteMasked(_In_ PUCHAR Registers,
                        _In_ ULONG Offset,
                        _In_ USHORT Mask,
                        _In_ USHORT Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset), ((ULONG)Mask << 16) | (Value & Mask));
}

static BOOLEAN
Rk3328UsbPhyCompatible(_In_ PFDT_DRIVER_TREE Tree,
                       _In_ ULONG Node,
                       _In_z_ PCSTR Compatible)
{
    const VOID *List;
    ULONG Length;

    List = FdtGetProperty(&Tree->Fdt, Node, "compatible", &Length);
    return FdtStringListContains(List, Length, Compatible);
}

static NTSTATUS
Rk3328UsbPhyEnableHostClock(_In_ PFDT_DRIVER_TREE Tree,
                            _In_ ULONG Controller,
                            _Out_ PBOOLEAN FoundHostClock)
{
    const UCHAR *Clocks;
    ULONG Length, Offset = 0;
    PUCHAR Cru = NULL;
    ULONG CruSize = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    *FoundHostClock = FALSE;
    Clocks = FdtGetProperty(&Tree->Fdt, Controller, "clocks", &Length);
    while (Clocks && Offset + sizeof(ULONG) <= Length)
    {
        ULONG Phandle = FdtReadBigEndian32(Clocks + Offset);
        ULONG Provider = FdtDriverFindPhandle(Tree, Phandle);
        ULONG CellCount = 0;
        ULONG ClockId = MAXULONG;

        Offset += sizeof(ULONG);
        if (Provider == FDT_NO_NODE)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }
        if (!FdtReadU32(&Tree->Fdt, Provider, "#clock-cells", &CellCount) ||
            CellCount > 2 || Offset + CellCount * sizeof(ULONG) > Length)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }
        if (CellCount == 1)
        {
            ClockId = FdtReadBigEndian32(Clocks + Offset);
            if (Rk3328UsbPhyCompatible(Tree, Provider, "rockchip,rk3328-cru"))
            {
                if (ClockId == RK3328_HCLK_HOST0 || ClockId == RK3328_HCLK_HOST0_ARB)
                {
                    if (!Cru)
                    {
                        Cru = FdtDriverMapReg(Tree, Provider, 0, NULL, &CruSize);
                        if (!Cru)
                        {
                            Status = STATUS_INSUFFICIENT_RESOURCES;
                            goto Done;
                        }
                    }
                    Rk3328UsbPhyWriteMasked(Cru,
                                            RK3328_CRU_GATE_OFFSET,
                                            (USHORT)(ClockId == RK3328_HCLK_HOST0 ? RK3328_CRU_HOST_GATE :
                                                                                   RK3328_CRU_HOST_ARB_GATE),
                                            0);
                    *FoundHostClock = TRUE;
                }
            }
        }
        Offset += CellCount * sizeof(ULONG);
    }

    if (!*FoundHostClock)
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;

Done:
    if (Cru)
        Tree->Io->Unmap(Cru, CruSize);
    return Status;
}

static NTSTATUS
Rk3328UsbPhyDeassertHostReset(_In_ PFDT_DRIVER_TREE Tree,
                              _In_ ULONG Controller)
{
    const UCHAR *Resets;
    ULONG Length, Offset = 0;
    PUCHAR Cru = NULL;
    ULONG CruSize = 0;
    BOOLEAN FoundReset = FALSE;
    NTSTATUS Status = STATUS_DEVICE_CONFIGURATION_ERROR;

    Resets = FdtGetProperty(&Tree->Fdt, Controller, "resets", &Length);
    if (!Resets || Length % sizeof(ULONG) != 0)
        return STATUS_NOT_SUPPORTED;

    while (Offset + sizeof(ULONG) <= Length)
    {
        ULONG Phandle = FdtReadBigEndian32(Resets + Offset);
        ULONG Provider = FdtDriverFindPhandle(Tree, Phandle);
        ULONG CellCount = 0;
        ULONG ResetId;

        Offset += sizeof(ULONG);
        if (Provider == FDT_NO_NODE ||
            !FdtReadU32(&Tree->Fdt, Provider, "#reset-cells", &CellCount) ||
            CellCount > 2 || Offset + CellCount * sizeof(ULONG) > Length)
        {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }

        if (CellCount == 1 &&
            Rk3328UsbPhyCompatible(Tree, Provider, "rockchip,rk3328-cru"))
        {
            ResetId = FdtReadBigEndian32(Resets + Offset);
            if (ResetId == RK3328_USB2HOST_EHCIPHY_RESET)
            {
                ULONG RegisterOffset = RK3328_CRU_RESET_OFFSET +
                    (ResetId / 16) * sizeof(ULONG);
                USHORT Mask = (USHORT)(1U << (ResetId % 16));

                if (!Cru)
                {
                    Cru = FdtDriverMapReg(Tree, Provider, 0, NULL, &CruSize);
                    if (!Cru || CruSize < RegisterOffset + sizeof(ULONG))
                    {
                        Status = STATUS_INSUFFICIENT_RESOURCES;
                        goto Done;
                    }
                }

                /* Rockchip CRU reset bits are active-high, hiword-masked. */
                Rk3328UsbPhyWriteMasked(Cru, RegisterOffset, Mask, 0);
                FoundReset = TRUE;
            }
        }

        Offset += CellCount * sizeof(ULONG);
    }

    Status = FoundReset ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;

Done:
    if (Cru)
        Tree->Io->Unmap(Cru, CruSize);
    if (NT_SUCCESS(Status))
        DPRINT1("RK3328USBPHY: deasserted USB2 host reset %u\n",
                RK3328_USB2HOST_EHCIPHY_RESET);
    else
        DPRINT1("RK3328USBPHY: failed to deassert USB2 host reset (%lx)\n", Status);
    return Status;
}

NTSTATUS
Rk3328UsbPhyPrepare(_In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    FDT_DRIVER_TREE Tree;
    const UCHAR *Phys;
    ULONG Length, HostPort, Phy, Grf, Size;
    PUCHAR Registers = NULL;
    BOOLEAN FoundHostClock;
    NTSTATUS Status;

    Status = FdtDriverOpen(PhysicalDeviceObject, &Tree);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RK3328USBPHY: device tree is unavailable (%lx)\n", Status);
        return STATUS_SUCCESS;
    }

    Phys = FdtGetProperty(&Tree.Fdt, Tree.Node, "phys", &Length);
    if (!Phys || Length < sizeof(ULONG))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }
    HostPort = FdtDriverFindPhandle(&Tree, FdtReadBigEndian32(Phys));
    if (HostPort == FDT_NO_NODE ||
        (Phy = FdtDriverFindParentNode(&Tree, HostPort)) == FDT_NO_NODE ||
        !Rk3328UsbPhyCompatible(&Tree, Phy, "rockchip,rk3328-usb2phy"))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }
    Grf = FdtDriverFindParentNode(&Tree, Phy);
    if (Grf == FDT_NO_NODE ||
        !Rk3328UsbPhyCompatible(&Tree, Grf, "rockchip,rk3328-usb2phy-grf"))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    Status = Rk3328UsbPhyEnableHostClock(&Tree, Tree.Node, &FoundHostClock);
    if (!NT_SUCCESS(Status))
        goto Done;

    Status = Rk3328EnableH96UsbVbus(&Tree);
    if (!NT_SUCCESS(Status))
        goto Done;

    Status = Rk3328UsbPhyDeassertHostReset(&Tree, Tree.Node);
    if (!NT_SUCCESS(Status) && Status != STATUS_NOT_SUPPORTED)
        goto Done;

    Registers = FdtDriverMapReg(&Tree, Grf, 0, NULL, &Size);
    if (!Registers)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }

    Rk3328UsbPhyWriteMasked(Registers, RK3328_USB2PHY_CLKOUT, 1U << 4, 0);
    Rk3328UsbPhyWriteMasked(Registers, RK3328_USB2PHY_HOST_SUS, 3, 2);
    Tree.Io->Stall(2000);
    Status = STATUS_SUCCESS;

Done:
    if (Registers)
        Tree.Io->Unmap(Registers, Size);
    FdtDriverClose(&Tree);
    if (Status == STATUS_NOT_SUPPORTED)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(Status))
        DPRINT1("RK3328USBPHY: host PHY setup failed (%lx)\n", Status);
    return Status;
}
