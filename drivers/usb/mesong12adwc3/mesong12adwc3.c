/*
 * PROJECT:     LiberNT Amlogic Meson G12A/SM1 USB Glue Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Initializes the Meson USB2 host path and exposes its DWC3 core
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include <initguid.h>
#include <wdmguid.h>
#include <libernt/drivers/fdtdrv.h>

#define NDEBUG
#include <debug.h>

#define MESON_DWC3_TAG                 '3wGM'
#define MESON_DWC3_FDO                 0x4F444D47UL
#define MESON_DWC3_PDO                 0x4F445047UL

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

typedef struct _MESON_DWC3_EXTENSION
{
    ULONG Type;
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT PhysicalDevice;
    PDEVICE_OBJECT Child;
    struct _MESON_DWC3_EXTENSION *Parent;
    BOOLEAN ChildReported;
    ULONG64 CoreBase;
    ULONG CoreSize;
    ULONG CoreInterrupt;
} MESON_DWC3_EXTENSION, *PMESON_DWC3_EXTENSION;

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
MesonRead(_In_ PUCHAR Registers, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Registers + Offset));
}

static VOID
MesonWrite(_In_ PUCHAR Registers, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset), Value);
}

static VOID
MesonUpdate(_In_ PUCHAR Registers, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Value)
{
    MesonWrite(Registers, Offset, (MesonRead(Registers, Offset) & ~Mask) | (Value & Mask));
}

static VOID
MesonDelayUs(_In_ ULONG Microseconds)
{
    KeStallExecutionProcessor(Microseconds);
}

static PUCHAR
MesonMapNodeReg(_In_ PFDT_DRIVER_TREE Tree, _In_ ULONG Node, _Out_ PULONG Size)
{
    return FdtDriverMapReg(Tree, Node, 0, NULL, Size);
}

static NTSTATUS
MesonResetPulse(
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

    Registers = MesonMapNodeReg(Tree, Provider, &Size);
    if (Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Offset = MESON_RESET_LEVEL + (ResetId / 32) * sizeof(ULONG);
    if (Offset + sizeof(ULONG) > Size)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    Mask = 1UL << (ResetId % 32);
    Value = MesonRead(Registers, Offset);
    MesonWrite(Registers, Offset, Value & ~Mask);
    MesonDelayUs(10);
    Value = MesonRead(Registers, Offset);
    MesonWrite(Registers, Offset, Value | Mask);
    Status = STATUS_SUCCESS;

Done:
    Tree->Io->Unmap(Registers, Size);
    return Status;
}

static NTSTATUS
MesonEnableUsbPowerDomain(_In_ PFDT_DRIVER_TREE Tree)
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

    Hhi = MesonMapNodeReg(Tree, HhiNode, &HhiSize);
    Ao = MesonMapNodeReg(Tree, AoNode, &AoSize);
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
    Value = MesonRead(Ao, MESON_AO_PWR_SLEEP0);
    MesonWrite(Ao, MESON_AO_PWR_SLEEP0, Value & ~(1UL << 17));
    MesonDelayUs(20);
    Value = MesonRead(Hhi, MESON_HHI_MEM_PD_REG0);
    MesonWrite(Hhi, MESON_HHI_MEM_PD_REG0, Value & ~(3UL << 30));
    MesonDelayUs(20);
    Value = MesonRead(Ao, MESON_AO_PWR_ISO0);
    MesonWrite(Ao, MESON_AO_PWR_ISO0, Value & ~(1UL << 17));
    MesonDelayUs(20);
    Status = STATUS_SUCCESS;

Done:
    if (Ao != NULL)
        Tree->Io->Unmap(Ao, AoSize);
    if (Hhi != NULL)
        Tree->Io->Unmap(Hhi, HhiSize);
    return Status;
}

static NTSTATUS
MesonEnableUsbClock(_In_ PFDT_DRIVER_TREE Tree)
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

    Hhi = MesonMapNodeReg(Tree, HhiNode, &Size);
    if (Hhi == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Size < MESON_HHI_GCLK_MPEG1 + sizeof(ULONG))
    {
        Tree->Io->Unmap(Hhi, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* CLKID_USB gates HHI_GCLK_MPEG1 bit 26 on G12A/SM1. */
    Value = MesonRead(Hhi, MESON_HHI_GCLK_MPEG1);
    MesonWrite(Hhi, MESON_HHI_GCLK_MPEG1, Value | (1UL << 26));
    MesonDelayUs(10);
    Tree->Io->Unmap(Hhi, Size);
    Status = STATUS_SUCCESS;
    return Status;
}

static VOID
MesonInitializeUsb2PhyRegisters(_In_ PUCHAR Registers)
{
    ULONG Value;

    /* Disable ACA, then configure the USB2 PHY PLL for a 24 MHz crystal. */
    MesonUpdate(Registers, MESON_USB2_PHY_R21, 1UL << 2, 0);
    Value = 20UL | (1UL << 10) | (1UL << 22) | (1UL << 24) |
            (1UL << 26) | (1UL << 27) | (1UL << 28) | (1UL << 29);
    MesonWrite(Registers, MESON_USB2_PHY_R16, Value);
    MesonWrite(Registers, MESON_USB2_PHY_R17,
               (7UL << 17) | (7UL << 20) | (2UL << 24) | (9UL << 28));
    Value = 1UL | (9UL << 2) | (0x27UL << 6) | (1UL << 14) | (7UL << 16) |
            (3UL << 19) | (1UL << 22) | (3UL << 26) | (1UL << 29) | (1UL << 31);
    MesonWrite(Registers, MESON_USB2_PHY_R18, Value);
    MesonDelayUs(100);
    MesonWrite(Registers, MESON_USB2_PHY_R16,
               20UL | (1UL << 10) | (1UL << 22) | (1UL << 24) |
               (1UL << 26) | (1UL << 27) | (1UL << 28));

    MesonWrite(Registers, MESON_USB2_PHY_R20,
               (4UL << 1) | (1UL << 4) | (15UL << 9) | (1UL << 13) | (3UL << 14));
    MesonWrite(Registers, MESON_USB2_PHY_R4, 0x000F0F0FUL | (1UL << 27));
    MesonWrite(Registers, MESON_USB2_PHY_R3, (1UL << 2) | (3UL << 4));
    MesonWrite(Registers, MESON_USB2_PHY_R14, 0);
    MesonWrite(Registers, MESON_USB2_PHY_R13, (1UL << 15) | (7UL << 16));
}

static NTSTATUS
MesonValidateUsb2PhyClock(_In_ PFDT_DRIVER_TREE Tree, _In_ ULONG PhyNode)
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
MesonInitializeUsb2Phys(_In_ PFDT_DRIVER_TREE Tree)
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
        Status = MesonValidateUsb2PhyClock(Tree, Node);
        if (!NT_SUCCESS(Status))
            return Status;

        ResetId = Index == 0 ? MESON_USB2_PHY_RESET0 : MESON_USB2_PHY_RESET1;
        Status = MesonResetPulse(Tree, Node, ResetId);
        if (!NT_SUCCESS(Status))
            return Status;
        Tree->Io->Sleep(1);

        Registers = MesonMapNodeReg(Tree, Node, &Size);
        if (Registers == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (Size < MESON_USB2_PHY_R21 + sizeof(ULONG))
        {
            Tree->Io->Unmap(Registers, Size);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        MesonInitializeUsb2PhyRegisters(Registers);
        Tree->Io->Unmap(Registers, Size);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonInitializeHostWrapper(_In_ PFDT_DRIVER_TREE Tree)
{
    ULONG Size, Index, Value;
    PUCHAR Registers = MesonMapNodeReg(Tree, Tree->Node, &Size);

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

        Value = MesonRead(Registers, Offset) | MESON_U2P_POWER_ON_RESET;
        if (Index == 1)
            Value |= MESON_U2P_ID_PULLUP | MESON_U2P_DRV_VBUS;
        Value = (Value & ~MESON_U2P_HOST_DEVICE) | MESON_U2P_HOST_DEVICE;
        MesonWrite(Registers, Offset, Value);
        MesonWrite(Registers, Offset, Value & ~MESON_U2P_POWER_ON_RESET);
    }

    MesonUpdate(Registers, MESON_USB_GLUE + MESON_USB_R1,
                MESON_USB_R1_FLADJ_MASK | MESON_USB_R1_U2_DISABLE_MASK | MESON_USB_R1_U3_DISABLE,
                (0x20UL << 19) | MESON_USB_R1_U3_DISABLE);
    MesonUpdate(Registers, MESON_USB_GLUE + MESON_USB_R5,
                MESON_USB_R5_ID_EN0 | MESON_USB_R5_ID_EN1 | MESON_USB_R5_ID_THRESHOLD,
                MESON_USB_R5_ID_EN0 | MESON_USB_R5_ID_EN1 | MESON_USB_R5_ID_THRESHOLD);
    MesonDelayUs(2);
    Tree->Io->Unmap(Registers, Size);
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonFindCoreInterrupt(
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
MesonConfigureDwc3Core(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG CoreNode,
    _Inout_ PMESON_DWC3_EXTENSION Extension)
{
    ULONG64 Base, Size64;
    ULONG Size;
    PUCHAR Core;
    NTSTATUS Status;

    if (!FdtDriverReadReg(Tree, CoreNode, 0, &Base, &Size64) ||
        Size64 < DWC3_REGISTER_SPAN || Size64 > MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Status = MesonFindCoreInterrupt(Tree, CoreNode, &Extension->CoreInterrupt);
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

    MesonUpdate(Core, DWC3_GCTL, DWC3_GCTL_PRTCAP_MASK, DWC3_GCTL_PRTCAP_HOST);
    MesonUpdate(Core, DWC3_GUSB2PHYCFG,
                DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ENBLSLPM, 0);
    MesonUpdate(Core, DWC3_GUSB3PIPECTL,
                DWC3_GUSB3PIPECTL_SUSPHY | DWC3_GUSB3PIPECTL_DEPOCHANGE, 0);
    MesonUpdate(Core, DWC3_GUCTL1, DWC3_GUCTL1_PARKMODE_DISABLE_SS,
                DWC3_GUCTL1_PARKMODE_DISABLE_SS);
    MesonUpdate(Core, DWC3_GFLADJ,
                DWC3_GFLADJ_30MHZ_MASK | DWC3_GFLADJ_30MHZ_SDBND_SEL,
                0x20UL | DWC3_GFLADJ_30MHZ_SDBND_SEL);
    DbgPrint("mesong12adwc3: DWC3 host core at %I64x, interrupt %lu\n",
             Extension->CoreBase, Extension->CoreInterrupt);
    Tree->Io->Unmap(Core, Size);
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonInitializeController(_Inout_ PMESON_DWC3_EXTENSION Extension)
{
    FDT_DRIVER_TREE Tree;
    const VOID *Compatible;
    const VOID *DrMode;
    ULONG CompatibleLength, ModeLength, CoreNode;
    NTSTATUS Status;

    Status = FdtDriverOpen(Extension->PhysicalDevice, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;

    Compatible = FdtGetProperty(&Tree.Fdt, Tree.Node, "compatible", &CompatibleLength);
    DrMode = FdtGetProperty(&Tree.Fdt, Tree.Node, "dr_mode", &ModeLength);
    if (Compatible == NULL || DrMode == NULL ||
        !FdtStringListContains(Compatible, CompatibleLength, "amlogic,meson-g12a-usb-ctrl") ||
        !FdtStringListContains(DrMode, ModeLength, "host"))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }

    CoreNode = FdtDriverFindChild(&Tree, Tree.Node, "snps,dwc3");
    if (CoreNode == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    Status = MesonEnableUsbPowerDomain(&Tree);
    if (NT_SUCCESS(Status))
        Status = MesonEnableUsbClock(&Tree);
    if (NT_SUCCESS(Status))
        Status = MesonResetPulse(&Tree, Tree.Node, MESON_USB_RESET_ID);
    if (NT_SUCCESS(Status))
        Status = MesonInitializeUsb2Phys(&Tree);
    if (NT_SUCCESS(Status))
    {
        Status = MesonInitializeHostWrapper(&Tree);
        if (NT_SUCCESS(Status))
            Status = MesonConfigureDwc3Core(&Tree, CoreNode, Extension);
    }

Done:
    FdtDriverClose(&Tree);
    return Status;
}

static NTSTATUS
MesonCopyString(_In_reads_bytes_(Size) const WCHAR *Source, _In_ SIZE_T Size, _Out_ PULONG_PTR Information)
{
    PWCHAR Copy = ExAllocatePoolWithTag(PagedPool, Size, MESON_DWC3_TAG);

    if (Copy == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Copy, Source, Size);
    *Information = (ULONG_PTR)Copy;
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonChildResources(_In_ PMESON_DWC3_EXTENSION Extension, _Out_ PULONG_PTR Information)
{
    SIZE_T Size = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors[2]);
    PCM_RESOURCE_LIST List = ExAllocatePoolZero(PagedPool, Size, MESON_DWC3_TAG);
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
MesonChildRequirements(_In_ PMESON_DWC3_EXTENSION Extension, _Out_ PULONG_PTR Information)
{
    SIZE_T Size = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List[0].Descriptors[2]);
    PIO_RESOURCE_REQUIREMENTS_LIST List = ExAllocatePoolZero(PagedPool, Size, MESON_DWC3_TAG);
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
MesonChildPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PMESON_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;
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
                    Status = MesonCopyString(Id, sizeof(Id), &Irp->IoStatus.Information);
                    break;
                }
                case BusQueryHardwareIDs:
                {
                    static const WCHAR Ids[] = L"FDT\\snps_dwc3\0";
                    Status = MesonCopyString(Ids, sizeof(Ids), &Irp->IoStatus.Information);
                    break;
                }
                case BusQueryInstanceID:
                {
                    static const WCHAR Id[] = L"0";
                    Status = MesonCopyString(Id, sizeof(Id), &Irp->IoStatus.Information);
                    break;
                }
                default:
                    break;
            }
            break;

        case IRP_MN_QUERY_DEVICE_TEXT:
            if (Stack->Parameters.QueryDeviceText.DeviceTextType == DeviceTextDescription)
            {
                static const WCHAR Text[] = L"Amlogic Meson USB xHCI host controller";
                Status = MesonCopyString(Text, sizeof(Text), &Irp->IoStatus.Information);
            }
            break;

        case IRP_MN_QUERY_RESOURCES:
            Status = Extension->Parent ? MesonChildResources(Extension->Parent, &Irp->IoStatus.Information)
                                       : STATUS_NO_SUCH_DEVICE;
            break;

        case IRP_MN_QUERY_RESOURCE_REQUIREMENTS:
            Status = Extension->Parent ? MesonChildRequirements(Extension->Parent, &Irp->IoStatus.Information)
                                       : STATUS_NO_SUCH_DEVICE;
            break;

        case IRP_MN_QUERY_BUS_INFORMATION:
        {
            PPNP_BUS_INFORMATION Information = ExAllocatePoolWithTag(PagedPool, sizeof(*Information), MESON_DWC3_TAG);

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
                PDEVICE_RELATIONS Relations = ExAllocatePoolWithTag(PagedPool, sizeof(*Relations), MESON_DWC3_TAG);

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
MesonCreateChild(_Inout_ PMESON_DWC3_EXTENSION Extension)
{
    PMESON_DWC3_EXTENSION ChildExtension;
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
    ChildExtension->Type = MESON_DWC3_PDO;
    ChildExtension->Self = Child;
    ChildExtension->Parent = Extension;
    Child->Flags &= ~DO_DEVICE_INITIALIZING;
    Extension->Child = Child;
    Extension->ChildReported = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonFdoPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PMESON_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status))
                Status = MesonInitializeController(Extension);
            if (NT_SUCCESS(Status))
                Status = MesonCreateChild(Extension);
            if (NT_SUCCESS(Status))
                IoInvalidateDeviceRelations(Extension->PhysicalDevice, BusRelations);
            else
                DbgPrint("mesong12adwc3: start failed %lx\n", Status);
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (Stack->Parameters.QueryDeviceRelations.Type == BusRelations)
            {
                PDEVICE_RELATIONS Previous = (PDEVICE_RELATIONS)Irp->IoStatus.Information;
                ULONG Count = Previous ? Previous->Count : 0;
                ULONG Extra = Extension->Child != NULL && Extension->ChildReported ? 1 : 0;
                SIZE_T Size = FIELD_OFFSET(DEVICE_RELATIONS, Objects[Count + Extra + 1]);
                PDEVICE_RELATIONS Relations = ExAllocatePoolWithTag(PagedPool, Size, MESON_DWC3_TAG);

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
                PMESON_DWC3_EXTENSION ChildExtension = Extension->Child->DeviceExtension;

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
MesonDispatchPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PMESON_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;

    if (Extension->Type == MESON_DWC3_PDO)
        return MesonChildPnp(DeviceObject, Irp);
    return MesonFdoPnp(DeviceObject, Irp);
}

static NTSTATUS NTAPI
MesonDispatchPower(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PMESON_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    if (Extension->Type == MESON_DWC3_PDO)
    {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
MesonDispatchOther(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PMESON_DWC3_EXTENSION Extension = DeviceObject->DeviceExtension;

    if (Extension->Type == MESON_DWC3_PDO)
    {
        NTSTATUS Status = Irp->IoStatus.Status;

        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
MesonAddDevice(_In_ PDRIVER_OBJECT DriverObject, _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PMESON_DWC3_EXTENSION Extension;
    PDEVICE_OBJECT Fdo;
    NTSTATUS Status;

    Status = IoCreateDevice(DriverObject, sizeof(*Extension), NULL, FILE_DEVICE_BUS_EXTENDER,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(Status))
        return Status;
    Extension = Fdo->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Type = MESON_DWC3_FDO;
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
        DriverObject->MajorFunction[Index] = MesonDispatchOther;
    DriverObject->MajorFunction[IRP_MJ_PNP] = MesonDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = MesonDispatchPower;
    DriverObject->DriverExtension->AddDevice = MesonAddDevice;
    return STATUS_SUCCESS;
}
