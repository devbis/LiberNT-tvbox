/*
 * PROJECT:     LiberNT SD/SDIO/eMMC Bus Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Rockchip RK3328/RK3318 DesignWare MMC clock and reset glue
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "sdbus.h"
#include "hardware.h"

#define NDEBUG
#include <debug.h>

#define RK3328_CRU_BASE             0xFF440000ULL
#define RK3328_CRU_SIZE             0x400
#define RK3328_CRU_CLKSEL_BASE      0x100
#define RK3328_CRU_CLKGATE_BASE     0x200
#define RK3328_CRU_SOFTRST_BASE     0x300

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
    MmUnmapIoSpace(Cru, RK3328_CRU_SIZE);

    FdoExtension->DwMmcBusHz = BusHz;
    DPRINT1("SdBusRk3328Attach: RK3328 %s DesignWare MMC, %lu Hz, %lu-bit bus%s\n",
            Instance->Name,
            BusHz,
            FdoExtension->DwMmcBusWidth,
            FdoExtension->NonRemovable ? ", non-removable" : "");
    return STATUS_SUCCESS;
}
