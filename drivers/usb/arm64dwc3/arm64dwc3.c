/*
 * PROJECT:     LiberNT ARM64 DWC3 USB Glue Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Initializes supported ARM64 DWC3 host paths and exposes the xHCI core
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include <initguid.h>
#include <wdmguid.h>
#include <libernt/drivers/fdtdrv.h>
#include "rk3328vbus.h"
#include "sc2usb.h"

#define NDEBUG
#include <debug.h>

#define ARM64_DWC3_TAG                 '3wGM'
#define ARM64_DWC3_FDO                 0x4F444D47UL
#define ARM64_DWC3_PDO                 0x4F445047UL

#define MESON_RESET_LEVEL              0x7C
#define MESON_HHI_GCLK_MPEG1            0x144
#define MESON_HHI_MEM_PD_REG0           0x100
#define MESON_AO_PWR_SLEEP0             0xE8
#define MESON_AO_PWR_ISO0               0xEC
#define MESON_USB_CLOCK_ID              0x2F
#define MESON_USB_RESET_ID              0x22
#define MESON_USB2_PHY_RESET0           0x30
#define MESON_USB2_PHY_RESET1           0x31

#define MESON_USB2_PHY_R3               0x0C
#define MESON_USB2_PHY_R4               0x10
#define MESON_USB2_PHY_R13              0x34
#define MESON_USB2_PHY_R14              0x38
#define MESON_USB2_PHY_R16              0x40
#define MESON_USB2_PHY_R17              0x44
#define MESON_USB2_PHY_R18              0x48
#define MESON_USB2_PHY_R20              0x50
#define MESON_USB2_PHY_R21              0x54

#define MESON_U2P_R0                    0x00
#define MESON_U2P_PORT_STRIDE           0x20
#define MESON_U2P_HOST_DEVICE           (1UL << 0)
#define MESON_U2P_POWER_ON_RESET        (1UL << 3)
#define MESON_U2P_ID_PULLUP             (1UL << 4)
#define MESON_U2P_DRV_VBUS              (1UL << 5)

#define MESON_USB_GLUE                 0x80
#define MESON_USB_R0                   0x00
#define MESON_USB_R1                   0x04
#define MESON_USB_R5                   0x14
#define MESON_USB_R1_U3_DISABLE        (1UL << 16)
#define MESON_USB_R1_U2_DISABLE_MASK   (3UL << 12)
#define MESON_USB_R1_FLADJ_MASK        (0x3FUL << 19)
#define MESON_USB_R5_ID_EN0            (1UL << 4)
#define MESON_USB_R5_ID_EN1            (1UL << 5)
#define MESON_USB_R5_ID_THRESHOLD      (0xFFUL << 8)

#define DWC3_GCTL                      0xC110
#define DWC3_GCTL_PRTCAP_MASK           (3UL << 12)
#define DWC3_GCTL_PRTCAP_HOST           (1UL << 12)
#define DWC3_GUCTL1                    0xC11C
#define DWC3_GUCTL1_PARKMODE_DISABLE_SS (1UL << 17)
#define DWC3_GUSB2PHYCFG               0xC200
#define DWC3_GUSB2PHYCFG_SUSPHY        (1UL << 6)
#define DWC3_GUSB2PHYCFG_ENBLSLPM      (1UL << 8)
#define DWC3_GUSB3PIPECTL              0xC2C0
#define DWC3_GUSB3PIPECTL_DEPOCHANGE   (1UL << 18)
#define DWC3_GUSB3PIPECTL_SUSPHY       (1UL << 17)
#define DWC3_GFLADJ                   0xC630
#define DWC3_GFLADJ_30MHZ_MASK         0x3FUL
#define DWC3_GFLADJ_30MHZ_SDBND_SEL    (1UL << 7)
#define DWC3_REGISTER_SPAN             0xC634

#define RK3328_CRU_CLKGATE_BASE        0x200
#define RK3328_CRU_SIZE                0x400
#define RK3328_USB3OTG_GATE             4
#define RK3328_PERI_GATE                19
#define RK3328_SCLK_USB3OTG_REF         96
#define RK3328_SCLK_USB3OTG_SUSPEND     97
#define RK3328_ACLK_USB3OTG             132

typedef struct _ARM64_DWC3_EXTENSION
{
    ULONG Type;
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT PhysicalDevice;
    PDEVICE_OBJECT Child;
    struct _ARM64_DWC3_EXTENSION *Parent;
    BOOLEAN ChildReported;
    ULONG64 CoreBase;
    ULONG CoreSize;
    ULONG CoreInterrupt;
} ARM64_DWC3_EXTENSION, *PARM64_DWC3_EXTENSION;

DRIVER_INITIALIZE DriverEntry;

BOOLEAN NTAPI
HalArm64TranslateDeviceTreeInterrupt(
    _In_reads_bytes_(CompatibleLength) const CHAR *Compatible,
    _In_ ULONG CompatibleLength,
    _In_reads_(CellCount) const ULONG *Cells,
    _In_ ULONG CellCount,
    _Out_ PULONG Gsi,
    _Out_ PBOOLEAN EdgeTriggered);

static ULONG
Arm64Dwc3Read(_In_ PUCHAR Registers, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Registers + Offset));
}

static VOID
Arm64Dwc3Write(_In_ PUCHAR Registers, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset), Value);
}

static VOID
Arm64Dwc3Update(_In_ PUCHAR Registers, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Value)
{
    Arm64Dwc3Write(Registers, Offset, (Arm64Dwc3Read(Registers, Offset) & ~Mask) | (Value & Mask));
}

static VOID
Arm64Dwc3WriteMasked(_In_ PUCHAR Registers, _In_ ULONG Offset, _In_ USHORT Mask, _In_ USHORT Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset), ((ULONG)Mask << 16) | (Value & Mask));
}

static VOID
Arm64Dwc3DelayUs(_In_ ULONG Microseconds)
{
    KeStallExecutionProcessor(Microseconds);
}

static PUCHAR
Arm64Dwc3MapNodeReg(_In_ PFDT_DRIVER_TREE Tree, _In_ ULONG Node, _Out_ PULONG Size)
{
    return FdtDriverMapReg(Tree, Node, 0, NULL, Size);
}

static NTSTATUS
Arm64Dwc3MesonResetPulse(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG DeviceNode,
    _In_ ULONG ExpectedId)
{
    const UCHAR *Resets;
    const VOID *Compatible;
    ULONG Length, Phandle, ResetId, Provider, Size, Offset, Mask, Value;
    PUCHAR Registers;
    NTSTATUS Status = STATUS_DEVICE_CONFIGURATION_ERROR;

    Resets = FdtGetProperty(&Tree->Fdt, DeviceNode, "resets", &Length);
    if (Resets == NULL || Length < 2 * sizeof(ULONG))
        return STATUS_NOT_SUPPORTED;

    Phandle = FdtReadBigEndian32(Resets);
    ResetId = FdtReadBigEndian32(Resets + sizeof(ULONG));
    if (ResetId != ExpectedId)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Compatible = FdtGetProperty(&Tree->Fdt, Provider, "compatible", &Length);
    if (Compatible == NULL ||
        !FdtStringListContains(Compatible, Length, "amlogic,meson-axg-reset"))
        return STATUS_NOT_SUPPORTED;

    Registers = Arm64Dwc3MapNodeReg(Tree, Provider, &Size);
    if (Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Offset = MESON_RESET_LEVEL + (ResetId / 32) * sizeof(ULONG);
    if (Offset + sizeof(ULONG) > Size)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    Mask = 1UL << (ResetId % 32);
    Value = Arm64Dwc3Read(Registers, Offset);
    Arm64Dwc3Write(Registers, Offset, Value & ~Mask);
    Arm64Dwc3DelayUs(10);
    Value = Arm64Dwc3Read(Registers, Offset);
    Arm64Dwc3Write(Registers, Offset, Value | Mask);
    Status = STATUS_SUCCESS;

Done:
    Tree->Io->Unmap(Registers, Size);
    return Status;
}

static NTSTATUS
Arm64Dwc3MesonEnableUsbPowerDomain(_In_ PFDT_DRIVER_TREE Tree)
{
    const UCHAR *Domains;
    const VOID *Compatible;
    ULONG Length, Phandle, DomainId, Provider, AoPhandle, AoNode, HhiNode;
    ULONG HhiSize, AoSize, Value;
    PUCHAR Hhi = NULL, Ao = NULL;
    NTSTATUS Status = STATUS_DEVICE_CONFIGURATION_ERROR;

    Domains = FdtGetProperty(&Tree->Fdt, Tree->Node, "power-domains", &Length);
    if (Domains == NULL)
        return STATUS_SUCCESS;
    if (Length < 2 * sizeof(ULONG))
        return STATUS_NOT_SUPPORTED;
    Phandle = FdtReadBigEndian32(Domains);
    DomainId = FdtReadBigEndian32(Domains + sizeof(ULONG));
    if (DomainId != 2)
        return STATUS_NOT_SUPPORTED;

    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Compatible = FdtGetProperty(&Tree->Fdt, Provider, "compatible", &Length);
    if (Compatible == NULL ||
        !FdtStringListContains(Compatible, Length, "amlogic,meson-sm1-pwrc") ||
        !FdtReadU32(&Tree->Fdt, Provider, "amlogic,ao-sysctrl", &AoPhandle))
        return STATUS_NOT_SUPPORTED;

    HhiNode = FdtDriverFindParentNode(Tree, Provider);
    AoNode = FdtDriverFindPhandle(Tree, AoPhandle);
    if (HhiNode == FDT_NO_NODE || AoNode == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Hhi = Arm64Dwc3MapNodeReg(Tree, HhiNode, &HhiSize);
    Ao = Arm64Dwc3MapNodeReg(Tree, AoNode, &AoSize);
    if (Hhi == NULL || Ao == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    if (HhiSize < MESON_HHI_MEM_PD_REG0 + sizeof(ULONG) ||
        AoSize < MESON_AO_PWR_ISO0 + sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    /* SM1 USB domain: clear sleep, power the USB SRAMs, then clear isolation. */
    Value = Arm64Dwc3Read(Ao, MESON_AO_PWR_SLEEP0);
    Arm64Dwc3Write(Ao, MESON_AO_PWR_SLEEP0, Value & ~(1UL << 17));
    Arm64Dwc3DelayUs(20);
    Value = Arm64Dwc3Read(Hhi, MESON_HHI_MEM_PD_REG0);
    Arm64Dwc3Write(Hhi, MESON_HHI_MEM_PD_REG0, Value & ~(3UL << 30));
    Arm64Dwc3DelayUs(20);
    Value = Arm64Dwc3Read(Ao, MESON_AO_PWR_ISO0);
    Arm64Dwc3Write(Ao, MESON_AO_PWR_ISO0, Value & ~(1UL << 17));
    Arm64Dwc3DelayUs(20);
    Status = STATUS_SUCCESS;

Done:
    if (Ao != NULL)
        Tree->Io->Unmap(Ao, AoSize);
    if (Hhi != NULL)
        Tree->Io->Unmap(Hhi, HhiSize);
    return Status;
}

static NTSTATUS
Arm64Dwc3MesonEnableUsbClock(_In_ PFDT_DRIVER_TREE Tree)
{
    const UCHAR *Clocks;
    const VOID *Compatible;
    ULONG Length, Phandle, ClockId, Provider, HhiNode, Size, Value;
    PUCHAR Hhi;
    NTSTATUS Status;

    Clocks = FdtGetProperty(&Tree->Fdt, Tree->Node, "clocks", &Length);
    if (Clocks == NULL || Length < 2 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Phandle = FdtReadBigEndian32(Clocks);
    ClockId = FdtReadBigEndian32(Clocks + sizeof(ULONG));
    if (ClockId != MESON_USB_CLOCK_ID)
        return STATUS_NOT_SUPPORTED;

    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Compatible = FdtGetProperty(&Tree->Fdt, Provider, "compatible", &Length);
    if (Compatible == NULL ||
        (!FdtStringListContains(Compatible, Length, "amlogic,sm1-clkc") &&
         !FdtStringListContains(Compatible, Length, "amlogic,g12a-clkc")))
        return STATUS_NOT_SUPPORTED;
    HhiNode = FdtDriverFindParentNode(Tree, Provider);
    if (HhiNode == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Hhi = Arm64Dwc3MapNodeReg(Tree, HhiNode, &Size);
    if (Hhi == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Size < MESON_HHI_GCLK_MPEG1 + sizeof(ULONG))
    {
        Tree->Io->Unmap(Hhi, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* CLKID_USB gates HHI_GCLK_MPEG1 bit 26 on G12A/SM1. */
    Value = Arm64Dwc3Read(Hhi, MESON_HHI_GCLK_MPEG1);
    Arm64Dwc3Write(Hhi, MESON_HHI_GCLK_MPEG1, Value | (1UL << 26));
    Arm64Dwc3DelayUs(10);
    Tree->Io->Unmap(Hhi, Size);
    Status = STATUS_SUCCESS;
    return Status;
}

static VOID
Arm64Dwc3MesonInitializeUsb2PhyRegisters(_In_ PUCHAR Registers)
{
    ULONG Value;

    /* Disable ACA, then configure the USB2 PHY PLL for a 24 MHz crystal. */
    Arm64Dwc3Update(Registers, MESON_USB2_PHY_R21, 1UL << 2, 0);
    Value = 20UL | (1UL << 10) | (1UL << 22) | (1UL << 24) |
            (1UL << 26) | (1UL << 27) | (1UL << 28) | (1UL << 29);
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R16, Value);
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R17,
               (7UL << 17) | (7UL << 20) | (2UL << 24) | (9UL << 28));
    Value = 1UL | (9UL << 2) | (0x27UL << 6) | (1UL << 14) | (7UL << 16) |
            (3UL << 19) | (1UL << 22) | (3UL << 26) | (1UL << 29) | (1UL << 31);
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R18, Value);
    Arm64Dwc3DelayUs(100);
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R16,
               20UL | (1UL << 10) | (1UL << 22) | (1UL << 24) |
               (1UL << 26) | (1UL << 27) | (1UL << 28));

    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R20,
               (4UL << 1) | (1UL << 4) | (15UL << 9) | (1UL << 13) | (3UL << 14));
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R4, 0x000F0F0FUL | (1UL << 27));
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R3, (1UL << 2) | (3UL << 4));
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R14, 0);
    Arm64Dwc3Write(Registers, MESON_USB2_PHY_R13, (1UL << 15) | (7UL << 16));
}

static NTSTATUS
Arm64Dwc3MesonValidateUsb2PhyClock(_In_ PFDT_DRIVER_TREE Tree, _In_ ULONG PhyNode)
{
    const UCHAR *Clocks;
    const VOID *Compatible;
    ULONG Length, Phandle, ClockNode, Frequency;

    Clocks = FdtGetProperty(&Tree->Fdt, PhyNode, "clocks", &Length);
    if (Clocks == NULL || Length < sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Phandle = FdtReadBigEndian32(Clocks);
    ClockNode = FdtDriverFindPhandle(Tree, Phandle);
    if (ClockNode == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Compatible = FdtGetProperty(&Tree->Fdt, ClockNode, "compatible", &Length);
    if (Compatible == NULL || !FdtStringListContains(Compatible, Length, "fixed-clock") ||
        !FdtReadU32(&Tree->Fdt, ClockNode, "clock-frequency", &Frequency) || Frequency != 24000000)
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3MesonInitializeUsb2Phys(_In_ PFDT_DRIVER_TREE Tree)
{
    const UCHAR *Phys;
    ULONG Length, Index, Phandle, Node, Size, ResetId;
    const VOID *Compatible;
    PUCHAR Registers;
    NTSTATUS Status;

    Phys = FdtGetProperty(&Tree->Fdt, Tree->Node, "phys", &Length);
    if (Phys == NULL || Length < 2 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (Index = 0; Index < 2; ++Index)
    {
        Phandle = FdtReadBigEndian32(Phys + Index * sizeof(ULONG));
        Node = FdtDriverFindPhandle(Tree, Phandle);
        if (Node == FDT_NO_NODE)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        Compatible = FdtGetProperty(&Tree->Fdt, Node, "compatible", &Length);
        if (Compatible == NULL || !FdtStringListContains(Compatible, Length, "amlogic,g12a-usb2-phy"))
            return STATUS_NOT_SUPPORTED;
        Status = Arm64Dwc3MesonValidateUsb2PhyClock(Tree, Node);
        if (!NT_SUCCESS(Status))
            return Status;

        ResetId = Index == 0 ? MESON_USB2_PHY_RESET0 : MESON_USB2_PHY_RESET1;
        Status = Arm64Dwc3MesonResetPulse(Tree, Node, ResetId);
        if (!NT_SUCCESS(Status))
            return Status;
        Tree->Io->Sleep(1);

        Registers = Arm64Dwc3MapNodeReg(Tree, Node, &Size);
        if (Registers == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (Size < MESON_USB2_PHY_R21 + sizeof(ULONG))
        {
            Tree->Io->Unmap(Registers, Size);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        Arm64Dwc3MesonInitializeUsb2PhyRegisters(Registers);
        Tree->Io->Unmap(Registers, Size);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3MesonInitializeHostWrapper(_In_ PFDT_DRIVER_TREE Tree)
{
    ULONG Size, Index, Value;
    PUCHAR Registers = Arm64Dwc3MapNodeReg(Tree, Tree->Node, &Size);

    if (Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Size < MESON_USB_GLUE + MESON_USB_R5 + sizeof(ULONG))
    {
        Tree->Io->Unmap(Registers, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    for (Index = 0; Index < 2; ++Index)
    {
        ULONG Offset = Index * MESON_U2P_PORT_STRIDE + MESON_U2P_R0;

        Value = Arm64Dwc3Read(Registers, Offset) | MESON_U2P_POWER_ON_RESET;
        if (Index == 1)
            Value |= MESON_U2P_ID_PULLUP | MESON_U2P_DRV_VBUS;
        Value = (Value & ~MESON_U2P_HOST_DEVICE) | MESON_U2P_HOST_DEVICE;
        Arm64Dwc3Write(Registers, Offset, Value);
        Arm64Dwc3Write(Registers, Offset, Value & ~MESON_U2P_POWER_ON_RESET);
    }

    Arm64Dwc3Update(Registers, MESON_USB_GLUE + MESON_USB_R1,
                MESON_USB_R1_FLADJ_MASK | MESON_USB_R1_U2_DISABLE_MASK | MESON_USB_R1_U3_DISABLE,
                (0x20UL << 19) | MESON_USB_R1_U3_DISABLE);
    Arm64Dwc3Update(Registers, MESON_USB_GLUE + MESON_USB_R5,
                MESON_USB_R5_ID_EN0 | MESON_USB_R5_ID_EN1 | MESON_USB_R5_ID_THRESHOLD,
                MESON_USB_R5_ID_EN0 | MESON_USB_R5_ID_EN1 | MESON_USB_R5_ID_THRESHOLD);
    Arm64Dwc3DelayUs(2);
    Tree->Io->Unmap(Registers, Size);
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3FindCoreInterrupt(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _Out_ PULONG Interrupt)
{
    const UCHAR *Property;
    const VOID *Compatible;
    ULONG Length, Parent, Phandle, Controller, CellsCount, Cells[3], Gsi;
    BOOLEAN Edge;

    Property = FdtGetProperty(&Tree->Fdt, Node, "interrupts", &Length);
    if (Property == NULL || Length < sizeof(Cells))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Controller = FDT_NO_NODE;
    for (Parent = Node; Parent != FDT_NO_NODE; Parent = FdtDriverFindParentNode(Tree, Parent))
    {
        if (FdtReadU32(&Tree->Fdt, Parent, "interrupt-parent", &Phandle))
        {
            Controller = FdtDriverFindPhandle(Tree, Phandle);
            break;
        }
    }
    if (Controller == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, Controller, "#interrupt-cells", &CellsCount) || CellsCount != 3)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Compatible = FdtGetProperty(&Tree->Fdt, Controller, "compatible", &Length);
    if (Compatible == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Cells[0] = FdtReadBigEndian32(Property);
    Cells[1] = FdtReadBigEndian32(Property + sizeof(ULONG));
    Cells[2] = FdtReadBigEndian32(Property + 2 * sizeof(ULONG));
    if (!HalArm64TranslateDeviceTreeInterrupt(Compatible, Length, Cells, RTL_NUMBER_OF(Cells), &Gsi, &Edge))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    UNREFERENCED_PARAMETER(Edge);
    *Interrupt = Gsi;
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3ConfigureDwc3Core(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG CoreNode,
    _Inout_ PARM64_DWC3_EXTENSION Extension,
    _In_ BOOLEAN MesonQuirks)
{
    ULONG64 Base, Size64;
    ULONG Size;
    PUCHAR Core;
    NTSTATUS Status;

    if (!FdtDriverReadReg(Tree, CoreNode, 0, &Base, &Size64) ||
        Size64 < DWC3_REGISTER_SPAN || Size64 > MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Status = Arm64Dwc3FindCoreInterrupt(Tree, CoreNode, &Extension->CoreInterrupt);
    if (!NT_SUCCESS(Status))
        return Status;

    Extension->CoreBase = Base;
    Extension->CoreSize = (ULONG)Size64;
    Core = FdtDriverMapReg(Tree, CoreNode, 0, NULL, &Size);
    if (Core == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Size < DWC3_REGISTER_SPAN)
    {
        Tree->Io->Unmap(Core, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Arm64Dwc3Update(Core, DWC3_GCTL, DWC3_GCTL_PRTCAP_MASK, DWC3_GCTL_PRTCAP_HOST);
    Arm64Dwc3Update(Core, DWC3_GUSB2PHYCFG,
                DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ENBLSLPM, 0);
    Arm64Dwc3Update(Core, DWC3_GUSB3PIPECTL,
                    DWC3_GUSB3PIPECTL_SUSPHY |
                    (MesonQuirks ? DWC3_GUSB3PIPECTL_DEPOCHANGE : 0),
                    0);
    if (MesonQuirks)
    {
        Arm64Dwc3Update(Core, DWC3_GUCTL1, DWC3_GUCTL1_PARKMODE_DISABLE_SS,
                        DWC3_GUCTL1_PARKMODE_DISABLE_SS);
        Arm64Dwc3Update(Core, DWC3_GFLADJ,
                        DWC3_GFLADJ_30MHZ_MASK | DWC3_GFLADJ_30MHZ_SDBND_SEL,
                        0x20UL | DWC3_GFLADJ_30MHZ_SDBND_SEL);
    }
    DbgPrint("arm64dwc3: DWC3 host core at %I64x, interrupt %lu\n",
             Extension->CoreBase, Extension->CoreInterrupt);
    Tree->Io->Unmap(Core, Size);
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3EnableRk3328Clocks(_In_ PFDT_DRIVER_TREE Tree)
{
    const UCHAR *Clocks;
    const VOID *Compatible;
    ULONG Length, Index, Phandle, Provider, ClockId, CruNode, Size;
    ULONG Enabled = 0;
    PUCHAR Cru;
    NTSTATUS Status = STATUS_DEVICE_CONFIGURATION_ERROR;

    Clocks = FdtGetProperty(&Tree->Fdt, Tree->Node, "clocks", &Length);
    if (Clocks == NULL || Length != 3 * 2 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Phandle = FdtReadBigEndian32(Clocks);
    CruNode = FdtDriverFindPhandle(Tree, Phandle);
    if (CruNode == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Compatible = FdtGetProperty(&Tree->Fdt, CruNode, "compatible", &Length);
    if (Compatible == NULL ||
        !FdtStringListContains(Compatible, Length, "rockchip,rk3328-cru"))
        return STATUS_NOT_SUPPORTED;

    Cru = FdtDriverMapReg(Tree, CruNode, 0, NULL, &Size);
    if (Cru == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Size < RK3328_CRU_SIZE)
    {
        Tree->Io->Unmap(Cru, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    for (Index = 0; Index < 3; ++Index)
    {
        Phandle = FdtReadBigEndian32(Clocks + Index * 2 * sizeof(ULONG));
        ClockId = FdtReadBigEndian32(Clocks + (Index * 2 + 1) * sizeof(ULONG));
        Provider = FdtDriverFindPhandle(Tree, Phandle);
        if (Provider != CruNode)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        switch (ClockId)
        {
            case RK3328_SCLK_USB3OTG_REF:
                Arm64Dwc3WriteMasked(Cru,
                                    RK3328_CRU_CLKGATE_BASE + RK3328_USB3OTG_GATE * sizeof(ULONG),
                                    1U << 7,
                                    0);
                Enabled |= 1U;
                break;

            case RK3328_SCLK_USB3OTG_SUSPEND:
                Arm64Dwc3WriteMasked(Cru,
                                    RK3328_CRU_CLKGATE_BASE + RK3328_USB3OTG_GATE * sizeof(ULONG),
                                    1U << 8,
                                    0);
                Enabled |= 2U;
                break;

            case RK3328_ACLK_USB3OTG:
                Arm64Dwc3WriteMasked(Cru,
                                    RK3328_CRU_CLKGATE_BASE + RK3328_PERI_GATE * sizeof(ULONG),
                                    1U << 14,
                                    0);
                Enabled |= 4U;
                break;

            default:
                Status = STATUS_NOT_SUPPORTED;
                goto Done;
        }
    }

    Status = Enabled == 7U ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;

Done:
    Tree->Io->Unmap(Cru, Size);
    return Status;
}

static NTSTATUS
Arm64Dwc3InitializeController(_Inout_ PARM64_DWC3_EXTENSION Extension)
{
    FDT_DRIVER_TREE Tree;
    const VOID *Compatible;
    const VOID *DrMode;
    ULONG CompatibleLength, ModeLength, CoreNode;
    BOOLEAN IsRockchip;
    NTSTATUS Status;

    Status = FdtDriverOpen(Extension->PhysicalDevice, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;

    Compatible = FdtGetProperty(&Tree.Fdt, Tree.Node, "compatible", &CompatibleLength);
    DrMode = FdtGetProperty(&Tree.Fdt, Tree.Node, "dr_mode", &ModeLength);
    IsRockchip = Compatible != NULL &&
                 FdtStringListContains(Compatible, CompatibleLength, "rockchip,rk3328-dwc3");
    if (Compatible == NULL || DrMode == NULL ||
        (!FdtStringListContains(DrMode, ModeLength, "host") &&
         !(IsRockchip && FdtStringListContains(DrMode, ModeLength, "otg"))))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }

    if (FdtStringListContains(Compatible, CompatibleLength, "amlogic,meson-g12a-usb-ctrl"))
    {
        CoreNode = FdtDriverFindChild(&Tree, Tree.Node, "snps,dwc3");
        if (CoreNode == FDT_NO_NODE)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        Status = Arm64Dwc3MesonEnableUsbPowerDomain(&Tree);
        if (NT_SUCCESS(Status))
            Status = Arm64Dwc3MesonEnableUsbClock(&Tree);
        if (NT_SUCCESS(Status))
            Status = Arm64Dwc3MesonResetPulse(&Tree, Tree.Node, MESON_USB_RESET_ID);
        if (NT_SUCCESS(Status))
            Status = Arm64Dwc3MesonInitializeUsb2Phys(&Tree);
        if (NT_SUCCESS(Status))
        {
            Status = Arm64Dwc3MesonInitializeHostWrapper(&Tree);
            if (NT_SUCCESS(Status))
                Status = Arm64Dwc3ConfigureDwc3Core(&Tree, CoreNode, Extension, TRUE);
        }
    }
    else if (FdtStringListContains(Compatible, CompatibleLength, "amlogic,meson-sc2-usb-ctrl"))
    {
        CoreNode = FdtDriverFindChild(&Tree, Tree.Node, "snps,dwc3");
        if (CoreNode == FDT_NO_NODE)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        Status = Sc2UsbInitializePhys(&Tree);
        if (NT_SUCCESS(Status))
            Status = Sc2UsbResetCore(&Tree, CoreNode);
        if (NT_SUCCESS(Status))
            Status = Arm64Dwc3ConfigureDwc3Core(&Tree, CoreNode, Extension, TRUE);
        if (NT_SUCCESS(Status))
            Status = Sc2UsbConfigureCore(&Tree, CoreNode);
    }
    else if (FdtStringListContains(Compatible, CompatibleLength, "rockchip,rk3328-dwc3"))
    {
        CoreNode = Tree.Node;
        Status = Arm64Dwc3EnableRk3328Clocks(&Tree);
        if (NT_SUCCESS(Status))
            Status = Rk3328EnableH96UsbVbus(&Tree);
        if (NT_SUCCESS(Status))
            Status = Arm64Dwc3ConfigureDwc3Core(&Tree, CoreNode, Extension, FALSE);
    }
    else
        Status = STATUS_NOT_SUPPORTED;

Done:
    FdtDriverClose(&Tree);
    return Status;
}

static NTSTATUS
Arm64Dwc3CopyString(_In_reads_bytes_(Size) const WCHAR *Source, _In_ SIZE_T Size, _Out_ PULONG_PTR Information)
{
    PWCHAR Copy = ExAllocatePoolWithTag(PagedPool, Size, ARM64_DWC3_TAG);

    if (Copy == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Copy, Source, Size);
    *Information = (ULONG_PTR)Copy;
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3ChildResources(_In_ PARM64_DWC3_EXTENSION Extension, _Out_ PULONG_PTR Information)
{
    SIZE_T Size = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors[2]);
    PCM_RESOURCE_LIST List = ExAllocatePoolZero(PagedPool, Size, ARM64_DWC3_TAG);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource;

    if (List == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    List->Count = 1;
    List->List[0].InterfaceType = Internal;
    List->List[0].PartialResourceList.Version = 1;
    List->List[0].PartialResourceList.Revision = 1;
    List->List[0].PartialResourceList.Count = 2;
    Resource = List->List[0].PartialResourceList.PartialDescriptors;
    Resource->Type = CmResourceTypeMemory;
    Resource->ShareDisposition = CmResourceShareDeviceExclusive;
    Resource->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Resource->u.Memory.Start.QuadPart = (LONGLONG)Extension->CoreBase;
    Resource->u.Memory.Length = Extension->CoreSize;
    ++Resource;
    Resource->Type = CmResourceTypeInterrupt;
    Resource->ShareDisposition = CmResourceShareShared;
    Resource->Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
    Resource->u.Interrupt.Level = Extension->CoreInterrupt;
    Resource->u.Interrupt.Vector = Extension->CoreInterrupt;
    Resource->u.Interrupt.Affinity = (KAFFINITY)-1;
    *Information = (ULONG_PTR)List;
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3ChildRequirements(_In_ PARM64_DWC3_EXTENSION Extension, _Out_ PULONG_PTR Information)
{
    SIZE_T Size = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List[0].Descriptors[2]);
    PIO_RESOURCE_REQUIREMENTS_LIST List = ExAllocatePoolZero(PagedPool, Size, ARM64_DWC3_TAG);
    PIO_RESOURCE_DESCRIPTOR Resource;

    if (List == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    List->ListSize = (ULONG)Size;
    List->InterfaceType = Internal;
    List->AlternativeLists = 1;
    List->List[0].Version = 1;
    List->List[0].Revision = 1;
    List->List[0].Count = 2;
    Resource = List->List[0].Descriptors;
    Resource->Type = CmResourceTypeMemory;
    Resource->ShareDisposition = CmResourceShareDeviceExclusive;
    Resource->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Resource->u.Memory.Length = Extension->CoreSize;
    Resource->u.Memory.Alignment = 1;
    Resource->u.Memory.MinimumAddress.QuadPart = (LONGLONG)Extension->CoreBase;
    Resource->u.Memory.MaximumAddress.QuadPart = (LONGLONG)(Extension->CoreBase + Extension->CoreSize - 1);
    ++Resource;
    Resource->Type = CmResourceTypeInterrupt;
    Resource->ShareDisposition = CmResourceShareShared;
    Resource->Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
    Resource->u.Interrupt.MinimumVector = Extension->CoreInterrupt;
    Resource->u.Interrupt.MaximumVector = Extension->CoreInterrupt;
    *Information = (ULONG_PTR)List;
    return STATUS_SUCCESS;
}

static NTSTATUS
Arm64Dwc3ChildPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PARM64_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = Irp->IoStatus.Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_QUERY_ID:
            switch (Stack->Parameters.QueryId.IdType)
            {
                case BusQueryDeviceID:
                {
                    static const WCHAR Id[] = L"FDT\\snps_dwc3";
                    Status = Arm64Dwc3CopyString(Id, sizeof(Id), &Irp->IoStatus.Information);
                    break;
                }
                case BusQueryHardwareIDs:
                {
                    static const WCHAR Ids[] = L"FDT\\snps_dwc3\0";
                    Status = Arm64Dwc3CopyString(Ids, sizeof(Ids), &Irp->IoStatus.Information);
                    break;
                }
                case BusQueryInstanceID:
                {
                    static const WCHAR Id[] = L"0";
                    Status = Arm64Dwc3CopyString(Id, sizeof(Id), &Irp->IoStatus.Information);
                    break;
                }
                default:
                    break;
            }
            break;

        case IRP_MN_QUERY_DEVICE_TEXT:
            if (Stack->Parameters.QueryDeviceText.DeviceTextType == DeviceTextDescription)
            {
                static const WCHAR Text[] = L"ARM64 DWC3 USB xHCI host controller";
                Status = Arm64Dwc3CopyString(Text, sizeof(Text), &Irp->IoStatus.Information);
            }
            break;

        case IRP_MN_QUERY_RESOURCES:
            Status = Extension->Parent ? Arm64Dwc3ChildResources(Extension->Parent, &Irp->IoStatus.Information)
                                       : STATUS_NO_SUCH_DEVICE;
            break;

        case IRP_MN_QUERY_RESOURCE_REQUIREMENTS:
            Status = Extension->Parent ? Arm64Dwc3ChildRequirements(Extension->Parent, &Irp->IoStatus.Information)
                                       : STATUS_NO_SUCH_DEVICE;
            break;

        case IRP_MN_QUERY_BUS_INFORMATION:
        {
            PPNP_BUS_INFORMATION Information = ExAllocatePoolWithTag(PagedPool, sizeof(*Information), ARM64_DWC3_TAG);

            if (Information == NULL)
                Status = STATUS_INSUFFICIENT_RESOURCES;
            else
            {
                Information->BusTypeGuid = GUID_BUS_TYPE_INTERNAL;
                Information->LegacyBusType = Internal;
                Information->BusNumber = 0;
                Irp->IoStatus.Information = (ULONG_PTR)Information;
                Status = STATUS_SUCCESS;
            }
            break;
        }

        case IRP_MN_QUERY_CAPABILITIES:
        {
            PDEVICE_CAPABILITIES Capabilities = Stack->Parameters.DeviceCapabilities.Capabilities;

            if (Capabilities == NULL || Capabilities->Version != 1 || Capabilities->Size < sizeof(*Capabilities))
                Status = STATUS_INVALID_PARAMETER;
            else
            {
                Capabilities->SilentInstall = TRUE;
                Capabilities->Removable = FALSE;
                Capabilities->SurpriseRemovalOK = FALSE;
                Status = STATUS_SUCCESS;
            }
            break;
        }

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (Stack->Parameters.QueryDeviceRelations.Type == TargetDeviceRelation)
            {
                PDEVICE_RELATIONS Relations = ExAllocatePoolWithTag(PagedPool, sizeof(*Relations), ARM64_DWC3_TAG);

                if (Relations == NULL)
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                else
                {
                    Relations->Count = 1;
                    Relations->Objects[0] = DeviceObject;
                    ObReferenceObject(DeviceObject);
                    Irp->IoStatus.Information = (ULONG_PTR)Relations;
                    Status = STATUS_SUCCESS;
                }
            }
            break;

        case IRP_MN_REMOVE_DEVICE:
            if (Extension->Parent != NULL)
            {
                Extension->Parent->Child = NULL;
                Extension->Parent->ChildReported = FALSE;
            }
            Status = STATUS_SUCCESS;
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoDeleteDevice(DeviceObject);
            return Status;

        case IRP_MN_START_DEVICE:
        case IRP_MN_STOP_DEVICE:
        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            Status = STATUS_SUCCESS;
            break;

        default:
            break;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS
Arm64Dwc3CreateChild(_Inout_ PARM64_DWC3_EXTENSION Extension)
{
    PARM64_DWC3_EXTENSION ChildExtension;
    PDEVICE_OBJECT Child;
    NTSTATUS Status;

    if (Extension->Child != NULL)
        return STATUS_SUCCESS;
    Status = IoCreateDevice(Extension->Self->DriverObject, sizeof(*ChildExtension), NULL,
                            FILE_DEVICE_CONTROLLER, FILE_AUTOGENERATED_DEVICE_NAME, FALSE, &Child);
    if (!NT_SUCCESS(Status))
        return Status;
    ChildExtension = Child->DeviceExtension;
    RtlZeroMemory(ChildExtension, sizeof(*ChildExtension));
    ChildExtension->Type = ARM64_DWC3_PDO;
    ChildExtension->Self = Child;
    ChildExtension->Parent = Extension;
    Child->Flags &= ~DO_DEVICE_INITIALIZING;
    Extension->Child = Child;
    Extension->ChildReported = TRUE;
    return STATUS_SUCCESS;
}

/* The xHCI device below uses the registers of the glue, or a part of them */
static VOID
Arm64Dwc3OpenWindows(_Inout_ PIO_RESOURCE_REQUIREMENTS_LIST Requirements)
{
    PIO_RESOURCE_LIST List = Requirements->List;
    ULONG Alternative, Index;

    for (Alternative = 0; Alternative < Requirements->AlternativeLists; ++Alternative)
    {
        for (Index = 0; Index < List->Count; ++Index)
        {
            if (List->Descriptors[Index].Type == CmResourceTypeMemory)
                List->Descriptors[Index].Flags |= CM_RESOURCE_MEMORY_WINDOW_DECODE;
        }
        List = (PIO_RESOURCE_LIST)&List->Descriptors[List->Count];
    }
}

static NTSTATUS
Arm64Dwc3FdoPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PARM64_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status))
                Status = Arm64Dwc3InitializeController(Extension);
            if (NT_SUCCESS(Status))
                Status = Arm64Dwc3CreateChild(Extension);
            if (NT_SUCCESS(Status))
                IoInvalidateDeviceRelations(Extension->PhysicalDevice, BusRelations);
            else
                DbgPrint("arm64dwc3: start failed %lx\n", Status);
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;

        case IRP_MN_FILTER_RESOURCE_REQUIREMENTS:
        {
            PIO_RESOURCE_REQUIREMENTS_LIST Requirements;

            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status) || Status == STATUS_NOT_SUPPORTED)
            {
                Requirements = (PIO_RESOURCE_REQUIREMENTS_LIST)Irp->IoStatus.Information;
                if (Requirements != NULL)
                    Arm64Dwc3OpenWindows(Requirements);
                Status = STATUS_SUCCESS;
            }
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;
        }

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (Stack->Parameters.QueryDeviceRelations.Type == BusRelations)
            {
                PDEVICE_RELATIONS Previous = (PDEVICE_RELATIONS)Irp->IoStatus.Information;
                ULONG Count = Previous ? Previous->Count : 0;
                ULONG Extra = Extension->Child != NULL && Extension->ChildReported ? 1 : 0;
                SIZE_T Size = FIELD_OFFSET(DEVICE_RELATIONS, Objects[Count + Extra + 1]);
                PDEVICE_RELATIONS Relations = ExAllocatePoolWithTag(PagedPool, Size, ARM64_DWC3_TAG);

                if (Relations == NULL)
                {
                    Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
                    IoCompleteRequest(Irp, IO_NO_INCREMENT);
                    return STATUS_INSUFFICIENT_RESOURCES;
                }
                Relations->Count = Count;
                if (Count != 0)
                    RtlCopyMemory(Relations->Objects, Previous->Objects, Count * sizeof(PDEVICE_OBJECT));
                if (Extra)
                {
                    Relations->Objects[Relations->Count++] = Extension->Child;
                    ObReferenceObject(Extension->Child);
                }
                if (Previous != NULL)
                    ExFreePool(Previous);
                Irp->IoStatus.Information = (ULONG_PTR)Relations;
                Irp->IoStatus.Status = STATUS_SUCCESS;
            }
            break;

        case IRP_MN_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(Extension->LowerDevice, Irp);
            if (Extension->Child != NULL)
            {
                PARM64_DWC3_EXTENSION ChildExtension = Extension->Child->DeviceExtension;

                ChildExtension->Parent = NULL;
                IoDeleteDevice(Extension->Child);
                Extension->Child = NULL;
            }
            IoDetachDevice(Extension->LowerDevice);
            IoDeleteDevice(DeviceObject);
            return Status;

        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
Arm64Dwc3DispatchPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PARM64_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;

    if (Extension->Type == ARM64_DWC3_PDO)
        return Arm64Dwc3ChildPnp(DeviceObject, Irp);
    return Arm64Dwc3FdoPnp(DeviceObject, Irp);
}

static NTSTATUS NTAPI
Arm64Dwc3DispatchPower(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PARM64_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    if (Extension->Type == ARM64_DWC3_PDO)
    {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
Arm64Dwc3DispatchOther(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PARM64_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;

    if (Extension->Type == ARM64_DWC3_PDO)
    {
        NTSTATUS Status = Irp->IoStatus.Status;

        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
Arm64Dwc3AddDevice(_In_ PDRIVER_OBJECT DriverObject, _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PARM64_DWC3_EXTENSION Extension;
    PDEVICE_OBJECT Fdo;
    NTSTATUS Status;

    Status = IoCreateDevice(DriverObject, sizeof(*Extension), NULL, FILE_DEVICE_BUS_EXTENDER,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(Status))
        return Status;
    Extension = Fdo->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Type = ARM64_DWC3_FDO;
    Extension->Self = Fdo;
    Extension->PhysicalDevice = PhysicalDeviceObject;
    Extension->LowerDevice = IoAttachDeviceToDeviceStack(Fdo, PhysicalDeviceObject);
    if (Extension->LowerDevice == NULL)
    {
        IoDeleteDevice(Fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    ULONG Index;

    UNREFERENCED_PARAMETER(RegistryPath);
    for (Index = 0; Index <= IRP_MJ_MAXIMUM_FUNCTION; ++Index)
        DriverObject->MajorFunction[Index] = Arm64Dwc3DispatchOther;
    DriverObject->MajorFunction[IRP_MJ_PNP] = Arm64Dwc3DispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = Arm64Dwc3DispatchPower;
    DriverObject->DriverExtension->AddDevice = Arm64Dwc3AddDevice;
    return STATUS_SUCCESS;
}
