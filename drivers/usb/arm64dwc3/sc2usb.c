/*
 * PROJECT:     LiberNT ARM64 DWC3 USB Glue Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     USB host path of the Amlogic SC2 (S905X4)
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef UNIT_TEST
#include <ntddk.h>
#endif
#include <libernt/drivers/mesonsc2.h>
#include "sc2usb.h"

#define SC2_USB_PORTS               2
#define SC2_USB_OTG_PORT            1

#define SC2_U2P_STRIDE              0x20
#define SC2_U2P_CONTROL             0x00
#define SC2_U2P_CONTROL_HOST        (1UL << 0)
#define SC2_U2P_CONTROL_POR         (1UL << 3)
#define SC2_U2P_CONTROL_ID_PULLUP   (1UL << 4)
#define SC2_U2P_CONTROL_DRIVE_VBUS  (1UL << 5)
#define SC2_U2P_STATUS              0x04
#define SC2_U2P_STATUS_READY        (1UL << 0)
#define SC2_U2P_READY_POLLS         200

#define SC2_USB_R1                  0x84
#define SC2_USB_R1_U3_DISABLE       (1UL << 16)
#define SC2_USB_R1_FLADJ_MASK       (0x3FUL << 19)
#define SC2_USB_R1_FLADJ            (0x20UL << 19)
#define SC2_USB_GLUE_SIZE           0xA0

#define SC2_PHY_TRIM_DEFAULT        0x08
#define SC2_PHY_TRIM_MASK           0xFFFUL
#define SC2_PHY_TRIM_FALLBACK       0x0800001FUL
#define SC2_PHY_DISCONNECT          0x0C
#define SC2_PHY_TRIM                0x10
#define SC2_PHY_R34                 0x34
#define SC2_PHY_PLL0                0x40
#define SC2_PHY_PLL0_VALUE          0x09400414UL
#define SC2_PHY_PLL0_ENABLE         (1UL << 28)
#define SC2_PHY_PLL0_RESET          (1UL << 29)
#define SC2_PHY_PLL1                0x44
#define SC2_PHY_PLL2                0x48
#define SC2_PHY_R50                 0x50
#define SC2_PHY_R54                 0x54
#define SC2_PHY_SIZE                0x58

#define DWC3_GCTL                   0xC110
#define DWC3_GCTL_CORESOFTRESET     (1UL << 11)
#define DWC3_GUCTL1                 0xC11C
#define DWC3_GUCTL1_TX_IPGAP_LINECHECK_DIS (1UL << 28)
#define DWC3_GUSB2PHYCFG(Port)      (0xC200 + (Port) * sizeof(ULONG))
#define DWC3_GUSB2PHYCFG_PHYIF_16   (1UL << 3)
#define DWC3_GUSB2PHYCFG_SUSPHY     (1UL << 6)
#define DWC3_GUSB2PHYCFG_ENBLSLPM   (1UL << 8)
#define DWC3_GUSB2PHYCFG_TRDTIM     (0xFUL << 10)
#define DWC3_GUSB2PHYCFG_TRDTIM_UTMI8 (9UL << 10)
#define DWC3_GUSB2PHYCFG_FREECLK    (1UL << 30)
#define DWC3_GUSB3PIPECTL           0xC2C0
#define DWC3_PHYSOFTRST             (1UL << 31)
#define DWC3_RESET_MS               100

static
ULONG
Sc2UsbRead(
    _In_ PUCHAR Registers,
    _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Registers + Offset));
}

static
VOID
Sc2UsbWrite(
    _In_ PUCHAR Registers,
    _In_ ULONG Offset,
    _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset), Value);
}

static
PUCHAR
Sc2UsbMap(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG MinimumSize,
    _Out_ PULONG Size)
{
    PUCHAR Registers = FdtDriverMapReg(Tree, Node, 0, NULL, Size);

    if (Registers != NULL && *Size < MinimumSize)
    {
        Tree->Io->Unmap(Registers, *Size);
        return NULL;
    }
    return Registers;
}

static
NTSTATUS
Sc2UsbFindPhys(
    _In_ PFDT_DRIVER_TREE Tree,
    _Out_writes_(SC2_USB_PORTS) PULONG Phys)
{
    const UCHAR *Cells;
    const VOID *List;
    ULONG Length, Port;

    Cells = FdtGetProperty(&Tree->Fdt, Tree->Node, "phys", &Length);
    if (Cells == NULL || Length != SC2_USB_PORTS * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (Port = 0; Port < SC2_USB_PORTS; ++Port)
    {
        Phys[Port] = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Cells + Port * sizeof(ULONG)));
        if (Phys[Port] == FDT_NO_NODE)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        List = FdtGetProperty(&Tree->Fdt, Phys[Port], "compatible", &Length);
        if (List == NULL || !FdtStringListContains(List, Length, "amlogic,sc2-usb2-phy"))
            return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}

static
NTSTATUS
Sc2UsbStartPort(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ PUCHAR Glue,
    _In_ ULONG Port,
    _In_ ULONG PhyNode)
{
    PUCHAR Wrapper = Glue + Port * SC2_U2P_STRIDE;
    ULONG Value, Poll;
    NTSTATUS Status;

    Value = Sc2UsbRead(Wrapper, SC2_U2P_CONTROL) | SC2_U2P_CONTROL_HOST;
    if (Port == SC2_USB_OTG_PORT)
        Value |= SC2_U2P_CONTROL_ID_PULLUP | SC2_U2P_CONTROL_DRIVE_VBUS;
    Sc2UsbWrite(Wrapper, SC2_U2P_CONTROL, Value & ~SC2_U2P_CONTROL_POR);
    Tree->Io->Stall(10);
    Status = MesonSc2PulseReset(Tree, PhyNode, 0);
    if (!NT_SUCCESS(Status))
        return Status;
    Tree->Io->Stall(50);
    for (Poll = 0; Poll < SC2_U2P_READY_POLLS; ++Poll)
    {
        if (Sc2UsbRead(Wrapper, SC2_U2P_STATUS) & SC2_U2P_STATUS_READY)
            return STATUS_SUCCESS;
        Tree->Io->Stall(5);
    }
    FdtDriverPrint(Tree, "arm64dwc3: USB2 PHY %lu does not report ready\n", Port);
    return STATUS_SUCCESS;
}

static
NTSTATUS
Sc2UsbStartPll(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG PhyNode)
{
    PUCHAR Phy;
    ULONG Size, Trim;

    Phy = Sc2UsbMap(Tree, PhyNode, SC2_PHY_SIZE, &Size);
    if (Phy == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Sc2UsbWrite(Phy, SC2_PHY_PLL0, SC2_PHY_PLL0_VALUE | SC2_PHY_PLL0_ENABLE | SC2_PHY_PLL0_RESET);
    Sc2UsbWrite(Phy, SC2_PHY_PLL1, 0x927E0000);
    Sc2UsbWrite(Phy, SC2_PHY_PLL2, 0xAC5F69E5);
    Tree->Io->Stall(100);
    Sc2UsbWrite(Phy, SC2_PHY_PLL0, SC2_PHY_PLL0_VALUE | SC2_PHY_PLL0_ENABLE);
    Sc2UsbWrite(Phy, SC2_PHY_R50, 0xFE18);
    Sc2UsbWrite(Phy, SC2_PHY_R54, 0x2A);

    Trim = Sc2UsbRead(Phy, SC2_PHY_TRIM_DEFAULT) & SC2_PHY_TRIM_MASK;
    if (Trim == 0)
        Trim = SC2_PHY_TRIM_FALLBACK;
    Sc2UsbWrite(Phy, SC2_PHY_TRIM, Sc2UsbRead(Phy, SC2_PHY_TRIM) | Trim);
    Sc2UsbWrite(Phy, SC2_PHY_DISCONNECT, 0x3C);
    /* The vendor boot loader of the Vontar X4 leaves 0x70000 here, the vendor sources write 0x78000 */
    Sc2UsbWrite(Phy, SC2_PHY_R34, 0x70000);
    Tree->Io->Unmap(Phy, Size);
    return STATUS_SUCCESS;
}

NTSTATUS
Sc2UsbInitializePhys(
    _In_ PFDT_DRIVER_TREE Tree)
{
    ULONG Phys[SC2_USB_PORTS];
    ULONG Port, Size;
    PUCHAR Glue;
    NTSTATUS Status;

    ASSERT(Tree->Node != FDT_NO_NODE);

    Status = Sc2UsbFindPhys(Tree, Phys);
    if (NT_SUCCESS(Status))
        Status = MesonSc2PowerOn(Tree, Tree->Node, 0);
    if (NT_SUCCESS(Status))
        Status = MesonSc2EnableClock(Tree, Tree->Node, 0);
    for (Port = 0; Port < SC2_USB_PORTS && NT_SUCCESS(Status); ++Port)
        Status = MesonSc2ReleaseReset(Tree, Phys[Port], 0);
    if (NT_SUCCESS(Status))
        Status = MesonSc2PulseReset(Tree, Tree->Node, 0);
    if (!NT_SUCCESS(Status))
        return Status;
    Tree->Io->Stall(500);

    Glue = Sc2UsbMap(Tree, Tree->Node, SC2_USB_GLUE_SIZE, &Size);
    if (Glue == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (Port = 0; Port < SC2_USB_PORTS && NT_SUCCESS(Status); ++Port)
        Status = Sc2UsbStartPort(Tree, Glue, Port, Phys[Port]);
    for (Port = 0; Port < SC2_USB_PORTS && NT_SUCCESS(Status); ++Port)
        Status = Sc2UsbStartPll(Tree, Phys[Port]);
    if (NT_SUCCESS(Status))
    {
        /* Nothing starts the USB3 PHY, so the core must not wait for its clock */
        Sc2UsbWrite(Glue, SC2_USB_R1,
                    (Sc2UsbRead(Glue, SC2_USB_R1) & ~SC2_USB_R1_FLADJ_MASK) | SC2_USB_R1_FLADJ | SC2_USB_R1_U3_DISABLE);
    }
    Tree->Io->Unmap(Glue, Size);
    return Status;
}

static
VOID
Sc2UsbUpdate(
    _In_ PUCHAR Registers,
    _In_ ULONG Offset,
    _In_ ULONG Clear,
    _In_ ULONG Set)
{
    Sc2UsbWrite(Registers, Offset, (Sc2UsbRead(Registers, Offset) & ~Clear) | Set);
}

NTSTATUS
Sc2UsbResetCore(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG CoreNode)
{
    PUCHAR Core;
    ULONG Size, Port;

    Core = Sc2UsbMap(Tree, CoreNode, DWC3_GUSB3PIPECTL + sizeof(ULONG), &Size);
    if (Core == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Sc2UsbUpdate(Core, DWC3_GCTL, 0, DWC3_GCTL_CORESOFTRESET);
    Sc2UsbUpdate(Core, DWC3_GUSB3PIPECTL, 0, DWC3_PHYSOFTRST);
    for (Port = 0; Port < SC2_USB_PORTS; ++Port)
        Sc2UsbUpdate(Core, DWC3_GUSB2PHYCFG(Port), 0, DWC3_PHYSOFTRST);
    Tree->Io->Sleep(DWC3_RESET_MS);
    Sc2UsbUpdate(Core, DWC3_GUSB3PIPECTL, DWC3_PHYSOFTRST, 0);
    for (Port = 0; Port < SC2_USB_PORTS; ++Port)
        Sc2UsbUpdate(Core, DWC3_GUSB2PHYCFG(Port), DWC3_PHYSOFTRST, 0);
    Tree->Io->Sleep(DWC3_RESET_MS);
    Sc2UsbUpdate(Core, DWC3_GCTL, DWC3_GCTL_CORESOFTRESET, 0);
    Tree->Io->Unmap(Core, Size);
    return STATUS_SUCCESS;
}

NTSTATUS
Sc2UsbConfigureCore(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG CoreNode)
{
    PUCHAR Core;
    ULONG Size, Port, Value;

    Core = Sc2UsbMap(Tree, CoreNode, DWC3_GUSB2PHYCFG(SC2_USB_PORTS), &Size);
    if (Core == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (Port = 0; Port < SC2_USB_PORTS; ++Port)
    {
        Value = Sc2UsbRead(Core, DWC3_GUSB2PHYCFG(Port));
        Value &= ~(DWC3_GUSB2PHYCFG_PHYIF_16 | DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ENBLSLPM |
                   DWC3_GUSB2PHYCFG_TRDTIM | DWC3_GUSB2PHYCFG_FREECLK);
        Sc2UsbWrite(Core, DWC3_GUSB2PHYCFG(Port), Value | DWC3_GUSB2PHYCFG_TRDTIM_UTMI8);
    }
    Sc2UsbWrite(Core, DWC3_GUCTL1, Sc2UsbRead(Core, DWC3_GUCTL1) | DWC3_GUCTL1_TX_IPGAP_LINECHECK_DIS);
    Tree->Io->Unmap(Core, Size);
    return STATUS_SUCCESS;
}
