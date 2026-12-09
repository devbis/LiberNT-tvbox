/*
 * PROJECT:     LiberNT SD/SDIO/eMMC Bus Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Rockchip RK3328/RK3318 DesignWare MMC clock and reset glue
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "sdbus.h"
#include "hardware.h"
#include <libernt/drivers/fdtdrv.h>

#define NDEBUG
#include <debug.h>

#define RK3328_CRU_BASE             0xFF440000ULL
#define RK3328_CRU_SIZE             0x400
#define RK3328_CRU_CLKSEL_BASE      0x100
#define RK3328_CRU_CLKGATE_BASE     0x200
#define RK3328_CRU_SOFTRST_BASE     0x300
#define RK3328_CRU_GPIO_GATE        0x240
#define RK3328_GPIO1_GATE_BIT       8
#define RK3328_GPIO1_CLOCK_ID       201
#define RK3328_GPIO1_BASE           0xFF220000ULL
#define RK3328_GPIO1_SIZE           0x100
#define RK3328_GPIO_DATA            0x00
#define RK3328_GPIO_DIRECTION       0x04
#define RK3328_GRF_BASE             0xFF100000ULL
#define RK3328_GPIO1C_IOMUX         0x018
#define RK3328_GPIO1C_PULL          0x118
#define RK3328_GPIO1C_DRIVE          0x218
#define RK3328_GPIO1C2_SHIFT        4
#define RK3328_GPIO1C2_FIELD_MASK   (3U << RK3328_GPIO1C2_SHIFT)
#define RK3328_GPIO1C2_BIT          (1U << 18)
#define RK3328_GPIO1C2_DRIVE_4MA    (1U << RK3328_GPIO1C2_SHIFT)
#define RK3328_GRF_MIN_SIZE         (RK3328_GPIO1C_DRIVE + sizeof(ULONG))

#define RK3328_CLKSEL_SDMMC         30
#define RK3328_CLKSEL_SDIO          31
#define RK3328_CLKSEL_EMMC          32
#define RK3328_CLKSEL_SDMMC_EXT     43
#define RK3328_CLKGATE_MMC          4
#define RK3328_CLKGATE_PERI         19

#define RK3328_HCLK_SDMMC           317
#define RK3328_HCLK_SDIO            318
#define RK3328_HCLK_EMMC            319
#define RK3328_HCLK_SDMMC_EXT       320
#define RK3328_SCLK_SDMMC           33
#define RK3328_SCLK_SDIO            34
#define RK3328_SCLK_EMMC            35
#define RK3328_SCLK_SDMMC_EXT       31

#define RK3328_SRST_SDMMC_EXT       104
#define RK3328_SRST_SDMMC           109
#define RK3328_SRST_SDIO            110
#define RK3328_SRST_EMMC            111

#define RK3328_CIU_CLOCK_MASK       0x03FF
#define RK3328_CIU_CLOCK_XIN24M     0x0200
#define RK3328_XIN24M_HZ            24000000UL

/*
 * Fast source for the SDIO (Wi-Fi) controller: a PLL divided down so the card
 * clock reaches the 50 MHz of SDIO high-speed mode. Like the Linux
 * dw_mmc-rockchip driver, assume the clock generator halves the CIU clock
 * before the controller sees it (RK3288_CLKGEN_DIV = 2).
 */
#define RK3328_CIU_CLOCK_CPLL       0x0000
#define RK3328_CIU_CLOCK_GPLL       0x0100
#define RK3328_CRU_CPLL_CON         0x040
#define RK3328_CRU_GPLL_CON         0x060
#define RK3328_CIU_CLKGEN_DIV       2UL
#define RK3328_SDIO_TARGET_HZ       50000000UL

typedef struct _SDBUS_RK3328_MMC_INSTANCE
{
    ULONG HclkId;
    ULONG SclkId;
    ULONG ClockSelect;
    ULONG HclkGateBit;
    ULONG CiuGateBit;
    ULONG ResetId;
    PCSTR Name;
} SDBUS_RK3328_MMC_INSTANCE, *PSDBUS_RK3328_MMC_INSTANCE;

static const SDBUS_RK3328_MMC_INSTANCE SdBusRk3328Instances[] =
{
    { RK3328_HCLK_SDMMC, RK3328_SCLK_SDMMC, RK3328_CLKSEL_SDMMC, 0, 3,
      RK3328_SRST_SDMMC, "sdmmc" },
    { RK3328_HCLK_SDIO, RK3328_SCLK_SDIO, RK3328_CLKSEL_SDIO, 1, 4,
      RK3328_SRST_SDIO, "sdio" },
    { RK3328_HCLK_EMMC, RK3328_SCLK_EMMC, RK3328_CLKSEL_EMMC, 2, 5,
      RK3328_SRST_EMMC, "emmc" },
    { RK3328_HCLK_SDMMC_EXT, RK3328_SCLK_SDMMC_EXT, RK3328_CLKSEL_SDMMC_EXT, 15, 10,
      RK3328_SRST_SDMMC_EXT, "sdmmc-ext" }
};

typedef struct _SDBUS_RK3328_EXTENSION
{
    SDBUS_HARDWARE_EXTENSION Header;
    PCFDT_DRIVER_IO Io;
    PUCHAR GpioRegisters;
    ULONG GpioRegisterLength;
    PUCHAR GrfRegisters;
    ULONG GrfRegisterLength;
    ULONG PostPowerOnDelayMs;
    BOOLEAN ResetActiveLow;
    BOOLEAN ResetReady;
} SDBUS_RK3328_EXTENSION, *PSDBUS_RK3328_EXTENSION;

static VOID
SdBusRk3328Release(_In_ PFDO_EXTENSION FdoExtension);

static NTSTATUS
SdBusRk3328PreInitializeController(_In_ PFDO_EXTENSION FdoExtension);

static NTSTATUS
SdBusRk3328PostInitializeController(_In_ PFDO_EXTENSION FdoExtension);

static const SDBUS_HARDWARE_OPS SdBusRk3328HardwareOps =
{
    SdBusRk3328Release,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    SdBusRk3328PreInitializeController,
    SdBusRk3328PostInitializeController
};

static ULONG
SdBusRk3328Cell(_In_reads_bytes_(4) const UCHAR *Bytes)
{
    return ((ULONG)Bytes[0] << 24) | ((ULONG)Bytes[1] << 16) |
           ((ULONG)Bytes[2] << 8) | Bytes[3];
}

static BOOLEAN
SdBusRk3328Query(_In_ HANDLE Key,
                 _In_z_ PCWSTR Name,
                 _Out_writes_bytes_(Size) PUCHAR Buffer,
                 _In_ ULONG Size,
                 _Out_ PULONG Length)
{
    UCHAR Storage[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 64];
    PKEY_VALUE_PARTIAL_INFORMATION Information = (PKEY_VALUE_PARTIAL_INFORMATION)Storage;
    UNICODE_STRING ValueName;
    ULONG Result;

    *Length = 0;
    RtlInitUnicodeString(&ValueName, Name);
    if (!NT_SUCCESS(ZwQueryValueKey(Key,
                                    &ValueName,
                                    KeyValuePartialInformation,
                                    Information,
                                    sizeof(Storage),
                                    &Result)) ||
        Information->DataLength > Size)
    {
        return FALSE;
    }

    if (Information->DataLength != 0)
        RtlCopyMemory(Buffer, Information->Data, Information->DataLength);
    *Length = Information->DataLength;
    return TRUE;
}

static const SDBUS_RK3328_MMC_INSTANCE *
SdBusRk3328FindInstance(_In_reads_bytes_(Length) const UCHAR *Clocks,
                        _In_ ULONG Length)
{
    ULONG Offset;
    ULONG Index;

    if (Length < 16 || (Length % 8) != 0)
        return NULL;

    /* Each RK3328 CRU clock specifier contains one phandle and one clock ID. */
    for (Offset = 0; Offset + 16 <= Length; Offset += 8)
    {
        ULONG Provider = SdBusRk3328Cell(Clocks + Offset);
        ULONG ClockId = SdBusRk3328Cell(Clocks + Offset + 4);

        for (Index = 0; Index < RTL_NUMBER_OF(SdBusRk3328Instances); ++Index)
        {
            if (ClockId == SdBusRk3328Instances[Index].HclkId)
            {
                ULONG NextProvider = SdBusRk3328Cell(Clocks + Offset + 8);
                ULONG NextClockId = SdBusRk3328Cell(Clocks + Offset + 12);

                if (Provider == NextProvider &&
                    NextClockId == SdBusRk3328Instances[Index].SclkId)
                {
                    return &SdBusRk3328Instances[Index];
                }
                return NULL;
            }
        }
    }

    return NULL;
}

static VOID
SdBusRk3328WriteMasked(_In_ PUCHAR Cru,
                       _In_ ULONG Offset,
                       _In_ USHORT Mask,
                       _In_ USHORT Value)
{
    PULONG Register = (PULONG)(Cru + Offset);

    WRITE_REGISTER_ULONG(Register, ((ULONG)Mask << 16) | (Value & Mask));
}

/* PLL output in Hz (integer or fractional mode); 0 when unreadable. */
static ULONG
SdBusRk3328PllHz(_In_ PUCHAR Cru, _In_ ULONG ConOffset)
{
    ULONG Con0 = READ_REGISTER_ULONG((PULONG)(Cru + ConOffset));
    ULONG Con1 = READ_REGISTER_ULONG((PULONG)(Cru + ConOffset + 4));
    ULONG Con2 = READ_REGISTER_ULONG((PULONG)(Cru + ConOffset + 8));
    ULONG Fb = Con0 & 0xFFF;
    ULONG Post1 = (Con0 >> 12) & 7;
    ULONG Ref = Con1 & 0x3F;
    ULONG Post2 = (Con1 >> 6) & 7;
    ULONGLONG Hz;

    DPRINT1("SdBusRk3328: PLL@0x%lx con0 %08lx con1 %08lx con2 %08lx\n", ConOffset, Con0, Con1, Con2);
    if (Fb == 0 || Post1 == 0 || Ref == 0 || Post2 == 0)
        return 0;
    Hz = (ULONGLONG)RK3328_XIN24M_HZ * Fb;
    if ((Con1 & (1U << 12)) == 0)
        Hz += ((ULONGLONG)RK3328_XIN24M_HZ * (Con2 & 0xFFFFFF)) >> 24;
    Hz /= (ULONGLONG)Ref * Post1 * Post2;
    return Hz > 0xFFFFFFFFULL ? 0 : (ULONG)Hz;
}

/*
 * Pick a PLL and divider so the card clock is as close as possible to
 * TargetHz without exceeding it. Returns the CLKSEL value and the resulting
 * controller bus clock, or FALSE to keep the 24 MHz crystal.
 */
static BOOLEAN
SdBusRk3328PickFastClock(_In_ PUCHAR Cru,
                         _In_ ULONG TargetHz,
                         _Out_ PUSHORT Select,
                         _Out_ PULONG BusHz)
{
    static const struct { ULONG Con; USHORT Mux; } Plls[] =
    {
        { RK3328_CRU_GPLL_CON, RK3328_CIU_CLOCK_GPLL },
        { RK3328_CRU_CPLL_CON, RK3328_CIU_CLOCK_CPLL },
    };
    ULONG Index;
    ULONG BestBus = 0;
    USHORT BestSelect = 0;

    for (Index = 0; Index < ARRAYSIZE(Plls); Index++)
    {
        ULONG Pll = SdBusRk3328PllHz(Cru, Plls[Index].Con);
        ULONG Div;
        ULONG Bus;

        if (Pll < 100000000UL || Pll > 2000000000UL)
            continue;
        Div = (Pll + RK3328_CIU_CLKGEN_DIV * TargetHz - 1) / (RK3328_CIU_CLKGEN_DIV * TargetHz);
        if (Div == 0 || Div > 256)
            continue;
        Bus = Pll / Div / RK3328_CIU_CLKGEN_DIV;
        DPRINT1("SdBusRk3328: PLL %lu Hz / %lu -> bus %lu Hz\n", Pll, Div, Bus);
        if (Bus > BestBus)
        {
            BestBus = Bus;
            BestSelect = (USHORT)(Plls[Index].Mux | (Div - 1));
        }
    }

    if (BestBus <= RK3328_XIN24M_HZ)
        return FALSE;
    *Select = BestSelect;
    *BusHz = BestBus;
    return TRUE;
}

static VOID
SdBusRk3328EnableGate(_In_ PUCHAR Cru, _In_ ULONG Register, _In_ ULONG Bit)
{
    /* RK3328 clock gates are active-low and use the CRU high-word mask. */
    SdBusRk3328WriteMasked(Cru, Register, (USHORT)(1U << Bit), 0);
}

static VOID
SdBusRk3328PulseReset(_In_ PUCHAR Cru, _In_ ULONG ResetId)
{
    ULONG RegisterOffset = RK3328_CRU_SOFTRST_BASE + (ResetId / 16) * sizeof(ULONG);
    USHORT Bit = (USHORT)(1U << (ResetId % 16));

    SdBusRk3328WriteMasked(Cru, RegisterOffset, Bit, Bit);
    KeStallExecutionProcessor(10);
    SdBusRk3328WriteMasked(Cru, RegisterOffset, Bit, 0);
}

static BOOLEAN
SdBusRk3328NodeCompatible(_In_ PFDT_DRIVER_TREE Tree,
                          _In_ ULONG Node,
                          _In_z_ PCSTR CompatibleName)
{
    ULONG Length;
    const VOID *Compatible;

    Compatible = FdtGetProperty(&Tree->Fdt, Node, "compatible", &Length);
    return Compatible != NULL && FdtStringListContains(Compatible, Length, CompatibleName);
}

static VOID
SdBusRk3328WriteGpioReset(_In_ PSDBUS_RK3328_EXTENSION Extension,
                          _In_ BOOLEAN Asserted)
{
    ULONG Value;
    BOOLEAN OutputHigh;

    OutputHigh = Asserted ? !Extension->ResetActiveLow : Extension->ResetActiveLow;
    Value = READ_REGISTER_ULONG((PULONG)(Extension->GpioRegisters + RK3328_GPIO_DATA));
    if (OutputHigh)
        Value |= RK3328_GPIO1C2_BIT;
    else
        Value &= ~RK3328_GPIO1C2_BIT;
    WRITE_REGISTER_ULONG((PULONG)(Extension->GpioRegisters + RK3328_GPIO_DATA), Value);
    KeMemoryBarrier();
}

static NTSTATUS
SdBusRk3328EnableGpioClock(_Inout_ PFDT_DRIVER_TREE Tree,
                           _In_ ULONG GpioNode)
{
    const UCHAR *Clocks;
    ULONG Length;
    ULONG ClockProvider;
    ULONG ClockCells;
    ULONG ClockId;
    ULONG CruSize;
    ULONG64 CruAddress;
    PUCHAR CruRegisters;

    Clocks = FdtGetProperty(&Tree->Fdt, GpioNode, "clocks", &Length);
    if (Clocks == NULL || Length != 2 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    ClockProvider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Clocks));
    if (ClockProvider == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, ClockProvider, "#clock-cells", &ClockCells) ||
        ClockCells != 1 ||
        !SdBusRk3328NodeCompatible(Tree, ClockProvider, "rockchip,rk3328-cru"))
    {
        return STATUS_NOT_SUPPORTED;
    }

    ClockId = FdtReadBigEndian32(Clocks + sizeof(ULONG));
    if (ClockId != RK3328_GPIO1_CLOCK_ID)
        return STATUS_NOT_SUPPORTED;

    CruRegisters = FdtDriverMapReg(Tree, ClockProvider, 0, &CruAddress, &CruSize);
    if (CruRegisters == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (CruAddress != RK3328_CRU_BASE || CruSize < RK3328_CRU_GPIO_GATE + sizeof(ULONG))
    {
        Tree->Io->Unmap(CruRegisters, CruSize);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    SdBusRk3328EnableGate(CruRegisters, RK3328_CRU_GPIO_GATE, RK3328_GPIO1_GATE_BIT);
    KeMemoryBarrier();
    Tree->Io->Unmap(CruRegisters, CruSize);
    return STATUS_SUCCESS;
}

static NTSTATUS
SdBusRk3328ValidateWifiReset(_In_ PFDT_DRIVER_TREE Tree,
                             _In_ ULONG PwrseqNode,
                             _Out_ PULONG GpioProvider,
                             _Out_ PBOOLEAN ResetActiveLow,
                             _Out_ PULONG PostPowerOnDelayMs)
{
    const UCHAR *ResetGpios;
    const UCHAR *Pinctrl;
    const UCHAR *RockchipPins;
    ULONG Length;
    ULONG GpioCells;
    ULONG PinController;
    ULONG GrfPhandle;
    ULONG PinGroup;
    ULONG PinConfig;
    ULONG DriveStrength;
    ULONG Flags;

    ResetGpios = FdtGetProperty(&Tree->Fdt, PwrseqNode, "reset-gpios", &Length);
    if (ResetGpios == NULL || Length != 3 * sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    *GpioProvider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(ResetGpios));
    Flags = FdtReadBigEndian32(ResetGpios + 2 * sizeof(ULONG));
    if (*GpioProvider == FDT_NO_NODE ||
        !SdBusRk3328NodeCompatible(Tree, *GpioProvider, "rockchip,gpio-bank") ||
        !FdtReadU32(&Tree->Fdt, *GpioProvider, "#gpio-cells", &GpioCells) ||
        GpioCells != 2 ||
        FdtReadBigEndian32(ResetGpios + sizeof(ULONG)) != 18 ||
        (Flags & ~1U) != 0)
    {
        return STATUS_NOT_SUPPORTED;
    }
    *ResetActiveLow = (Flags & 1) != 0;

    PinController = FdtDriverFindParentNode(Tree, *GpioProvider);
    if (PinController == FDT_NO_NODE ||
        !SdBusRk3328NodeCompatible(Tree, PinController, "rockchip,rk3328-pinctrl") ||
        !FdtReadU32(&Tree->Fdt, PinController, "rockchip,grf", &GrfPhandle) ||
        FdtDriverFindPhandle(Tree, GrfPhandle) == FDT_NO_NODE)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Pinctrl = FdtGetProperty(&Tree->Fdt, PwrseqNode, "pinctrl-0", &Length);
    if (Pinctrl == NULL || Length != sizeof(ULONG))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PinGroup = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Pinctrl));
    if (PinGroup == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    RockchipPins = FdtGetProperty(&Tree->Fdt, PinGroup, "rockchip,pins", &Length);
    if (RockchipPins == NULL || Length != 4 * sizeof(ULONG) ||
        FdtReadBigEndian32(RockchipPins) != 1 ||
        FdtReadBigEndian32(RockchipPins + sizeof(ULONG)) != 18 ||
        FdtReadBigEndian32(RockchipPins + 2 * sizeof(ULONG)) != 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    PinConfig = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(RockchipPins + 3 * sizeof(ULONG)));
    if (PinConfig == FDT_NO_NODE ||
        FdtGetProperty(&Tree->Fdt, PinConfig, "bias-disable", &Length) == NULL ||
        Length != 0 || !FdtReadU32(&Tree->Fdt, PinConfig, "drive-strength", &DriveStrength) ||
        DriveStrength != 4)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    *PostPowerOnDelayMs = 0;
    if (FdtGetProperty(&Tree->Fdt, PwrseqNode, "post-power-on-delay-ms", &Length) != NULL &&
        !FdtReadU32(&Tree->Fdt, PwrseqNode, "post-power-on-delay-ms", PostPowerOnDelayMs))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
SdBusRk3328AttachWifiPowerSequence(_In_ PFDO_EXTENSION FdoExtension)
{
    FDT_DRIVER_TREE Tree;
    PSDBUS_RK3328_EXTENSION Extension = NULL;
    const UCHAR *PwrseqProperty;
    ULONG PwrseqLength;
    ULONG PwrseqNode;
    ULONG GpioProvider;
    ULONG GpioSize;
    ULONG GrfNode;
    ULONG GrfSize;
    ULONG PinController;
    ULONG GrfPhandle;
    ULONG64 GpioAddress;
    ULONG64 GrfAddress;
    ULONG Value;
    NTSTATUS Status;

    Status = FdtDriverOpen(FdoExtension->PhysicalDevice, &Tree);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("SdBusRk3328Attach: device tree unavailable for SDIO power sequence (0x%08lx)\n",
                Status);
        return STATUS_SUCCESS;
    }

    PwrseqProperty = FdtGetProperty(&Tree.Fdt, Tree.Node, "mmc-pwrseq", &PwrseqLength);
    if (PwrseqProperty == NULL)
    {
        FdtDriverClose(&Tree);
        return STATUS_SUCCESS;
    }
    if (PwrseqLength != sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    PwrseqNode = FdtDriverFindPhandle(&Tree, FdtReadBigEndian32(PwrseqProperty));
    if (PwrseqNode == FDT_NO_NODE ||
        !SdBusRk3328NodeCompatible(&Tree, PwrseqNode, "mmc-pwrseq-simple"))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }

    Extension = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Extension), TAG_SDBUS);
    if (Extension == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Header.Ops = &SdBusRk3328HardwareOps;
    Extension->Io = Tree.Io;

    Status = SdBusRk3328ValidateWifiReset(&Tree,
                                          PwrseqNode,
                                          &GpioProvider,
                                          &Extension->ResetActiveLow,
                                          &Extension->PostPowerOnDelayMs);
    if (!NT_SUCCESS(Status))
        goto Done;

    PinController = FdtDriverFindParentNode(&Tree, GpioProvider);
    if (!FdtReadU32(&Tree.Fdt, PinController, "rockchip,grf", &GrfPhandle))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    GrfNode = FdtDriverFindPhandle(&Tree, GrfPhandle);
    Extension->GpioRegisters = FdtDriverMapReg(&Tree,
                                                GpioProvider,
                                                0,
                                                &GpioAddress,
                                                &GpioSize);
    Extension->GpioRegisterLength = GpioSize;
    Extension->GrfRegisters = FdtDriverMapReg(&Tree,
                                               GrfNode,
                                               0,
                                               &GrfAddress,
                                               &GrfSize);
    Extension->GrfRegisterLength = GrfSize;
    if (Extension->GpioRegisters == NULL || Extension->GrfRegisters == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    if (GpioAddress != RK3328_GPIO1_BASE || GpioSize < RK3328_GPIO_DIRECTION + sizeof(ULONG) ||
        GrfAddress != RK3328_GRF_BASE || GrfSize < RK3328_GRF_MIN_SIZE ||
        !SdBusRk3328NodeCompatible(&Tree, GrfNode, "rockchip,rk3328-grf"))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    Status = SdBusRk3328EnableGpioClock(&Tree, GpioProvider);
    if (!NT_SUCCESS(Status))
        goto Done;

    SdBusRk3328WriteMasked(Extension->GrfRegisters,
                           RK3328_GPIO1C_PULL,
                           RK3328_GPIO1C2_FIELD_MASK,
                           0);
    SdBusRk3328WriteMasked(Extension->GrfRegisters,
                           RK3328_GPIO1C_DRIVE,
                           RK3328_GPIO1C2_FIELD_MASK,
                           RK3328_GPIO1C2_DRIVE_4MA);
    SdBusRk3328WriteGpioReset(Extension, TRUE);
    Value = READ_REGISTER_ULONG((PULONG)(Extension->GpioRegisters + RK3328_GPIO_DIRECTION));
    WRITE_REGISTER_ULONG((PULONG)(Extension->GpioRegisters + RK3328_GPIO_DIRECTION),
                         Value | RK3328_GPIO1C2_BIT);
    SdBusRk3328WriteMasked(Extension->GrfRegisters,
                           RK3328_GPIO1C_IOMUX,
                           RK3328_GPIO1C2_FIELD_MASK,
                           0);
    KeMemoryBarrier();
    Extension->ResetReady = TRUE;
    FdoExtension->HardwareExtension = Extension;
    DPRINT1("SdBusRk3328Attach: Wi-Fi reset GPIO1C2 configured active-%s, held asserted\n",
            Extension->ResetActiveLow ? "low" : "high");
    Extension = NULL;
    Status = STATUS_SUCCESS;

Done:
    if (Extension != NULL)
    {
        if (Extension->GrfRegisters != NULL)
            Tree.Io->Unmap(Extension->GrfRegisters, Extension->GrfRegisterLength);
        if (Extension->GpioRegisters != NULL)
            Tree.Io->Unmap(Extension->GpioRegisters, Extension->GpioRegisterLength);
        ExFreePoolWithTag(Extension, TAG_SDBUS);
    }
    FdtDriverClose(&Tree);
    return Status;
}

#ifdef H96_ACTIVITY_LED
/*
 * H96 Max V11: the "working" LED on GPIO2_C7 (blue when driven high, red otherwise) shows SD card
 * activity. Every storage controller (SD card, eMMC) feeds it; the Wi-Fi SDIO controller does not.
 * Every failure just leaves the LED off.
 */
#define RK3328_GPIO2_BASE           0xFF230000ULL
#define RK3328_GPIO2_SIZE           0x100
#define RK3328_GPIO2_GATE_BIT       9
#define RK3328_LED_BIT              (1UL << 23)
#define RK3328_LED_HOLD_100NS       300000LL    /* 30 ms after the last transfer */

static PUCHAR SdBusLedGpio;
#define RK3328_LED_MAX_OWNERS       4
static PFDO_EXTENSION SdBusLedOwners[RK3328_LED_MAX_OWNERS];
static KTIMER SdBusLedTimer;
static KDPC SdBusLedDpc;
static KSPIN_LOCK SdBusLedLock;
static volatile LONG SdBusLedLit;
static BOOLEAN SdBusLedReady;

static VOID
SdBusRk3328LedSet(_In_ BOOLEAN On)
{
    KIRQL OldIrql;
    ULONG Value;

    KeAcquireSpinLock(&SdBusLedLock, &OldIrql);
    Value = READ_REGISTER_ULONG((PULONG)(SdBusLedGpio + RK3328_GPIO_DATA));
    Value = On ? (Value | RK3328_LED_BIT) : (Value & ~RK3328_LED_BIT);
    WRITE_REGISTER_ULONG((PULONG)(SdBusLedGpio + RK3328_GPIO_DATA), Value);
    KeReleaseSpinLock(&SdBusLedLock, OldIrql);
}

static VOID
NTAPI
SdBusRk3328LedDpc(_In_ PKDPC Dpc,
                  _In_opt_ PVOID Context,
                  _In_opt_ PVOID Arg1,
                  _In_opt_ PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    InterlockedExchange(&SdBusLedLit, 0);
    SdBusRk3328LedSet(FALSE);
}

static VOID
SdBusRk3328LedInit(_In_ PFDO_EXTENSION FdoExtension, _In_ PUCHAR Cru)
{
    PHYSICAL_ADDRESS Address;
    ULONG Direction;
    ULONG Index;

    if (SdBusLedReady)
    {
        for (Index = 0; Index < RK3328_LED_MAX_OWNERS; Index++)
        {
            if (SdBusLedOwners[Index] == NULL)
            {
                SdBusLedOwners[Index] = FdoExtension;
                break;
            }
        }
        return;
    }
    Address.QuadPart = RK3328_GPIO2_BASE;
    SdBusLedGpio = MmMapIoSpace(Address, RK3328_GPIO2_SIZE, MmNonCached);
    if (SdBusLedGpio == NULL)
        return;
    SdBusRk3328EnableGate(Cru, RK3328_CRU_GPIO_GATE, RK3328_GPIO2_GATE_BIT);
    KeInitializeSpinLock(&SdBusLedLock);
    KeInitializeTimer(&SdBusLedTimer);
    KeInitializeDpc(&SdBusLedDpc, SdBusRk3328LedDpc, NULL);
    Direction = READ_REGISTER_ULONG((PULONG)(SdBusLedGpio + RK3328_GPIO_DIRECTION));
    WRITE_REGISTER_ULONG((PULONG)(SdBusLedGpio + RK3328_GPIO_DIRECTION), Direction | RK3328_LED_BIT);
    SdBusRk3328LedSet(FALSE);
    SdBusLedOwners[0] = FdoExtension;
    SdBusLedReady = TRUE;
    DPRINT1("SdBusRk3328: SD activity LED on GPIO2_C7\n");
}

static VOID
SdBusRk3328LedStop(_In_ PFDO_EXTENSION FdoExtension)
{
    ULONG Index;

    if (!SdBusLedReady)
        return;
    for (Index = 0; Index < RK3328_LED_MAX_OWNERS; Index++)
    {
        if (SdBusLedOwners[Index] == FdoExtension)
            SdBusLedOwners[Index] = NULL;
    }
    KeCancelTimer(&SdBusLedTimer);
    SdBusRk3328LedSet(FALSE);
}
#endif

VOID
SdBusRk3328Activity(_In_ PFDO_EXTENSION FdoExtension)
{
#ifdef H96_ACTIVITY_LED
    LARGE_INTEGER Due;
    ULONG Index;
    BOOLEAN Owned = FALSE;

    if (!SdBusLedReady)
        return;
    for (Index = 0; Index < RK3328_LED_MAX_OWNERS; Index++)
    {
        if (SdBusLedOwners[Index] == FdoExtension)
        {
            Owned = TRUE;
            break;
        }
    }
    if (!Owned)
        return;
    if (InterlockedExchange(&SdBusLedLit, 1) == 0)
        SdBusRk3328LedSet(TRUE);
    Due.QuadPart = -RK3328_LED_HOLD_100NS;
    KeSetTimer(&SdBusLedTimer, Due, &SdBusLedDpc);
#else
    UNREFERENCED_PARAMETER(FdoExtension);
#endif
}

static VOID
SdBusRk3328Release(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_RK3328_EXTENSION Extension = FdoExtension->HardwareExtension;

#ifdef H96_ACTIVITY_LED
    SdBusRk3328LedStop(FdoExtension);
#endif
    if (Extension == NULL)
        return;
    if (Extension->ResetReady)
        SdBusRk3328WriteGpioReset(Extension, TRUE);
    if (Extension->GrfRegisters != NULL)
        Extension->Io->Unmap(Extension->GrfRegisters, Extension->GrfRegisterLength);
    if (Extension->GpioRegisters != NULL)
        Extension->Io->Unmap(Extension->GpioRegisters, Extension->GpioRegisterLength);
    FdoExtension->HardwareExtension = NULL;
    ExFreePoolWithTag(Extension, TAG_SDBUS);
}

static NTSTATUS
SdBusRk3328PreInitializeController(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_RK3328_EXTENSION Extension = FdoExtension->HardwareExtension;

    if (Extension == NULL || !Extension->ResetReady)
        return STATUS_INVALID_DEVICE_STATE;
    SdBusRk3328WriteGpioReset(Extension, TRUE);
    DPRINT1("SdBusRk3328: SDIO power sequence asserted Wi-Fi reset\n");
    return STATUS_SUCCESS;
}

static NTSTATUS
SdBusRk3328PostInitializeController(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_RK3328_EXTENSION Extension = FdoExtension->HardwareExtension;

    if (Extension == NULL || !Extension->ResetReady)
        return STATUS_INVALID_DEVICE_STATE;
    SdBusRk3328WriteGpioReset(Extension, FALSE);
    if (Extension->PostPowerOnDelayMs != 0)
    {
        LARGE_INTEGER Delay;

        Delay.QuadPart = -(LONGLONG)Extension->PostPowerOnDelayMs * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    DPRINT1("SdBusRk3328: SDIO power sequence released Wi-Fi reset, delay=%lu ms\n",
            Extension->PostPowerOnDelayMs);
    return STATUS_SUCCESS;
}

NTSTATUS
SdBusRk3328Attach(_In_ PFDO_EXTENSION FdoExtension)
{
    PHYSICAL_ADDRESS Address;
    UCHAR Value[64];
    PUCHAR Cru;
    HANDLE Key;
    ULONG Length;
    ULONG ResetId;
    ULONG BusWidth;
    ULONG BusHz;
    USHORT ClockValue;
    const SDBUS_RK3328_MMC_INSTANCE *Instance;
    NTSTATUS Status;

    FdoExtension->HostType = SdBusHostDwmmc;
    FdoExtension->DwMmcBusHz = 0;

    Status = IoOpenDeviceRegistryKey(FdoExtension->PhysicalDevice,
                                     PLUGPLAY_REGKEY_DEVICE,
                                     KEY_READ,
                                     &Key);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!SdBusRk3328Query(Key, L"clocks", Value, sizeof(Value), &Length))
    {
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Instance = SdBusRk3328FindInstance(Value, Length);
    if (Instance == NULL)
    {
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

#ifdef H96_PROTECT_EMMC
    if (Instance->HclkId == RK3328_HCLK_EMMC)
    {
        ZwClose(Key);
        DPRINT1("SdBusRk3328Attach: eMMC disabled to protect Android\n");
        return STATUS_ACCESS_DENIED;
    }
#endif

    if (!SdBusRk3328Query(Key, L"resets", Value, sizeof(Value), &Length) ||
        Length < 8 ||
        SdBusRk3328Cell(Value + 4) != Instance->ResetId)
    {
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    ResetId = SdBusRk3328Cell(Value + 4);

    FdoExtension->DwMmcFifoDepth = 0;
    if (SdBusRk3328Query(Key, L"fifo-depth", Value, sizeof(Value), &Length) && Length >= 4)
        FdoExtension->DwMmcFifoDepth = SdBusRk3328Cell(Value);
    if (FdoExtension->DwMmcFifoDepth != 0 &&
        (FdoExtension->DwMmcFifoDepth < 2 || (FdoExtension->DwMmcFifoDepth & 1)))
    {
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    BusWidth = 1;
    if (SdBusRk3328Query(Key, L"bus-width", Value, sizeof(Value), &Length) && Length >= 4)
        BusWidth = SdBusRk3328Cell(Value);
    if (BusWidth != 1 && BusWidth != 4 && BusWidth != 8)
    {
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    FdoExtension->DwMmcBusWidth = BusWidth;
    FdoExtension->NonRemovable = SdBusRk3328Query(Key,
                                                   L"non-removable",
                                                   Value,
                                                   sizeof(Value),
                                                   &Length);
    ZwClose(Key);

    Address.QuadPart = RK3328_CRU_BASE;
    Cru = MmMapIoSpace(Address, RK3328_CRU_SIZE, MmNonCached);
    if (Cru == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    /*
     * Select the documented 24 MHz crystal parent with divide-by-one. This
     * deliberately caps the first implementation at a safe standard-mode
     * source clock instead of depending on firmware-specific PLL rates.
     */
    BusHz = RK3328_XIN24M_HZ;
    ClockValue = RK3328_CIU_CLOCK_XIN24M;
    if (Instance->HclkId == RK3328_HCLK_SDIO)
    {
        USHORT Fast;
        ULONG FastHz;

        if (SdBusRk3328PickFastClock(Cru, RK3328_SDIO_TARGET_HZ, &Fast, &FastHz))
        {
            ClockValue = Fast;
            BusHz = FastHz;
        }
    }
    SdBusRk3328WriteMasked(Cru,
                           RK3328_CRU_CLKSEL_BASE + Instance->ClockSelect * sizeof(ULONG),
                           RK3328_CIU_CLOCK_MASK,
                           ClockValue);
    SdBusRk3328EnableGate(Cru,
                          RK3328_CRU_CLKGATE_BASE + RK3328_CLKGATE_MMC * sizeof(ULONG),
                          Instance->CiuGateBit);
    SdBusRk3328EnableGate(Cru,
                          RK3328_CRU_CLKGATE_BASE + RK3328_CLKGATE_PERI * sizeof(ULONG),
                          Instance->HclkGateBit);
    SdBusRk3328PulseReset(Cru, ResetId);
#ifdef H96_ACTIVITY_LED
    if (Instance->HclkId != RK3328_HCLK_SDIO)
        SdBusRk3328LedInit(FdoExtension, Cru);
#endif
    MmUnmapIoSpace(Cru, RK3328_CRU_SIZE);

    FdoExtension->DwMmcBusHz = BusHz;
    DPRINT1("SdBusRk3328Attach: RK3328 %s DesignWare MMC, %lu Hz, %lu-bit bus%s\n",
            Instance->Name,
            BusHz,
            FdoExtension->DwMmcBusWidth,
            FdoExtension->NonRemovable ? ", non-removable" : "");
    Status = SdBusRk3328AttachWifiPowerSequence(FdoExtension);
    if (!NT_SUCCESS(Status))
        DPRINT1("SdBusRk3328Attach: SDIO power sequence setup failed (0x%08lx)\n", Status);
    return Status;
}
