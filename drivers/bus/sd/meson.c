/*
 * PROJECT:     LiberNT SD/SDIO/eMMC Bus Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Amlogic Meson AXG/SM1 SD/eMMC host controller backend
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "meson.h"
#include "hardware.h"
#include <libernt/drivers/fdtdrv.h>

#define NDEBUG
#include <debug.h>

#define MESON_CLOCK                     0x000
#define MESON_CLOCK_DIV_MASK            0x0000003FUL
#define MESON_CLOCK_SOURCE_MASK         0x000000C0UL
#define MESON_CLOCK_CORE_PHASE_MASK     0x00000300UL
#define MESON_CLOCK_TX_PHASE_MASK       0x00000C00UL
#define MESON_CLOCK_RX_PHASE_MASK       0x00003000UL
#define MESON_CLOCK_ALWAYS_ON           (1UL << 28)
#define MESON_CLOCK_CARD_IRQ_SLEEP      (1UL << 29)
#define MESON_CLOCK_SOURCE_CLKIN0       0UL
#define MESON_CLOCK_SOURCE_CLKIN1       1UL
#define MESON_FCLK_DIV2_HZ              1000000000UL
#define MESON_HIGH_SPEED_MIN_HZ         50000000UL
#define MESON_CLOCK_PHASE_180           2UL
#define MESON_HHI_GCLK_MPEG0            0x140
#define MESON_HHI_SD_EMMC_CLK_CNTL      0x264
#define MESON_HHI_NAND_CLK_CNTL         0x25C

#define MESON_CLOCK_ID_SD_EMMC_A        33UL
#define MESON_CLOCK_ID_SD_EMMC_B        34UL
#define MESON_CLOCK_ID_SD_EMMC_C        35UL
#define MESON_CLOCK_ID_SD_EMMC_A_CLK0   60UL
#define MESON_CLOCK_ID_SD_EMMC_B_CLK0   61UL
#define MESON_CLOCK_ID_SD_EMMC_C_CLK0   62UL
#define MESON_RESET_LEVEL_OFFSET        0x7C

#define MESON_SC2_CLOCK_ID_SD_EMMC_A       0x111UL
#define MESON_SC2_CLOCK_ID_SD_EMMC_B       0x112UL
#define MESON_SC2_CLOCK_ID_SD_EMMC_A_CLK0  0xDCUL
#define MESON_SC2_CLOCK_ID_SD_EMMC_B_CLK0  0xDFUL
#define MESON_SC2_SYS_CLK_EN0              0x044
/* The vendor device tree names 0x164, the Ethernet clock; the vendor clock driver sets the rate here */
#define MESON_SC2_SD_EMMC_CLK_CTRL         0x16C
#define MESON_SC2_PWM_CLK_EF_CTRL          0x188
#define MESON_SC2_PWM_E_GATE               (1UL << 8)
#define MESON_SC2_PWM_E_MUX_MASK           (0x3UL << 9)
#define MESON_SC2_PWM_E_DIVIDER_MASK       0xFFUL

#define MESON_START                     0x040
#define MESON_START_DESC_BUSY           (1UL << 1)

#define MESON_CONFIG                    0x044
#define MESON_CONFIG_BUS_WIDTH_MASK     0x00000003UL
#define MESON_CONFIG_BUS_WIDTH_1        0UL
#define MESON_CONFIG_BUS_WIDTH_4        1UL
#define MESON_CONFIG_BUS_WIDTH_8        2UL
#define MESON_CONFIG_BLOCK_LENGTH_MASK  0x000000F0UL
#define MESON_WIFI_CLOCK_SETTLE_MS      10UL
#define MESON_WIFI_RESET_RELEASE_MS     20UL
#define MESON_CONFIG_RESPONSE_TIMEOUT   0x00000F00UL
#define MESON_CONFIG_COMMAND_GAP        0x0000F000UL
#define MESON_CONFIG_STOP_CLOCK         (1UL << 22)
#define MESON_CONFIG_ERROR_ABORT        (1UL << 27)

#define MESON_STATUS                    0x048
#define MESON_STATUS_BUSY               (1UL << 31)
#define MESON_STATUS_DESC_BUSY          (1UL << 30)

#define MESON_IRQ_ENABLE                0x04C
#define MESON_IRQ_RX_ERROR_MASK         0x000000FFUL
#define MESON_IRQ_TX_ERROR              (1UL << 8)
#define MESON_IRQ_DESC_ERROR            (1UL << 9)
#define MESON_IRQ_RESP_ERROR            (1UL << 10)
#define MESON_IRQ_RESP_TIMEOUT          (1UL << 11)
#define MESON_IRQ_DESC_TIMEOUT          (1UL << 12)
#define MESON_IRQ_END_OF_CHAIN          (1UL << 13)
#define MESON_IRQ_RESP_STATUS           (1UL << 14)
#define MESON_IRQ_CARD                  (1UL << 15)
#define MESON_IRQ_ERROR_MASK            (MESON_IRQ_RX_ERROR_MASK | MESON_IRQ_TX_ERROR | \
                                         MESON_IRQ_DESC_ERROR | MESON_IRQ_RESP_ERROR)
#define MESON_IRQ_TIMEOUT_MASK          (MESON_IRQ_RESP_TIMEOUT | MESON_IRQ_DESC_TIMEOUT)
#define MESON_IRQ_ALL                   (MESON_IRQ_ERROR_MASK | MESON_IRQ_TIMEOUT_MASK | \
                                         MESON_IRQ_END_OF_CHAIN | MESON_IRQ_RESP_STATUS)

#define MESON_CMD_CONFIG                0x050
#define MESON_CMD_ARGUMENT              0x054
#define MESON_CMD_DATA                  0x058
#define MESON_CMD_RESPONSE              0x05C
#define MESON_CMD_RESPONSE1             0x060
#define MESON_CMD_RESPONSE2             0x064
#define MESON_CMD_RESPONSE3             0x068

#define MESON_CMD_CFG_LENGTH_MASK       0x000001FFUL
#define MESON_CMD_CFG_BLOCK_MODE        (1UL << 9)
#define MESON_CMD_CFG_R1B               (1UL << 10)
#define MESON_CMD_CFG_END_OF_CHAIN      (1UL << 11)
#define MESON_CMD_CFG_TIMEOUT_MASK      0x0000F000UL
#define MESON_CMD_CFG_NO_RESPONSE       (1UL << 16)
#define MESON_CMD_CFG_DATA_IO           (1UL << 18)
#define MESON_CMD_CFG_DATA_WRITE        (1UL << 19)
#define MESON_CMD_CFG_RESPONSE_NO_CRC   (1UL << 20)
#define MESON_CMD_CFG_RESPONSE_128      (1UL << 21)
#define MESON_CMD_CFG_RESPONSE_PRESENT  (1UL << 22)
#define MESON_CMD_CFG_COMMAND_SHIFT     24
#define MESON_CMD_DATA_ADDRESS_MASK     0xFFFFFFFCUL
#define MESON_CMD_CFG_OWNER             (1UL << 31)

#define MESON_XTAL_CLOCK_HZ             24000000UL
#define MESON_BOUNCE_BUFFER_SIZE        (1024UL * 1024)
#define MESON_DESCRIPTOR_BUFFER_SIZE    PAGE_SIZE
#define MESON_CMD_CFG_NO_CMD            (1UL << 17)
#define MESON_START_DESC_ADDRESS_MASK   0xFFFFFFFCUL

typedef struct _MESON_DESCRIPTOR
{
    ULONG CommandConfig;
    ULONG CommandArgument;
    ULONG CommandData;
    ULONG CommandResponse;
} MESON_DESCRIPTOR, *PMESON_DESCRIPTOR;
#define MESON_MAX_BLOCKS_PER_COMMAND    511UL
#define MESON_COMMAND_TIMEOUT_MS        1024UL
#define MESON_DATA_TIMEOUT_MS           4096UL
#define MESON_POLL_INTERVAL_US          10UL

#define MESON_CARD_DETECT_POLL_MS       250L
#define MESON_PWM_A                     0x00
#define MESON_PWM_MISC_AB               0x08
#define MESON_PWM_COUNT_MASK            0x0000FFFFUL
#define MESON_PWM_A_ENABLE              (1UL << 0)
#define MESON_PWM_A_CLOCK_SELECT_MASK   (0x3UL << 4)
#define MESON_PWM_A_CLOCK_DIVIDER_MASK  (0x7FUL << 8)
#define MESON_PWM_A_CLOCK_ENABLE        (1UL << 15)
#define MESON_G12A_GPIOX_FIRST           65UL
#define MESON_G12A_GPIOX_COUNT           20UL
#define MESON_G12A_BOOT_FIRST            25UL
#define MESON_G12A_EMMC_D0_FIRST         MESON_G12A_BOOT_FIRST
#define MESON_G12A_EMMC_CLK_PIN          (MESON_G12A_BOOT_FIRST + 8)
#define MESON_G12A_EMMC_CMD_PIN          (MESON_G12A_BOOT_FIRST + 10)
#define MESON_G12A_EMMC_DS_PIN           (MESON_G12A_BOOT_FIRST + 13)
#define MESON_G12A_EMMC_FUNCTION         1UL
#define MESON_PWM_E_GPIOX                16UL
#define MESON_G12A_PWM_E_FUNCTION        1UL
#define MESON_G12A_SDIO_FUNCTION         1UL
#define MESON_G12A_GPIO_FUNCTION         0UL

typedef struct _MESON_G12A_GPIO_BANK MESON_G12A_GPIO_BANK, *PMESON_G12A_GPIO_BANK;

typedef struct _MESON_PIN_LAYOUT
{
    PCSTR Compatible;
    const MESON_G12A_GPIO_BANK *Banks;
    ULONG BankCount;
    ULONG GpioxFirst;
    PCSTR SdioGroups[6];
    BOOLEAN SdioPullUp;
    BOOLEAN SingleGpioRegion;
    LONG InputFromOutput;
    ULONG PwmClockOffset;
} MESON_PIN_LAYOUT, *PMESON_PIN_LAYOUT;

typedef struct _SDBUS_MESON_EXTENSION
{
    SDBUS_HARDWARE_EXTENSION Header;
    ULONG BusWidth;
    ULONG ClockHz;
    ULONG MaxFrequencyHz;
    BOOLEAN HighSpeedCapable;
    ULONG CurrentClockSource;
    ULONG CurrentDivider;
    PDMA_ADAPTER DmaAdapter;
    ULONG DmaMapRegisters;
    PVOID BounceBuffer;
    PHYSICAL_ADDRESS BounceLogical;
    ULONG BounceBufferLength;
    PMESON_DESCRIPTOR Descriptors;
    PHYSICAL_ADDRESS DescriptorsLogical;
    PVOID ClockRegisters;
    ULONG ClockRegisterLength;
    ULONG CoreClockGateOffset;
    ULONG CoreClockGateMask;
    ULONG InputClockGateOffset;
    ULONG InputClockGateMask;
    ULONG InputClockMuxMask;
    ULONG InputClockMuxShift;
    ULONG InputClockDividerMask;
    ULONG InputClockDividerShift;
    ULONG InputClockDivider;
    PVOID ResetRegisters;
    ULONG ResetRegisterLength;
    ULONG ResetId;
    BOOLEAN WifiPowerSequencePresent;
    BOOLEAN WifiPowerSequenceStarted;
    BOOLEAN WifiResetActiveLow;
    BOOLEAN WifiClockPresent;
    ULONG WifiResetPin;
    BOOLEAN EmmcResetSequencePresent;
    BOOLEAN EmmcResetActiveLow;
    ULONG EmmcResetPin;
    ULONG WifiClockSourceHz;
    ULONG WifiClockPeriodNs;
    const MESON_PIN_LAYOUT *Pins;
    PVOID GpioRegisters;
    ULONG GpioRegisterLength;
    PVOID PullRegisters;
    ULONG PullRegisterLength;
    PVOID PullEnableRegisters;
    ULONG PullEnableRegisterLength;
    PVOID MuxRegisters;
    ULONG MuxRegisterLength;
    PVOID DriveStrengthRegisters;
    ULONG DriveStrengthRegisterLength;
    PVOID WifiPwmRegisters;
    ULONG WifiPwmRegisterLength;
    PFDO_EXTENSION Fdo;
    BOOLEAN CardDetectPresent;
    BOOLEAN CardDetectActiveLow;
    ULONG CardDetectPin;
    BOOLEAN CardDetectPollRunning;
    BOOLEAN CardDetectLastPresent;
    BOOLEAN CardDetectCandidate;
    KTIMER CardDetectTimer;
    KDPC CardDetectPollDpc;
} SDBUS_MESON_EXTENSION, *PSDBUS_MESON_EXTENSION;

static ULONG
MesonRead(_In_ PFDO_EXTENSION FdoExtension, _In_ ULONG Register)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)FdoExtension->RegisterBase + Register));
}

static VOID
MesonWrite(_In_ PFDO_EXTENSION FdoExtension, _In_ ULONG Register, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)FdoExtension->RegisterBase + Register), Value);
}

static PSDBUS_MESON_EXTENSION
MesonGetExtension(_In_ PFDO_EXTENSION FdoExtension)
{
    return (PSDBUS_MESON_EXTENSION)FdoExtension->HardwareExtension;
}

static BOOLEAN
MesonQueryProperty(
    _In_ HANDLE Key,
    _In_z_ PCWSTR Name,
    _Out_writes_bytes_(Size) PUCHAR Buffer,
    _In_ ULONG Size,
    _Out_ PULONG Length)
{
    UCHAR Storage[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 64];
    PKEY_VALUE_PARTIAL_INFORMATION Information = (PKEY_VALUE_PARTIAL_INFORMATION)Storage;
    UNICODE_STRING ValueName;
    ULONG ResultLength;

    *Length = 0;
    RtlInitUnicodeString(&ValueName, Name);
    if (!NT_SUCCESS(ZwQueryValueKey(Key,
                                    &ValueName,
                                    KeyValuePartialInformation,
                                    Information,
                                    sizeof(Storage),
                                    &ResultLength)) ||
        Information->DataLength > Size)
    {
        return FALSE;
    }

    if (Information->DataLength != 0)
    {
        RtlCopyMemory(Buffer, Information->Data, Information->DataLength);
    }
    *Length = Information->DataLength;
    return TRUE;
}

static ULONG
MesonReadBe32(_In_reads_bytes_(4) const UCHAR *Value)
{
    return ((ULONG)Value[0] << 24) |
           ((ULONG)Value[1] << 16) |
           ((ULONG)Value[2] << 8) |
           Value[3];
}

static NTSTATUS
MesonMapClockProvider(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Phandle,
    _Out_ PSDBUS_MESON_EXTENSION Extension)
{
    ULONG Provider, Parent, Length, CoreClockId, InputClockId;
    ULONG ParentClockPhandle, ParentClockNode, ParentClockHz, InputClockDivider;
    ULONG64 Address, Size;
    const VOID *Compatible;
    const UCHAR *Clocks, *ParentClocks;
    BOOLEAN Sc2;

    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Compatible = FdtGetProperty(&Tree->Fdt, Provider, "compatible", &Length);
    Sc2 = Compatible != NULL && FdtStringListContains(Compatible, Length, "amlogic,sc2-clkc");
    if (Compatible == NULL ||
        (!Sc2 &&
         !FdtStringListContains(Compatible, Length, "amlogic,sm1-clkc") &&
         !FdtStringListContains(Compatible, Length, "amlogic,g12a-clkc")))
    {
        return STATUS_NOT_SUPPORTED;
    }

    Parent = Sc2 ? Provider : FdtDriverFindParentNode(Tree, Provider);
    if (Parent == FDT_NO_NODE || !FdtDriverReadReg(Tree, Parent, 0, &Address, &Size) || Size < 0x268)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Extension->ClockRegisters = MmMapIoSpace((PHYSICAL_ADDRESS){ .QuadPart = Address },
                                              (ULONG)Size,
                                              MmNonCached);
    if (Extension->ClockRegisters == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Extension->ClockRegisterLength = (ULONG)Size;

    Clocks = FdtGetProperty(&Tree->Fdt, Tree->Node, "clocks", &Length);
    if (Clocks == NULL || Length < 16)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    CoreClockId = FdtReadBigEndian32(Clocks + sizeof(ULONG));
    InputClockId = FdtReadBigEndian32(Clocks + 3 * sizeof(ULONG));
    if (Sc2)
    {
        if (CoreClockId == MESON_SC2_CLOCK_ID_SD_EMMC_A && InputClockId == MESON_SC2_CLOCK_ID_SD_EMMC_A_CLK0)
        {
            Extension->CoreClockGateMask = 1UL << 24;
            Extension->InputClockDividerShift = 0;
        }
        else if (CoreClockId == MESON_SC2_CLOCK_ID_SD_EMMC_B && InputClockId == MESON_SC2_CLOCK_ID_SD_EMMC_B_CLK0)
        {
            Extension->CoreClockGateMask = 1UL << 25;
            Extension->InputClockDividerShift = 16;
        }
        else
        {
            return STATUS_NOT_SUPPORTED;
        }
        Extension->CoreClockGateOffset = MESON_SC2_SYS_CLK_EN0;
        Extension->InputClockGateOffset = MESON_SC2_SD_EMMC_CLK_CTRL;
        Extension->InputClockGateMask = 1UL << (Extension->InputClockDividerShift + 7);
        Extension->InputClockMuxShift = Extension->InputClockDividerShift + 9;
        Extension->InputClockMuxMask = 0x7UL << Extension->InputClockMuxShift;
        Extension->InputClockDividerMask = 0x7FUL << Extension->InputClockDividerShift;
        goto MapParentClock;
    }

    switch (CoreClockId)
    {
        case MESON_CLOCK_ID_SD_EMMC_A:
            Extension->CoreClockGateOffset = MESON_HHI_GCLK_MPEG0;
            Extension->CoreClockGateMask = 1UL << 4;
            break;
        case MESON_CLOCK_ID_SD_EMMC_B:
            Extension->CoreClockGateOffset = MESON_HHI_GCLK_MPEG0;
            Extension->CoreClockGateMask = 1UL << 25;
            break;
        case MESON_CLOCK_ID_SD_EMMC_C:
            Extension->CoreClockGateOffset = MESON_HHI_GCLK_MPEG0;
            Extension->CoreClockGateMask = 1UL << 26;
            break;
        default:
            return STATUS_NOT_SUPPORTED;
    }

    switch (InputClockId)
    {
        case MESON_CLOCK_ID_SD_EMMC_A_CLK0:
            Extension->InputClockGateOffset = MESON_HHI_SD_EMMC_CLK_CNTL;
            Extension->InputClockGateMask = 1UL << 7;
            Extension->InputClockMuxMask = 0x7UL << 9;
            Extension->InputClockMuxShift = 9;
            Extension->InputClockDividerMask = 0x7FUL;
            Extension->InputClockDividerShift = 0;
            break;
        case MESON_CLOCK_ID_SD_EMMC_B_CLK0:
            Extension->InputClockGateOffset = MESON_HHI_SD_EMMC_CLK_CNTL;
            Extension->InputClockGateMask = 1UL << 23;
            Extension->InputClockMuxMask = 0x7UL << 25;
            Extension->InputClockMuxShift = 25;
            Extension->InputClockDividerMask = 0x7FUL << 16;
            Extension->InputClockDividerShift = 16;
            break;
        case MESON_CLOCK_ID_SD_EMMC_C_CLK0:
            Extension->InputClockGateOffset = MESON_HHI_NAND_CLK_CNTL;
            Extension->InputClockGateMask = 1UL << 7;
            Extension->InputClockMuxMask = 0x7UL << 9;
            Extension->InputClockMuxShift = 9;
            Extension->InputClockDividerMask = 0x7FUL;
            Extension->InputClockDividerShift = 0;
            break;
        default:
            return STATUS_NOT_SUPPORTED;
    }

MapParentClock:
    if (Extension->InputClockGateOffset + sizeof(ULONG) > Extension->ClockRegisterLength)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    ParentClocks = FdtGetProperty(&Tree->Fdt, Provider, "clocks", &Length);
    if (ParentClocks == NULL || Length < sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    ParentClockPhandle = FdtReadBigEndian32(ParentClocks);
    ParentClockNode = FdtDriverFindPhandle(Tree, ParentClockPhandle);
    Compatible = ParentClockNode == FDT_NO_NODE ? NULL :
                 FdtGetProperty(&Tree->Fdt, ParentClockNode, "compatible", &Length);
    if (ParentClockNode == FDT_NO_NODE || Compatible == NULL ||
        !FdtStringListContains(Compatible, Length, "fixed-clock") ||
        !FdtReadU32(&Tree->Fdt, ParentClockNode, "clock-frequency", &ParentClockHz) ||
        ParentClockHz == 0 || Extension->ClockHz == 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    InputClockDivider = (ParentClockHz + Extension->ClockHz - 1) / Extension->ClockHz;
    if (InputClockDivider == 0 || InputClockDivider > 128)
    {
        return STATUS_NOT_SUPPORTED;
    }
    Extension->InputClockDivider = InputClockDivider - 1;
    Extension->ClockHz = ParentClockHz / InputClockDivider;
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonMapResetProvider(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Phandle,
    _In_ ULONG ResetId,
    _Out_ PSDBUS_MESON_EXTENSION Extension)
{
    ULONG Provider, Length;
    ULONG64 Address, Size;
    const VOID *Compatible;

    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Compatible = FdtGetProperty(&Tree->Fdt, Provider, "compatible", &Length);
    if (Compatible == NULL ||
        (!FdtStringListContains(Compatible, Length, "amlogic,meson-axg-reset") &&
         !FdtStringListContains(Compatible, Length, "amlogic,meson-gxbb-reset")))
    {
        return STATUS_NOT_SUPPORTED;
    }
    if (ResetId >= 8 * 32)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (!FdtDriverReadReg(Tree, Provider, 0, &Address, &Size) ||
        Size < MESON_RESET_LEVEL_OFFSET + ((ResetId / 32) * sizeof(ULONG)) + sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Extension->ResetRegisters = MmMapIoSpace((PHYSICAL_ADDRESS){ .QuadPart = Address },
                                              (ULONG)Size,
                                              MmNonCached);
    if (Extension->ResetRegisters == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Extension->ResetRegisterLength = (ULONG)Size;
    Extension->ResetId = ResetId;
    return STATUS_SUCCESS;
}

struct _MESON_G12A_GPIO_BANK
{
    ULONG FirstPin;
    ULONG PinCount;
    ULONG PullEnableRegister;
    ULONG PullRegister;
    ULONG DirectionRegister;
    ULONG OutputRegister;
    ULONG PinMuxRegister;
    ULONG DriveStrengthRegister;
};

static const MESON_G12A_GPIO_BANK MesonG12aGpioBanks[] =
{
    { 0, 16, 4, 4, 12, 13, 6, 5 },
    { 16, 9, 3, 3, 9, 10, 11, 4 },
    { 25, 16, 0, 0, 0, 1, 0, 0 },
    { 41, 8, 1, 1, 3, 4, 9, 1 },
    { 49, 16, 5, 5, 16, 17, 13, 6 },
    { MESON_G12A_GPIOX_FIRST, MESON_G12A_GPIOX_COUNT, 2, 2, 6, 7, 3, 2 }
};

/* TODO: GPIOA_14/15 and GPIO_TEST_N, whose registers do not start at bit 0 */
static const MESON_G12A_GPIO_BANK MesonSc2GpioBanks[] =
{
    { 2, 16, 0x63, 0x64, 0x62, 0x61, 0x00, 0x67 },
    { 18, 8, 0x53, 0x54, 0x52, 0x51, 0x09, 0x57 },
    { 26, 3, 0x43, 0x44, 0x42, 0x41, 0x12, 0x47 },
    { 29, 12, 0x33, 0x34, 0x32, 0x31, 0x10, 0x37 },
    { 41, 9, 0x23, 0x24, 0x22, 0x21, 0x0B, 0x27 },
    { 50, 20, 0x13, 0x14, 0x12, 0x11, 0x03, 0x17 },
    { 70, 16, 0x03, 0x04, 0x02, 0x01, 0x06, 0x07 }
};

static const MESON_PIN_LAYOUT MesonPinLayouts[] =
{
    {
        "amlogic,meson-g12a-periphs-pinctrl", MesonG12aGpioBanks, RTL_NUMBER_OF(MesonG12aGpioBanks), MESON_G12A_GPIOX_FIRST,
        { "sdio_d0", "sdio_d1", "sdio_d2", "sdio_d3", "sdio_clk", "sdio_cmd" }, TRUE, FALSE, 1, 0
    },
    {
        "amlogic,meson-sc2-periphs-pinctrl", MesonSc2GpioBanks, RTL_NUMBER_OF(MesonSc2GpioBanks), 50,
        { "sdio_d0_x", "sdio_d1_x", "sdio_d2_x", "sdio_d3_x", "sdio_clk_x", "sdio_cmd_x" }, FALSE, TRUE, -1, MESON_SC2_PWM_CLK_EF_CTRL
    }
};

static const MESON_G12A_GPIO_BANK *
MesonFindG12aGpioBank(_In_ PSDBUS_MESON_EXTENSION Extension, _In_ ULONG Pin);

static NTSTATUS
MesonSelectPinLayout(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG GpioProvider,
    _Inout_ PSDBUS_MESON_EXTENSION Extension);

static BOOLEAN
MesonStringEquals(
    _In_reads_bytes_(Length) const CHAR *Value,
    _In_ ULONG Length,
    _In_z_ PCSTR Expected)
{
    SIZE_T ExpectedLength = strlen(Expected);

    return Length == ExpectedLength && memcmp(Value, Expected, Length) == 0;
}

static BOOLEAN
MesonNodeUsesPinGroup(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_z_ PCSTR FunctionName,
    _In_z_ PCSTR GroupName)
{
    const UCHAR *Pinctrl, *Function, *Groups;
    ULONG Length, FunctionLength, GroupsLength, NodeIndex, GroupNode, Child, Cursor, EntryLength;

    Pinctrl = FdtGetProperty(&Tree->Fdt, Node, "pinctrl-0", &Length);
    if (Pinctrl == NULL || Length == 0 || Length % sizeof(ULONG) != 0)
    {
        return FALSE;
    }

    for (NodeIndex = 0; NodeIndex < Length; NodeIndex += sizeof(ULONG))
    {
        GroupNode = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Pinctrl + NodeIndex));
        if (GroupNode == FDT_NO_NODE)
        {
            return FALSE;
        }
        for (Child = FdtFirstChild(&Tree->Fdt, GroupNode);
             Child != FDT_NO_NODE;
             Child = FdtNextSibling(&Tree->Fdt, Child))
        {
            Function = FdtGetProperty(&Tree->Fdt, Child, "function", &FunctionLength);
            Groups = FdtGetProperty(&Tree->Fdt, Child, "groups", &GroupsLength);
            if (Function == NULL || Groups == NULL ||
                !FdtStringListContains(Function, FunctionLength, FunctionName))
            {
                continue;
            }

            Cursor = 0;
            for (;;)
            {
                const CHAR *Group;

                Group = FdtNextString(Groups, GroupsLength, &Cursor, &EntryLength);
                if (Group == NULL)
                {
                    break;
                }
                if (MesonStringEquals(Group, EntryLength, GroupName))
                {
                    return TRUE;
                }
            }
        }
    }
    return FALSE;
}

static NTSTATUS
MesonMapRegisterIndex(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index,
    _Out_ PVOID *Registers,
    _Out_ PULONG RegisterLength)
{
    ULONG64 Address, Size;

    *Registers = NULL;
    *RegisterLength = 0;
    if (!FdtDriverReadReg(Tree, Node, Index, &Address, &Size) ||
        Size < sizeof(ULONG) || Size > MAXULONG)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    *Registers = MmMapIoSpace((PHYSICAL_ADDRESS){ .QuadPart = Address },
                              (ULONG)Size,
                              MmNonCached);
    if (*Registers == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *RegisterLength = (ULONG)Size;
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonMapNamedRegister(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_z_ PCSTR Name,
    _Out_ PVOID *Registers,
    _Out_ PULONG RegisterLength)
{
    ULONG Index = FdtDriverFindRegIndex(Tree, Node, Name);

    if (Index == MAXULONG)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return MesonMapRegisterIndex(Tree, Node, Index, Registers, RegisterLength);
}

static VOID
MesonUnmapGpioRegisters(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    if (Extension->GpioRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->GpioRegisters, Extension->GpioRegisterLength);
        Extension->GpioRegisters = NULL;
    }
    if (Extension->PullRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->PullRegisters, Extension->PullRegisterLength);
        Extension->PullRegisters = NULL;
    }
    if (Extension->PullEnableRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->PullEnableRegisters, Extension->PullEnableRegisterLength);
        Extension->PullEnableRegisters = NULL;
    }
    if (Extension->MuxRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->MuxRegisters, Extension->MuxRegisterLength);
        Extension->MuxRegisters = NULL;
    }
    if (Extension->DriveStrengthRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->DriveStrengthRegisters,
                       Extension->DriveStrengthRegisterLength);
        Extension->DriveStrengthRegisters = NULL;
    }
    if (Extension->WifiPwmRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->WifiPwmRegisters, Extension->WifiPwmRegisterLength);
        Extension->WifiPwmRegisters = NULL;
    }
}

static NTSTATUS
MesonParseSdioPinConfiguration(_In_ PFDT_DRIVER_TREE Tree, _In_ const MESON_PIN_LAYOUT *Pins)
{
    const UCHAR *Pinctrl, *Groups, *Function;
    ULONG Length, GroupLength, FunctionLength, Cursor, Seen = 0;
    ULONG NodeIndex, GroupNode, Child;

    Pinctrl = FdtGetProperty(&Tree->Fdt, Tree->Node, "pinctrl-0", &Length);
    if (Pinctrl == NULL || Length == 0 || Length % sizeof(ULONG) != 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    for (NodeIndex = 0; NodeIndex < Length; NodeIndex += sizeof(ULONG))
    {
        GroupNode = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Pinctrl + NodeIndex));
        if (GroupNode == FDT_NO_NODE)
        {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }

        for (Child = FdtFirstChild(&Tree->Fdt, GroupNode);
             Child != FDT_NO_NODE;
             Child = FdtNextSibling(&Tree->Fdt, Child))
        {
            Function = FdtGetProperty(&Tree->Fdt, Child, "function", &FunctionLength);
            if (Function == NULL ||
                !FdtStringListContains(Function, FunctionLength, "sdio"))
            {
                continue;
            }

            Groups = FdtGetProperty(&Tree->Fdt, Child, "groups", &GroupLength);
            if (Groups == NULL)
            {
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }

            Cursor = 0;
            for (;;)
            {
                const CHAR *Group;
                ULONG EntryLength;
                ULONG Index;

                Group = FdtNextString(Groups, GroupLength, &Cursor, &EntryLength);
                if (Group == NULL)
                {
                    break;
                }
                for (Index = 0; Index < RTL_NUMBER_OF(Pins->SdioGroups); ++Index)
                {
                    if (MesonStringEquals(Group, EntryLength, Pins->SdioGroups[Index]))
                    {
                        Seen |= 1UL << Index;
                        break;
                    }
                }
                if (Index == RTL_NUMBER_OF(Pins->SdioGroups))
                {
                    return STATUS_NOT_SUPPORTED;
                }
            }
        }
    }

    return Seen == ((1UL << RTL_NUMBER_OF(Pins->SdioGroups)) - 1) ?
           STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS
MesonMapWifiClock(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG ClockNode,
    _In_ PSDBUS_MESON_EXTENSION Extension)
{
    const UCHAR *Pwms, *Clocks;
    const VOID *Compatible;
    ULONG Length, PwmProvider, PwmCells, ClockProvider, ClockCells;
    ULONG PwmChannel, PwmPeriodNs, PwmFlags, ClockFrequency;
    ULONG FixedClockNode;

    Compatible = FdtGetProperty(&Tree->Fdt, ClockNode, "compatible", &Length);
    if (Compatible == NULL || !FdtStringListContains(Compatible, Length, "pwm-clock") ||
        !FdtReadU32(&Tree->Fdt, ClockNode, "clock-frequency", &ClockFrequency) ||
        ClockFrequency == 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Pwms = FdtGetProperty(&Tree->Fdt, ClockNode, "pwms", &Length);
    if (Pwms == NULL || Length != 4 * sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    PwmProvider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Pwms));
    if (PwmProvider == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, PwmProvider, "#pwm-cells", &PwmCells) || PwmCells != 3)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    PwmChannel = FdtReadBigEndian32(Pwms + sizeof(ULONG));
    PwmPeriodNs = FdtReadBigEndian32(Pwms + 2 * sizeof(ULONG));
    PwmFlags = FdtReadBigEndian32(Pwms + 3 * sizeof(ULONG));
    if (PwmChannel != 0 || PwmPeriodNs == 0 || PwmFlags != 0)
    {
        return STATUS_NOT_SUPPORTED;
    }

    Compatible = FdtGetProperty(&Tree->Fdt, PwmProvider, "compatible", &Length);
    if (Compatible == NULL ||
        (!FdtStringListContains(Compatible, Length, "amlogic,meson-g12-pwm-v2") &&
         !FdtStringListContains(Compatible, Length, "amlogic,meson8-pwm-v2") &&
         !FdtStringListContains(Compatible, Length, "amlogic,meson-v2-pwm")))
    {
        return STATUS_NOT_SUPPORTED;
    }
    if (!MesonNodeUsesPinGroup(Tree, PwmProvider, "pwm_e", "pwm_e"))
    {
        return STATUS_NOT_SUPPORTED;
    }

    Clocks = FdtGetProperty(&Tree->Fdt, PwmProvider, "clocks", &Length);
    if (Clocks == NULL || Length < sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    ClockProvider = FdtReadBigEndian32(Clocks);
    FixedClockNode = FdtDriverFindPhandle(Tree, ClockProvider);
    if (FixedClockNode == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, FixedClockNode, "#clock-cells", &ClockCells) || ClockCells != 0 ||
        !FdtReadU32(&Tree->Fdt, FixedClockNode, "clock-frequency", &Extension->WifiClockSourceHz) ||
        Extension->WifiClockSourceHz == 0)
    {
        return STATUS_NOT_SUPPORTED;
    }

    Compatible = FdtGetProperty(&Tree->Fdt, FixedClockNode, "compatible", &Length);
    if (Compatible == NULL || !FdtStringListContains(Compatible, Length, "fixed-clock"))
    {
        return STATUS_NOT_SUPPORTED;
    }

    Extension->WifiClockPeriodNs = PwmPeriodNs;
    return MesonMapRegisterIndex(Tree,
                                 PwmProvider,
                                 0,
                                 &Extension->WifiPwmRegisters,
                                 &Extension->WifiPwmRegisterLength);
}

static NTSTATUS
MesonValidateEmmcPinConfiguration(_In_ PFDT_DRIVER_TREE Tree)
{
    static const PCSTR EmmcGroups[] =
    {
        "emmc_cmd", "emmc_clk",
        "emmc_nand_d0", "emmc_nand_d1", "emmc_nand_d2", "emmc_nand_d3",
        "emmc_nand_d4", "emmc_nand_d5", "emmc_nand_d6", "emmc_nand_d7",
        "emmc_nand_ds"
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(EmmcGroups); ++Index)
    {
        if (!MesonNodeUsesPinGroup(Tree, Tree->Node, "emmc", EmmcGroups[Index]))
        {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
MesonMapPowerSequence(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ PSDBUS_MESON_EXTENSION Extension)
{
    const UCHAR *PwrseqProperty, *ResetGpios, *Clocks, *ClockNames;
    const VOID *Compatible;
    ULONG Length, PwrseqNode, GpioProvider, GpioCellCount;
    ULONG Pin, Flags, RegLength;
    ULONG ClockNode;
    BOOLEAN IsSimpleSequence, IsEmmcSequence;
    NTSTATUS Status;

    PwrseqProperty = FdtGetProperty(&Tree->Fdt, Tree->Node, "mmc-pwrseq", &Length);
    if (PwrseqProperty == NULL)
    {
        return STATUS_SUCCESS;
    }
    if (Length != sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    PwrseqNode = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(PwrseqProperty));
    Compatible = PwrseqNode == FDT_NO_NODE ? NULL :
                 FdtGetProperty(&Tree->Fdt, PwrseqNode, "compatible", &Length);
    if (PwrseqNode == FDT_NO_NODE || Compatible == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }
    IsSimpleSequence = FdtStringListContains(Compatible, Length, "mmc-pwrseq-simple");
    IsEmmcSequence = FdtStringListContains(Compatible, Length, "mmc-pwrseq-emmc");
    if (!IsSimpleSequence && !IsEmmcSequence)
    {
        return STATUS_NOT_SUPPORTED;
    }

    ResetGpios = FdtGetProperty(&Tree->Fdt, PwrseqNode, "reset-gpios", &Length);
    if (ResetGpios == NULL || Length < sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    GpioProvider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(ResetGpios));
    if (GpioProvider == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, GpioProvider, "#gpio-cells", &GpioCellCount) ||
        GpioCellCount != 2 || Length != (GpioCellCount + 1) * sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Pin = FdtReadBigEndian32(ResetGpios + sizeof(ULONG));
    Flags = FdtReadBigEndian32(ResetGpios + 2 * sizeof(ULONG));
    Status = MesonSelectPinLayout(Tree, GpioProvider, Extension);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    if (MesonFindG12aGpioBank(Extension, Pin) == NULL ||
        (Flags & ~1UL) != 0 ||
        (Pin >= Extension->Pins->GpioxFirst &&
         Pin < Extension->Pins->GpioxFirst + 6) ||
        Pin == Extension->Pins->GpioxFirst + MESON_PWM_E_GPIOX)
    {
        return STATUS_NOT_SUPPORTED;
    }

    if (IsSimpleSequence)
    {
        Extension->WifiResetPin = Pin;
        Extension->WifiResetActiveLow = (Flags & 1) != 0;

        Status = MesonParseSdioPinConfiguration(Tree, Extension->Pins);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }
    else
    {
        Status = MesonValidateEmmcPinConfiguration(Tree);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        Extension->EmmcResetPin = Pin;
        Extension->EmmcResetActiveLow = (Flags & 1) != 0;
    }

    Status = MesonMapNamedRegister(Tree, GpioProvider, "gpio",
                                   &Extension->GpioRegisters,
                                   &Extension->GpioRegisterLength);
    if (!NT_SUCCESS(Status)) goto Failure;
    Status = MesonMapNamedRegister(Tree, GpioProvider, Extension->Pins->SingleGpioRegion ? "gpio" : "pull",
                                   &Extension->PullRegisters,
                                   &Extension->PullRegisterLength);
    if (!NT_SUCCESS(Status)) goto Failure;
    Status = MesonMapNamedRegister(Tree, GpioProvider, Extension->Pins->SingleGpioRegion ? "gpio" : "pull-enable",
                                   &Extension->PullEnableRegisters,
                                   &Extension->PullEnableRegisterLength);
    if (!NT_SUCCESS(Status)) goto Failure;
    Status = MesonMapNamedRegister(Tree, GpioProvider, "mux",
                                   &Extension->MuxRegisters,
                                   &Extension->MuxRegisterLength);
    if (!NT_SUCCESS(Status)) goto Failure;
    Status = MesonMapNamedRegister(Tree, GpioProvider, Extension->Pins->SingleGpioRegion ? "gpio" : "ds",
                                   &Extension->DriveStrengthRegisters,
                                   &Extension->DriveStrengthRegisterLength);
    if (!NT_SUCCESS(Status)) goto Failure;

    if (IsEmmcSequence)
    {
        Extension->EmmcResetSequencePresent = TRUE;
        return STATUS_SUCCESS;
    }

    Clocks = FdtGetProperty(&Tree->Fdt, PwrseqNode, "clocks", &Length);
    if (Clocks != NULL)
    {
        ClockNames = FdtGetProperty(&Tree->Fdt, PwrseqNode, "clock-names", &RegLength);
        if (Length != sizeof(ULONG) || ClockNames == NULL ||
            !FdtStringListContains(ClockNames, RegLength, "ext_clock"))
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Failure;
        }

        ClockNode = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Clocks));
        if (ClockNode == FDT_NO_NODE)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Failure;
        }
        Status = MesonMapWifiClock(Tree, ClockNode, Extension);
        if (!NT_SUCCESS(Status)) goto Failure;
        Extension->WifiClockPresent = TRUE;
    }

    Extension->WifiPowerSequencePresent = TRUE;
    return STATUS_SUCCESS;

Failure:
    MesonUnmapGpioRegisters(Extension);
    return Status;
}

static const MESON_G12A_GPIO_BANK *
MesonFindG12aGpioBank(_In_ PSDBUS_MESON_EXTENSION Extension, _In_ ULONG Pin)
{
    const MESON_G12A_GPIO_BANK *Bank;
    ULONG Index;

    ASSERT(Extension->Pins != NULL);

    for (Index = 0; Index < Extension->Pins->BankCount; ++Index)
    {
        Bank = &Extension->Pins->Banks[Index];
        if (Pin >= Bank->FirstPin && Pin - Bank->FirstPin < Bank->PinCount)
        {
            return Bank;
        }
    }
    return NULL;
}

static NTSTATUS
MesonSelectPinLayout(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG GpioProvider,
    _Inout_ PSDBUS_MESON_EXTENSION Extension)
{
    ULONG PinController = FdtDriverFindParentNode(Tree, GpioProvider);
    const VOID *Compatible;
    ULONG Length, Index;

    Compatible = PinController == FDT_NO_NODE ? NULL :
                 FdtGetProperty(&Tree->Fdt, PinController, "compatible", &Length);
    if (Compatible == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(MesonPinLayouts); ++Index)
    {
        if (FdtStringListContains(Compatible, Length, MesonPinLayouts[Index].Compatible))
        {
            Extension->Pins = &MesonPinLayouts[Index];
            return STATUS_SUCCESS;
        }
    }
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS
MesonUpdateRegisterField(
    _In_ PVOID Registers,
    _In_ ULONG RegisterLength,
    _In_ ULONG Offset,
    _In_ ULONG Mask,
    _In_ ULONG Value)
{
    ULONG CurrentValue;

    if (Registers == NULL || Offset > RegisterLength ||
        RegisterLength - Offset < sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    CurrentValue = READ_REGISTER_ULONG((PULONG)((PUCHAR)Registers + Offset));
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Registers + Offset),
                         (CurrentValue & ~Mask) | (Value & Mask));
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonG12aSetPinMux(
    _In_ PSDBUS_MESON_EXTENSION Extension,
    _In_ ULONG Pin,
    _In_ ULONG Function)
{
    const MESON_G12A_GPIO_BANK *Bank = MesonFindG12aGpioBank(Extension, Pin);
    ULONG RelativePin, Shift, Register;

    if (Bank == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }
    RelativePin = Pin - Bank->FirstPin;
    Register = Bank->PinMuxRegister + RelativePin / 8;
    Shift = (RelativePin % 8) * 4;
    return MesonUpdateRegisterField(Extension->MuxRegisters,
                                    Extension->MuxRegisterLength,
                                    Register * sizeof(ULONG),
                                    0xFUL << Shift,
                                    Function << Shift);
}

static NTSTATUS
MesonG12aSetPinPull(
    _In_ PSDBUS_MESON_EXTENSION Extension,
    _In_ ULONG Pin,
    _In_ BOOLEAN Enable,
    _In_ BOOLEAN PullUp)
{
    const MESON_G12A_GPIO_BANK *Bank = MesonFindG12aGpioBank(Extension, Pin);
    ULONG RelativePin, Mask;
    NTSTATUS Status;

    if (Bank == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }
    RelativePin = Pin - Bank->FirstPin;
    Mask = 1UL << (RelativePin % 32);
    if (Enable)
    {
        Status = MesonUpdateRegisterField(Extension->PullRegisters,
                                          Extension->PullRegisterLength,
                                          (Bank->PullRegister + RelativePin / 32) * sizeof(ULONG),
                                          Mask,
                                          PullUp ? Mask : 0);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }

    return MesonUpdateRegisterField(Extension->PullEnableRegisters,
                                    Extension->PullEnableRegisterLength,
                                    (Bank->PullEnableRegister + RelativePin / 32) * sizeof(ULONG),
                                    Mask,
                                    Enable ? Mask : 0);
}

static NTSTATUS
MesonG12aSetPinDriveStrength(
    _In_ PSDBUS_MESON_EXTENSION Extension,
    _In_ ULONG Pin,
    _In_ ULONG Strength)
{
    const MESON_G12A_GPIO_BANK *Bank = MesonFindG12aGpioBank(Extension, Pin);
    ULONG RelativePin, Bit, Register;

    if (Bank == NULL || Strength > 3)
    {
        return STATUS_NOT_SUPPORTED;
    }
    RelativePin = Pin - Bank->FirstPin;
    Bit = (RelativePin * 2) % 32;
    Register = Bank->DriveStrengthRegister + (RelativePin * 2) / 32;
    return MesonUpdateRegisterField(Extension->DriveStrengthRegisters,
                                    Extension->DriveStrengthRegisterLength,
                                    Register * sizeof(ULONG),
                                    0x3UL << Bit,
                                    Strength << Bit);
}

static NTSTATUS
MesonG12aSetPinOutput(
    _In_ PSDBUS_MESON_EXTENSION Extension,
    _In_ ULONG Pin,
    _In_ BOOLEAN High)
{
    const MESON_G12A_GPIO_BANK *Bank = MesonFindG12aGpioBank(Extension, Pin);
    ULONG RelativePin, Mask;
    NTSTATUS Status;

    if (Bank == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }
    RelativePin = Pin - Bank->FirstPin;
    Mask = 1UL << (RelativePin % 32);
    Status = MesonUpdateRegisterField(Extension->GpioRegisters,
                                      Extension->GpioRegisterLength,
                                      (Bank->OutputRegister + RelativePin / 32) * sizeof(ULONG),
                                      Mask,
                                      High ? Mask : 0);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    return MesonUpdateRegisterField(Extension->GpioRegisters,
                                    Extension->GpioRegisterLength,
                                    (Bank->DirectionRegister + RelativePin / 32) * sizeof(ULONG),
                                    Mask,
                                    0);
}

static NTSTATUS
MesonEnableWifiPwmClock(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    ULONG64 PeriodCount;
    ULONG HighCount, LowCount, Value;
    NTSTATUS Status;

    if (!Extension->WifiClockPresent || Extension->WifiClockPeriodNs == 0 ||
        Extension->WifiClockSourceHz == 0 || Extension->WifiPwmRegisters == NULL ||
        Extension->WifiPwmRegisterLength < MESON_PWM_MISC_AB + sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    PeriodCount = ((ULONG64)Extension->WifiClockSourceHz * Extension->WifiClockPeriodNs) /
                  1000000000ULL;
    if (PeriodCount < 2 || PeriodCount > MESON_PWM_COUNT_MASK)
    {
        return STATUS_NOT_SUPPORTED;
    }
    HighCount = (ULONG)(PeriodCount / 2);
    LowCount = (ULONG)PeriodCount - HighCount;

    if (Extension->Pins->PwmClockOffset != 0)
    {
        Status = MesonUpdateRegisterField(Extension->ClockRegisters,
                                          Extension->ClockRegisterLength,
                                          Extension->Pins->PwmClockOffset,
                                          MESON_SC2_PWM_E_MUX_MASK | MESON_SC2_PWM_E_DIVIDER_MASK | MESON_SC2_PWM_E_GATE,
                                          MESON_SC2_PWM_E_GATE);
        if (!NT_SUCCESS(Status)) return Status;
    }

    Value = READ_REGISTER_ULONG((PULONG)((PUCHAR)Extension->WifiPwmRegisters + MESON_PWM_MISC_AB));
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Extension->WifiPwmRegisters + MESON_PWM_MISC_AB),
                         Value & ~MESON_PWM_A_ENABLE);
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Extension->WifiPwmRegisters + MESON_PWM_A),
                         (HighCount << 16) | LowCount);
    Value = READ_REGISTER_ULONG((PULONG)((PUCHAR)Extension->WifiPwmRegisters + MESON_PWM_MISC_AB));
    Value &= ~(MESON_PWM_A_CLOCK_SELECT_MASK |
               MESON_PWM_A_CLOCK_DIVIDER_MASK |
               MESON_PWM_A_CLOCK_ENABLE);
    Value |= MESON_PWM_A_CLOCK_ENABLE | MESON_PWM_A_ENABLE;
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Extension->WifiPwmRegisters + MESON_PWM_MISC_AB), Value);
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonEnableWifiPowerSequence(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    ULONG Index;
    NTSTATUS Status;

    if (!Extension->WifiPowerSequencePresent || Extension->WifiPowerSequenceStarted)
    {
        return STATUS_SUCCESS;
    }

    Status = MesonG12aSetPinMux(Extension, Extension->WifiResetPin, MESON_G12A_GPIO_FUNCTION);
    if (!NT_SUCCESS(Status)) return Status;
    Status = MesonG12aSetPinOutput(Extension,
                                   Extension->WifiResetPin,
                                   Extension->WifiResetActiveLow ? FALSE : TRUE);
    if (!NT_SUCCESS(Status)) return Status;

    for (Index = 0; Index < 6; ++Index)
    {
        ULONG Pin = Extension->Pins->GpioxFirst + Index;

        Status = MesonG12aSetPinMux(Extension, Pin, MESON_G12A_SDIO_FUNCTION);
        if (!NT_SUCCESS(Status)) return Status;
        Status = MesonG12aSetPinPull(Extension, Pin, Extension->Pins->SdioPullUp, TRUE);
        if (!NT_SUCCESS(Status)) return Status;
        Status = MesonG12aSetPinDriveStrength(Extension, Pin, 3);
        if (!NT_SUCCESS(Status)) return Status;
    }

    if (Extension->WifiClockPresent)
    {
        Status = MesonG12aSetPinMux(Extension,
                                    Extension->Pins->GpioxFirst + MESON_PWM_E_GPIOX,
                                    MESON_G12A_PWM_E_FUNCTION);
        if (!NT_SUCCESS(Status)) return Status;
        Status = MesonG12aSetPinPull(Extension, Extension->Pins->GpioxFirst + MESON_PWM_E_GPIOX, FALSE, FALSE);
        if (!NT_SUCCESS(Status)) return Status;
        Status = MesonEnableWifiPwmClock(Extension);
        if (!NT_SUCCESS(Status)) return Status;
    }

    Extension->WifiPowerSequenceStarted = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonConfigureEmmcPins(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    static const struct
    {
        ULONG Pin;
        ULONG Pull;
    } EmmcPins[] =
    {
        { MESON_G12A_EMMC_D0_FIRST, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 1, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 2, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 3, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 4, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 5, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 6, 1 },
        { MESON_G12A_EMMC_D0_FIRST + 7, 1 },
        { MESON_G12A_EMMC_CLK_PIN, 0 },
        { MESON_G12A_EMMC_CMD_PIN, 1 },
        { MESON_G12A_EMMC_DS_PIN, 2 }
    };
    ULONG Index;
    NTSTATUS Status;

    for (Index = 0; Index < RTL_NUMBER_OF(EmmcPins); ++Index)
    {
        /* G12A pinctrl assigns mux function 1 to the emmc groups. */
        Status = MesonG12aSetPinMux(Extension,
                                    EmmcPins[Index].Pin,
                                    MESON_G12A_EMMC_FUNCTION);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }

        Status = MesonG12aSetPinPull(Extension,
                                     EmmcPins[Index].Pin,
                                     (BOOLEAN)(EmmcPins[Index].Pull != 0),
                                     (BOOLEAN)(EmmcPins[Index].Pull == 1));
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }

        Status = MesonG12aSetPinDriveStrength(Extension, EmmcPins[Index].Pin, 3);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
MesonRunEmmcResetSequence(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    BOOLEAN InactiveLevel, ActiveLevel;
    NTSTATUS Status;

    if (!Extension->EmmcResetSequencePresent)
    {
        return STATUS_SUCCESS;
    }

    Status = MesonConfigureEmmcPins(Extension);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = MesonG12aSetPinMux(Extension,
                                Extension->EmmcResetPin,
                                MESON_G12A_GPIO_FUNCTION);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    InactiveLevel = Extension->EmmcResetActiveLow;
    ActiveLevel = !InactiveLevel;
    Status = MesonG12aSetPinOutput(Extension, Extension->EmmcResetPin, ActiveLevel);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeStallExecutionProcessor(1);
    Status = MesonG12aSetPinOutput(Extension, Extension->EmmcResetPin, InactiveLevel);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeStallExecutionProcessor(200);
    return STATUS_SUCCESS;
}

static VOID
MesonDelayMilliseconds(_In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
    {
        while (Milliseconds--)
        {
            KeStallExecutionProcessor(1000);
        }
        return;
    }

    Interval.QuadPart = -(LONGLONG)Milliseconds * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static NTSTATUS
MesonCompleteWifiPowerSequence(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    NTSTATUS Status;

    if (!Extension->WifiPowerSequencePresent || !Extension->WifiPowerSequenceStarted)
    {
        return STATUS_SUCCESS;
    }

    MesonDelayMilliseconds(MESON_WIFI_CLOCK_SETTLE_MS);
    Status = MesonG12aSetPinOutput(Extension,
                                   Extension->WifiResetPin,
                                   Extension->WifiResetActiveLow ? TRUE : FALSE);
    if (NT_SUCCESS(Status))
    {
        MesonDelayMilliseconds(MESON_WIFI_RESET_RELEASE_MS);
    }
    return Status;
}

static NTSTATUS
MesonMapCardDetect(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ PSDBUS_MESON_EXTENSION Extension);

static NTSTATUS
MesonMapPlatformControls(
    _In_ PFDO_EXTENSION FdoExtension,
    _Out_ PSDBUS_MESON_EXTENSION Extension)
{
    FDT_DRIVER_TREE Tree;
    const UCHAR *Clocks, *Resets;
    ULONG Length;
    ULONG ClockPhandle, ResetPhandle, ResetId;
    NTSTATUS Status;

    Status = FdtDriverOpen(FdoExtension->PhysicalDevice, &Tree);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Clocks = FdtGetProperty(&Tree.Fdt, Tree.Node, "clocks", &Length);
    if (Clocks == NULL || Length < 16)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }
    ClockPhandle = FdtReadBigEndian32(Clocks);
    Status = MesonMapClockProvider(&Tree, ClockPhandle, Extension);
    if (!NT_SUCCESS(Status))
    {
        goto Exit;
    }

    Resets = FdtGetProperty(&Tree.Fdt, Tree.Node, "resets", &Length);
    if (Resets != NULL)
    {
        if (Length < 2 * sizeof(ULONG))
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Exit;
        }
        ResetPhandle = FdtReadBigEndian32(Resets);
        ResetId = FdtReadBigEndian32(Resets + sizeof(ULONG));
        Status = MesonMapResetProvider(&Tree, ResetPhandle, ResetId, Extension);
    }
    if (NT_SUCCESS(Status))
    {
        Status = MesonMapPowerSequence(&Tree, Extension);
    }
    if (NT_SUCCESS(Status))
    {
        Status = MesonMapCardDetect(&Tree, Extension);
    }

Exit:
    FdtDriverClose(&Tree);
    return Status;
}

static NTSTATUS
MesonMapCardDetect(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ PSDBUS_MESON_EXTENSION Extension)
{
    const UCHAR *CdGpios;
    ULONG Length, GpioProvider, GpioCellCount, Pin, Flags;
    NTSTATUS Status;

    CdGpios = FdtGetProperty(&Tree->Fdt, Tree->Node, "cd-gpios", &Length);
    if (CdGpios == NULL)
    {
        return STATUS_SUCCESS;
    }
    if (Length < sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    GpioProvider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(CdGpios));
    if (GpioProvider == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, GpioProvider, "#gpio-cells", &GpioCellCount) ||
        GpioCellCount != 2 || Length != (GpioCellCount + 1) * sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Pin = FdtReadBigEndian32(CdGpios + sizeof(ULONG));
    Flags = FdtReadBigEndian32(CdGpios + 2 * sizeof(ULONG));
    Status = MesonSelectPinLayout(Tree, GpioProvider, Extension);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    if (MesonFindG12aGpioBank(Extension, Pin) == NULL || (Flags & ~1UL) != 0)
    {
        return STATUS_NOT_SUPPORTED;
    }

    if (Extension->GpioRegisters == NULL)
    {
        Status = MesonMapNamedRegister(Tree, GpioProvider, "gpio",
                                       &Extension->GpioRegisters,
                                       &Extension->GpioRegisterLength);
        if (!NT_SUCCESS(Status)) goto Failure;
    }
    if (Extension->MuxRegisters == NULL)
    {
        Status = MesonMapNamedRegister(Tree, GpioProvider, "mux",
                                       &Extension->MuxRegisters,
                                       &Extension->MuxRegisterLength);
        if (!NT_SUCCESS(Status)) goto Failure;
    }

    Extension->CardDetectPin = Pin;
    Extension->CardDetectActiveLow = (Flags & 1) != 0;
    Extension->CardDetectPresent = TRUE;
    return STATUS_SUCCESS;

Failure:
    MesonUnmapGpioRegisters(Extension);
    return Status;
}

static NTSTATUS
MesonConfigureCardDetect(_In_ PSDBUS_MESON_EXTENSION Extension)
{
    const MESON_G12A_GPIO_BANK *Bank;
    ULONG RelativePin, Mask;
    NTSTATUS Status;

    if (!Extension->CardDetectPresent)
    {
        return STATUS_SUCCESS;
    }
    Bank = MesonFindG12aGpioBank(Extension, Extension->CardDetectPin);
    if (Bank == NULL)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    RelativePin = Extension->CardDetectPin - Bank->FirstPin;
    Mask = 1UL << (RelativePin % 32);

    Status = MesonG12aSetPinMux(Extension, Extension->CardDetectPin, MESON_G12A_GPIO_FUNCTION);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    /* Direction bit set = input on the G12A peripheral GPIO banks. */
    return MesonUpdateRegisterField(Extension->GpioRegisters,
                                    Extension->GpioRegisterLength,
                                    (Bank->DirectionRegister + RelativePin / 32) * sizeof(ULONG),
                                    Mask,
                                    Mask);
}

/*
 * Samples the card-detect GPIO. A slot with no cd-gpios (or a non-removable
 * host) reports a card as present, matching the previous behavior.
 */
BOOLEAN
MesonMmcCardPresent(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    const MESON_G12A_GPIO_BANK *Bank;
    ULONG RelativePin, Level;

    if (Extension == NULL || !Extension->CardDetectPresent)
    {
        return TRUE;
    }
    Bank = MesonFindG12aGpioBank(Extension, Extension->CardDetectPin);
    if (Bank == NULL)
    {
        return FALSE;
    }
    RelativePin = Extension->CardDetectPin - Bank->FirstPin;
    Level = READ_REGISTER_ULONG((PULONG)((PUCHAR)Extension->GpioRegisters +
                                         (Bank->OutputRegister + Extension->Pins->InputFromOutput + RelativePin / 32) * sizeof(ULONG)));
    Level = (Level >> (RelativePin % 32)) & 1;
    return (BOOLEAN)((Level != 0) != Extension->CardDetectActiveLow);
}

static VOID
NTAPI
MesonCardDetectPollDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PFDO_EXTENSION FdoExtension = (PFDO_EXTENSION)DeferredContext;
    PSDBUS_MESON_EXTENSION Extension;
    BOOLEAN Present;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (FdoExtension == NULL || (Extension = MesonGetExtension(FdoExtension)) == NULL ||
        !Extension->CardDetectPollRunning)
    {
        return;
    }

    Present = MesonMmcCardPresent(FdoExtension);
    if (Present == Extension->CardDetectLastPresent)
    {
        Extension->CardDetectCandidate = Present;
        return;
    }
    /* Debounce: act only when two consecutive samples agree on the new state. */
    if (Extension->CardDetectCandidate != Present)
    {
        Extension->CardDetectCandidate = Present;
        return;
    }

    Extension->CardDetectLastPresent = Present;
    InterlockedOr((volatile LONG *)&FdoExtension->PendingInterruptStatus,
                  Present ? SDHCI_INT_CARD_INSERTION : SDHCI_INT_CARD_REMOVAL);
    KeInsertQueueDpc(&FdoExtension->CardDetectDpc, NULL, NULL);
}

VOID
MesonMmcStartCardDetectPolling(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    LARGE_INTEGER DueTime;

    if (Extension == NULL || !Extension->CardDetectPresent || Extension->CardDetectPollRunning)
    {
        return;
    }
    Extension->CardDetectLastPresent = MesonMmcCardPresent(FdoExtension);
    Extension->CardDetectCandidate = Extension->CardDetectLastPresent;
    KeInitializeDpc(&Extension->CardDetectPollDpc, MesonCardDetectPollDpc, FdoExtension);
    KeInitializeTimerEx(&Extension->CardDetectTimer, SynchronizationTimer);
    Extension->CardDetectPollRunning = TRUE;
    DueTime.QuadPart = -(MESON_CARD_DETECT_POLL_MS * 10000LL);
    KeSetTimerEx(&Extension->CardDetectTimer,
                 DueTime,
                 MESON_CARD_DETECT_POLL_MS,
                 &Extension->CardDetectPollDpc);
}

VOID
MesonMmcStopCardDetectPolling(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);

    if (Extension == NULL || !Extension->CardDetectPollRunning)
    {
        return;
    }
    Extension->CardDetectPollRunning = FALSE;
    KeCancelTimer(&Extension->CardDetectTimer);
    KeRemoveQueueDpc(&Extension->CardDetectPollDpc);
}

static NTSTATUS
MesonEnablePlatformControls(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ PSDBUS_MESON_EXTENSION Extension)
{
    PUCHAR ClockRegisters = Extension->ClockRegisters;
    ULONG Value;

    if (ClockRegisters == NULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    /*
     * Do not pulse the controller reset line here.  The firmware already leaves
     * every reset deasserted, and Linux's meson-gx-mmc does not pulse it either:
     * clearing then setting the SD_EMMC_A bit of RESET1_LEVEL (reset id 0x2c)
     * hangs the S905X3 (SM1) SoC the moment the write lands.
     */
    Value = READ_REGISTER_ULONG((PULONG)(ClockRegisters + Extension->CoreClockGateOffset));
    WRITE_REGISTER_ULONG((PULONG)(ClockRegisters + Extension->CoreClockGateOffset),
                         Value | Extension->CoreClockGateMask);
    Value = READ_REGISTER_ULONG((PULONG)(ClockRegisters + Extension->InputClockGateOffset));
    Value &= ~(Extension->InputClockGateMask |
               Extension->InputClockMuxMask |
               Extension->InputClockDividerMask);
    Value |= (Extension->InputClockDivider << Extension->InputClockDividerShift) &
             Extension->InputClockDividerMask;
    /* Mux input zero is the fixed 24 MHz crystal in the SM1 clock tree. */
    Value |= (0UL << Extension->InputClockMuxShift) & Extension->InputClockMuxMask;
    Value |= Extension->InputClockGateMask;
    WRITE_REGISTER_ULONG((PULONG)(ClockRegisters + Extension->InputClockGateOffset),
                         Value);
    KeStallExecutionProcessor(10);
    DPRINT1("[MESON] enabled core/input clocks for host at %p\n",
            FdoExtension->RegisterBase);
    return STATUS_SUCCESS;
}

static VOID
MesonRelease(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);

    if (Extension == NULL)
    {
        return;
    }

    MesonMmcStopCardDetectPolling(FdoExtension);
    SdBusMesonLedRelease(FdoExtension);

    if (Extension->Descriptors != NULL && Extension->DmaAdapter != NULL)
    {
        Extension->DmaAdapter->DmaOperations->FreeCommonBuffer(Extension->DmaAdapter,
                                                                MESON_DESCRIPTOR_BUFFER_SIZE,
                                                                Extension->DescriptorsLogical,
                                                                Extension->Descriptors,
                                                                FALSE);
        Extension->Descriptors = NULL;
    }

    if (Extension->BounceBuffer != NULL && Extension->DmaAdapter != NULL)
    {
        Extension->DmaAdapter->DmaOperations->FreeCommonBuffer(Extension->DmaAdapter,
                                                                Extension->BounceBufferLength,
                                                                Extension->BounceLogical,
                                                                Extension->BounceBuffer,
                                                                FALSE);
        Extension->BounceBuffer = NULL;
    }

    if (Extension->DmaAdapter != NULL &&
        Extension->DmaAdapter->DmaOperations != NULL &&
        Extension->DmaAdapter->DmaOperations->PutDmaAdapter != NULL)
    {
        Extension->DmaAdapter->DmaOperations->PutDmaAdapter(Extension->DmaAdapter);
        Extension->DmaAdapter = NULL;
    }

    if (Extension->ClockRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->ClockRegisters, Extension->ClockRegisterLength);
        Extension->ClockRegisters = NULL;
    }
    if (Extension->ResetRegisters != NULL)
    {
        MmUnmapIoSpace(Extension->ResetRegisters, Extension->ResetRegisterLength);
        Extension->ResetRegisters = NULL;
    }
    MesonUnmapGpioRegisters(Extension);

    ExFreePoolWithTag(Extension, TAG_SDBUS);
    FdoExtension->HardwareExtension = NULL;
}

static const SDBUS_HARDWARE_OPS MesonHardwareOps =
{
    MesonRelease,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL
};

NTSTATUS
SdBusMesonAttach(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension;
    UCHAR Value[64];
    HANDLE Key;
    ULONG Length;
    NTSTATUS Status;

    FdoExtension->HostType = SdBusHostMeson;
    Extension = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Extension), TAG_SDBUS);
    if (Extension == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Header.Ops = &MesonHardwareOps;
    Extension->Fdo = FdoExtension;
    Extension->BusWidth = 4;
    Extension->ClockHz = MESON_XTAL_CLOCK_HZ;
    FdoExtension->HardwareExtension = Extension;

    Status = IoOpenDeviceRegistryKey(FdoExtension->PhysicalDevice,
                                     PLUGPLAY_REGKEY_DEVICE,
                                     KEY_READ,
                                     &Key);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (MesonQueryProperty(Key, L"bus-width", Value, sizeof(Value), &Length) && Length >= 4)
    {
        ULONG BusWidth = MesonReadBe32(Value);

        if (BusWidth == 1 || BusWidth == 4 || BusWidth == 8)
        {
            Extension->BusWidth = BusWidth;
        }
    }

    if (MesonQueryProperty(Key, L"assigned-clock-rates", Value, sizeof(Value), &Length) && Length >= 4)
    {
        ULONG ClockHz = MesonReadBe32(Value);

        if (ClockHz >= 1000000 && ClockHz <= 200000000)
        {
            Extension->ClockHz = ClockHz;
        }
    }

    if (MesonQueryProperty(Key, L"max-frequency", Value, sizeof(Value), &Length) && Length >= 4)
    {
        Extension->MaxFrequencyHz = MesonReadBe32(Value);
    }
    /*
     * 50/52 MHz timing needs the 1 GHz fclk_div2 parent and a board that
     * allows it: the DT must advertise high-speed support and a max-frequency
     * of at least 50 MHz (the Vontar SD slot is capped at 25 MHz).
     */
    Extension->HighSpeedCapable =
        (MesonQueryProperty(Key, L"cap-sd-highspeed", Value, sizeof(Value), &Length) ||
         MesonQueryProperty(Key, L"cap-mmc-highspeed", Value, sizeof(Value), &Length)) &&
        Extension->MaxFrequencyHz >= MESON_HIGH_SPEED_MIN_HZ;
    FdoExtension->NonRemovable = MesonQueryProperty(Key, L"non-removable", Value, sizeof(Value), &Length);
    FdoExtension->DisableWriteProtect = MesonQueryProperty(Key, L"disable-wp", Value, sizeof(Value), &Length);
    ZwClose(Key);

    Status = MesonMapPlatformControls(FdoExtension, Extension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[MESON] clock/reset provider setup failed (0x%08lx)\n", Status);
        return Status;
    }

    DPRINT1("[MESON] AXG host, %lu-bit bus, %lu Hz input clock, %s slot\n",
            Extension->BusWidth,
            Extension->ClockHz,
            FdoExtension->NonRemovable ? "non-removable" : "removable");
    if (!Extension->WifiPowerSequencePresent)
        SdBusMesonLedAttach(FdoExtension);
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonInitializeDma(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    DEVICE_DESCRIPTION Description;
    INTERFACE_TYPE InterfaceType;

    if (Extension == NULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Extension->BounceBuffer != NULL)
    {
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(&Description, sizeof(Description));
    InterfaceType = FdoExtension->BusInterfaceType;
    if (InterfaceType == InterfaceTypeUndefined)
    {
        InterfaceType = Internal;
    }

    Description.Version = DEVICE_DESCRIPTION_VERSION;
    Description.Master = TRUE;
    Description.ScatterGather = FALSE;
    Description.Dma32BitAddresses = TRUE;
    Description.Dma64BitAddresses = FALSE;
    Description.InterfaceType = InterfaceType;
    Description.BusNumber = FdoExtension->BusNumber;
    Description.DmaWidth = Width32Bits;
    Description.DmaSpeed = Compatible;
    Description.MaximumLength = MESON_BOUNCE_BUFFER_SIZE;

    Extension->DmaAdapter = IoGetDmaAdapter(FdoExtension->PhysicalDevice,
                                             &Description,
                                             &Extension->DmaMapRegisters);
    if (Extension->DmaAdapter == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Extension->DmaAdapter->DmaOperations == NULL ||
        Extension->DmaAdapter->DmaOperations->AllocateCommonBuffer == NULL ||
        Extension->DmaAdapter->DmaOperations->FreeCommonBuffer == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }

    Extension->BounceBufferLength = MESON_BOUNCE_BUFFER_SIZE;
    Extension->BounceBuffer = Extension->DmaAdapter->DmaOperations->AllocateCommonBuffer(
        Extension->DmaAdapter,
        Extension->BounceBufferLength,
        &Extension->BounceLogical,
        FALSE);
    if (Extension->BounceBuffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if ((Extension->BounceLogical.QuadPart & 3) != 0 ||
        (ULONGLONG)Extension->BounceLogical.QuadPart + Extension->BounceBufferLength - 1 > MAXULONG)
    {
        DPRINT1("[MESON] DMA buffer address 0x%I64x is not 32-bit addressable\n",
                Extension->BounceLogical.QuadPart);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(Extension->BounceBuffer, Extension->BounceBufferLength);

    Extension->Descriptors = Extension->DmaAdapter->DmaOperations->AllocateCommonBuffer(
        Extension->DmaAdapter,
        MESON_DESCRIPTOR_BUFFER_SIZE,
        &Extension->DescriptorsLogical,
        FALSE);
    if (Extension->Descriptors == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if ((Extension->DescriptorsLogical.QuadPart & 3) != 0 ||
        (ULONGLONG)Extension->DescriptorsLogical.QuadPart + MESON_DESCRIPTOR_BUFFER_SIZE - 1 > MAXULONG)
    {
        DPRINT1("[MESON] descriptor buffer address 0x%I64x is not usable\n",
                Extension->DescriptorsLogical.QuadPart);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    RtlZeroMemory(Extension->Descriptors, MESON_DESCRIPTOR_BUFFER_SIZE);
    return STATUS_SUCCESS;
}

static ULONG
MesonClockDivider(_In_ ULONG ClockHz, _In_ ULONG TargetClockKhz)
{
    ULONGLONG TargetHz;
    ULONG Divider;

    if (TargetClockKhz == 0)
    {
        return 0;
    }

    TargetHz = (ULONGLONG)TargetClockKhz * 1000;
    Divider = (ULONG)(((ULONGLONG)ClockHz + TargetHz - 1) / TargetHz);
    if (Divider == 0)
    {
        Divider = 1;
    }
    return min(Divider, MESON_CLOCK_DIV_MASK);
}

NTSTATUS
MesonMmcSetClock(_In_ PFDO_EXTENSION FdoExtension, _In_ ULONG TargetClockKhz)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    ULONG Config;
    ULONG Clock;
    ULONG Divider;
    ULONG ActualClockKhz;
    ULONG Source;
    ULONG SourceHz;

    if (Extension == NULL || FdoExtension->RegisterBase == NULL || Extension->ClockHz == 0)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    Config = MesonRead(FdoExtension, MESON_CONFIG);
    MesonWrite(FdoExtension, MESON_CONFIG, Config | MESON_CONFIG_STOP_CLOCK);
    if (TargetClockKhz == 0)
    {
        InterlockedExchange(&FdoExtension->CurrentClockKhz, 0);
        return STATUS_SUCCESS;
    }

    /*
     * The crystal-derived input covers identification and 25 MHz default
     * speed. Anything faster than it can deliver at divider 1 switches the
     * controller's own mux to fclk_div2; the source changes while the clock
     * is stopped.
     */
    if (Extension->HighSpeedCapable &&
        (ULONGLONG)TargetClockKhz * 1000 > Extension->ClockHz)
    {
        Source = MESON_CLOCK_SOURCE_CLKIN1;
        SourceHz = MESON_FCLK_DIV2_HZ;
    }
    else
    {
        Source = MESON_CLOCK_SOURCE_CLKIN0;
        SourceHz = Extension->ClockHz;
    }

    Divider = MesonClockDivider(SourceHz, TargetClockKhz);
    if (Divider == 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Clock = MESON_CLOCK_ALWAYS_ON |
            (Source << 6) |
            Divider |
            (MESON_CLOCK_PHASE_180 << 8);
    if (Extension->WifiPowerSequencePresent)
    {
        Clock |= MESON_CLOCK_CARD_IRQ_SLEEP;
    }
    MesonWrite(FdoExtension, MESON_CLOCK, Clock);

    Config &= ~MESON_CONFIG_STOP_CLOCK;
    MesonWrite(FdoExtension, MESON_CONFIG, Config);

    ActualClockKhz = SourceHz / Divider / 1000;
    Extension->CurrentClockSource = Source;
    Extension->CurrentDivider = Divider;
    InterlockedExchange(&FdoExtension->CurrentClockKhz, (LONG)ActualClockKhz);
    return STATUS_SUCCESS;
}

BOOLEAN
MesonMmcUsesCardInterrupt(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);

    return Extension != NULL && Extension->WifiPowerSequencePresent;
}

/* Runs at the interrupt's IRQL, synchronized with MesonMmcInterruptService. */
VOID
MesonMmcSetCardInterrupt(_In_ PFDO_EXTENSION FdoExtension, _In_ BOOLEAN Enable)
{
    ASSERT(FdoExtension->HostType == SdBusHostMeson);
    ASSERT(FdoExtension->RegisterBase != NULL);
    ASSERT(!Enable || MesonMmcUsesCardInterrupt(FdoExtension));

    MesonWrite(FdoExtension, MESON_IRQ_ENABLE, Enable ? MESON_IRQ_CARD : 0);
}

/* Commands are polled, so the card is the only enabled source. It stays masked until the function driver acknowledges. */
BOOLEAN
NTAPI
MesonMmcInterruptService(_In_ PKINTERRUPT Interrupt, _In_ PVOID ServiceContext)
{
    PFDO_EXTENSION FdoExtension = (PFDO_EXTENSION)ServiceContext;

    UNREFERENCED_PARAMETER(Interrupt);
    ASSERT(FdoExtension->HostType == SdBusHostMeson);
    ASSERT(FdoExtension->RegisterBase != NULL);

    if (!(MesonRead(FdoExtension, MESON_IRQ_ENABLE) & MESON_IRQ_CARD) ||
        !(MesonRead(FdoExtension, MESON_STATUS) & MESON_IRQ_CARD))
    {
        return FALSE;
    }

    MesonWrite(FdoExtension, MESON_IRQ_ENABLE, 0);
    MesonWrite(FdoExtension, MESON_STATUS, MESON_IRQ_CARD);
    InterlockedOr((volatile LONG *)&FdoExtension->PendingInterruptStatus, SDHCI_INT_CARD_INTERRUPT);
    KeInsertQueueDpc(&FdoExtension->CardDetectDpc, NULL, NULL);
    return TRUE;
}

VOID
MesonMmcSetBusWidth(_In_ PFDO_EXTENSION FdoExtension, _In_ UCHAR BusWidth)
{
    ULONG Config = MesonRead(FdoExtension, MESON_CONFIG);
    ULONG Width = MESON_CONFIG_BUS_WIDTH_1;

    if (BusWidth == 8 && MesonGetExtension(FdoExtension)->BusWidth >= 8)
    {
        Width = MESON_CONFIG_BUS_WIDTH_8;
        FdoExtension->CurrentBusWidth = 8;
    }
    else if (BusWidth == 4 && MesonGetExtension(FdoExtension)->BusWidth >= 4)
    {
        Width = MESON_CONFIG_BUS_WIDTH_4;
        FdoExtension->CurrentBusWidth = 4;
    }
    else
    {
        FdoExtension->CurrentBusWidth = 1;
    }

    Config = (Config & ~MESON_CONFIG_BUS_WIDTH_MASK) | Width;
    MesonWrite(FdoExtension, MESON_CONFIG, Config);
}

NTSTATUS
MesonMmcInitializeController(_In_ PFDO_EXTENSION FdoExtension)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    ULONG Config;
    NTSTATUS Status;

    if (Extension == NULL || Extension->ClockHz == 0 || FdoExtension->RegisterLength < 0x98)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Status = MesonEnablePlatformControls(FdoExtension, Extension);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = MesonConfigureCardDetect(Extension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[MESON] card-detect GPIO setup failed (0x%08lx)\n", Status);
        return Status;
    }

    Status = MesonEnableWifiPowerSequence(Extension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[MESON] Wi-Fi SDIO power sequence setup failed (0x%08lx)\n", Status);
        return Status;
    }

    Status = MesonRunEmmcResetSequence(Extension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[MESON] eMMC reset sequence setup failed (0x%08lx)\n", Status);
        return Status;
    }

    Status = MesonInitializeDma(FdoExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[MESON] DMA bounce buffer initialization failed (0x%08lx)\n", Status);
        return Status;
    }

    FdoExtension->SpecVersion = SDHCI_SPEC_300;
    FdoExtension->HostCapabilities = SDHCI_CAP_VOLTAGE_330 |
                                    ((Extension->ClockHz / 1000000) << SDHCI_CAP_BASE_CLK_SHIFT);
    if (Extension->BusWidth >= 8)
    {
        FdoExtension->HostCapabilities |= SDHCI_CAP_8BIT_SUPPORT;
    }
    FdoExtension->HostCapabilities2 = 0;
    FdoExtension->MaxClockFrequency = Extension->ClockHz / 1000;
    if (Extension->HighSpeedCapable)
    {
        FdoExtension->HostCapabilities |= SDHCI_CAP_HIGH_SPEED;
        FdoExtension->MaxClockFrequency = min(Extension->MaxFrequencyHz, 52000000UL) / 1000;
    }
    FdoExtension->UseAdma2 = FALSE;
    FdoExtension->UseSdma = FALSE;
    FdoExtension->CurrentBusWidth = 1;
    InterlockedExchange(&FdoExtension->CurrentClockKhz, 0);
    InterlockedExchange(&FdoExtension->CommandInterruptStatus, 0);

    /* On SC2 every other controller register hangs the CPU until this clock runs. */
    MesonWrite(FdoExtension, MESON_CLOCK,
               MESON_CLOCK_ALWAYS_ON | MESON_CLOCK_DIV_MASK | (MESON_CLOCK_PHASE_180 << 8));
    MesonWrite(FdoExtension, MESON_START, 0);
    MesonWrite(FdoExtension, MESON_IRQ_ENABLE, 0);
    MesonWrite(FdoExtension, MESON_STATUS, MESON_IRQ_ALL);
    Config = (8UL << 8) | (4UL << 12) | (9UL << 4) | MESON_CONFIG_ERROR_ABORT;
    MesonWrite(FdoExtension, MESON_CONFIG, Config);
    MesonMmcSetBusWidth(FdoExtension, 1);

    Status = MesonMmcSetClock(FdoExtension, SD_INIT_CLOCK_KHZ);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = MesonCompleteWifiPowerSequence(Extension);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    DPRINT1("[MESON] controller initialized, %lu kHz identification clock, DMA at 0x%I64x\n",
            (ULONG)FdoExtension->CurrentClockKhz,
            Extension->BounceLogical.QuadPart);
    return STATUS_SUCCESS;
}

NTSTATUS
MesonMmcReset(_In_ PFDO_EXTENSION FdoExtension)
{
    ULONG Budget = SD_CMD_TIMEOUT_MS * 100;
    ULONG Status;

    if (FdoExtension->RegisterBase == NULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    MesonWrite(FdoExtension, MESON_START, 0);
    do
    {
        Status = MesonRead(FdoExtension, MESON_STATUS);
        if (!(Status & (MESON_STATUS_BUSY | MESON_STATUS_DESC_BUSY)))
        {
            MesonWrite(FdoExtension, MESON_STATUS, MESON_IRQ_ALL);
            InterlockedExchange(&FdoExtension->CommandInterruptStatus, 0);
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(MESON_POLL_INTERVAL_US);
    } while (--Budget != 0);

    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
MesonStatusToNtStatus(_In_ ULONG Status)
{
    if (Status & MESON_IRQ_TIMEOUT_MASK)
    {
        return (Status & MESON_IRQ_RESP_TIMEOUT) ? STATUS_SD_CMD_TIMEOUT : STATUS_SD_DATA_TIMEOUT;
    }
    if (Status & MESON_IRQ_RESP_ERROR)
    {
        return STATUS_SD_CMD_CRC_ERROR;
    }
    if (Status & (MESON_IRQ_RX_ERROR_MASK | MESON_IRQ_TX_ERROR))
    {
        return STATUS_SD_DATA_CRC_ERROR;
    }
    if (Status & MESON_IRQ_DESC_ERROR)
    {
        return STATUS_SD_IO_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
MesonWaitForCompletion(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ ULONG Wanted,
    _In_ ULONG TimeoutMs)
{
    ULONG Budget = TimeoutMs * 100;

    while (Budget != 0)
    {
        ULONG Status = MesonRead(FdoExtension, MESON_STATUS) & MESON_IRQ_ALL;
        NTSTATUS Result;

        if (Status & MESON_IRQ_ALL)
        {
            MesonWrite(FdoExtension, MESON_STATUS, Status);
            Result = MesonStatusToNtStatus(Status);
            if (!NT_SUCCESS(Result))
            {
                return Result;
            }
            if (Status & Wanted)
            {
                return STATUS_SUCCESS;
            }
        }

        KeStallExecutionProcessor(MESON_POLL_INTERVAL_US);
        Budget--;
    }
    return STATUS_IO_TIMEOUT;
}

static ULONG
MesonResponseConfig(_In_ USHORT CommandFlags)
{
    ULONG Config = 0;

    if ((CommandFlags & SDHCI_CMD_RESP_MASK) == SDHCI_CMD_RESP_NONE)
    {
        Config |= MESON_CMD_CFG_NO_RESPONSE;
    }
    else
    {
        Config |= MESON_CMD_CFG_RESPONSE_PRESENT;
        if ((CommandFlags & SDHCI_CMD_RESP_MASK) == SDHCI_CMD_RESP_136)
        {
            Config |= MESON_CMD_CFG_RESPONSE_128;
        }
        if (!(CommandFlags & SDHCI_CMD_CRC_CHECK))
        {
            Config |= MESON_CMD_CFG_RESPONSE_NO_CRC;
        }
        if ((CommandFlags & SDHCI_CMD_RESP_MASK) == SDHCI_CMD_RESP_48_BUSY)
        {
            Config |= MESON_CMD_CFG_R1B;
        }
    }

    return Config;
}

static VOID
MesonReadResponse(_In_ PFDO_EXTENSION FdoExtension, _In_ USHORT CommandFlags, _Out_opt_ PULONG Response)
{
    if (Response == NULL || (CommandFlags & SDHCI_CMD_RESP_MASK) == SDHCI_CMD_RESP_NONE)
    {
        return;
    }

    if ((CommandFlags & SDHCI_CMD_RESP_MASK) == SDHCI_CMD_RESP_136)
    {
        Response[0] = MesonRead(FdoExtension, MESON_CMD_RESPONSE3);
        Response[1] = MesonRead(FdoExtension, MESON_CMD_RESPONSE2);
        Response[2] = MesonRead(FdoExtension, MESON_CMD_RESPONSE1);
        Response[3] = MesonRead(FdoExtension, MESON_CMD_RESPONSE);
    }
    else
    {
        Response[0] = MesonRead(FdoExtension, MESON_CMD_RESPONSE);
    }
}

static NTSTATUS
MesonIssueCommand(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ UCHAR CommandIndex,
    _In_ ULONG Argument,
    _In_ USHORT CommandFlags,
    _In_ BOOLEAN HasData,
    _In_ BOOLEAN IsRead,
    _In_ ULONG DataLength,
    _In_ ULONG BlockSize,
    _In_ ULONG BlockCount,
    _In_ ULONG DataPhysicalAddress,
    _Out_opt_ PULONG Response)
{
    ULONG Config;
    ULONG DataConfig = 0;
    ULONG Status;
    NTSTATUS Result;

    Result = MesonMmcReset(FdoExtension);
    if (!NT_SUCCESS(Result))
    {
        return Result;
    }

    MesonWrite(FdoExtension, MESON_STATUS, MESON_IRQ_ALL);
    Config = ((ULONG)CommandIndex << MESON_CMD_CFG_COMMAND_SHIFT) |
             MESON_CMD_CFG_OWNER |
             MESON_CMD_CFG_END_OF_CHAIN |
             MesonResponseConfig(CommandFlags);

    if (HasData)
    {
        if (BlockCount > 1)
        {
            ULONG BlockLog2 = 0;
            ULONG Value = BlockSize;

            while (Value > 1)
            {
                Value >>= 1;
                BlockLog2++;
            }
            DataConfig = MesonRead(FdoExtension, MESON_CONFIG);
            DataConfig &= ~MESON_CONFIG_BLOCK_LENGTH_MASK;
            DataConfig |= (BlockLog2 << 4) & MESON_CONFIG_BLOCK_LENGTH_MASK;
            MesonWrite(FdoExtension, MESON_CONFIG, DataConfig);
            Config |= MESON_CMD_CFG_BLOCK_MODE | (BlockCount & MESON_CMD_CFG_LENGTH_MASK);
        }
        else
        {
            Config |= DataLength & MESON_CMD_CFG_LENGTH_MASK;
        }

        Config |= MESON_CMD_CFG_DATA_IO | (12UL << 12);
        if (!IsRead)
        {
            Config |= MESON_CMD_CFG_DATA_WRITE;
        }
        MesonWrite(FdoExtension,
                   MESON_CMD_DATA,
                   DataPhysicalAddress & MESON_CMD_DATA_ADDRESS_MASK);
    }
    else
    {
        Config |= (10UL << 12);
        MesonWrite(FdoExtension, MESON_CMD_DATA, 0);
    }

    if (HasData && BlockCount > MESON_MAX_BLOCKS_PER_COMMAND)
    {
        /*
         * One command can carry at most 511 blocks, so longer transfers run
         * as a descriptor chain: the first descriptor issues the command and
         * every later one only continues the data phase.
         */
        PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
        ULONG Remaining = BlockCount;
        ULONG Index = 0;
        ULONG Address = DataPhysicalAddress;

        if (Extension == NULL || Extension->Descriptors == NULL ||
            (BlockCount + MESON_MAX_BLOCKS_PER_COMMAND - 1) / MESON_MAX_BLOCKS_PER_COMMAND >
                MESON_DESCRIPTOR_BUFFER_SIZE / sizeof(MESON_DESCRIPTOR))
        {
            return STATUS_INVALID_BUFFER_SIZE;
        }

        Config &= ~(MESON_CMD_CFG_LENGTH_MASK | MESON_CMD_CFG_END_OF_CHAIN);
        while (Remaining != 0)
        {
            ULONG Blocks = min(Remaining, MESON_MAX_BLOCKS_PER_COMMAND);
            PMESON_DESCRIPTOR Descriptor = &Extension->Descriptors[Index];

            Descriptor->CommandConfig = Config | Blocks | (Index != 0 ? MESON_CMD_CFG_NO_CMD : 0);
            Descriptor->CommandArgument = Argument;
            Descriptor->CommandData = Address & MESON_CMD_DATA_ADDRESS_MASK;
            Descriptor->CommandResponse = 0;
            Address += Blocks * BlockSize;
            Remaining -= Blocks;
            Index++;
        }
        Extension->Descriptors[Index - 1].CommandConfig |= MESON_CMD_CFG_END_OF_CHAIN;
        KeMemoryBarrier();
        MesonWrite(FdoExtension,
                   MESON_START,
                   ((ULONG)Extension->DescriptorsLogical.QuadPart & MESON_START_DESC_ADDRESS_MASK) |
                       MESON_START_DESC_BUSY);
    }
    else
    {
        MesonWrite(FdoExtension, MESON_CMD_CONFIG, Config);
        MesonWrite(FdoExtension, MESON_CMD_RESPONSE, 0);
        KeMemoryBarrier();
        MesonWrite(FdoExtension, MESON_CMD_ARGUMENT, Argument);
    }

    Result = MesonWaitForCompletion(FdoExtension,
                                    HasData ? MESON_IRQ_END_OF_CHAIN :
                                              (MESON_IRQ_END_OF_CHAIN | MESON_IRQ_RESP_STATUS),
                                    HasData ? MESON_DATA_TIMEOUT_MS : MESON_COMMAND_TIMEOUT_MS);
    if (!NT_SUCCESS(Result))
    {
        Status = MesonRead(FdoExtension, MESON_STATUS) & MESON_IRQ_ALL;
        DPRINT1("[MESON] CMD%u completion failed 0x%08lx, status 0x%08lx\n",
                CommandIndex, Result, Status);
        (VOID)MesonMmcReset(FdoExtension);
        return Result;
    }

    MesonReadResponse(FdoExtension, CommandFlags, Response);
    return STATUS_SUCCESS;
}

NTSTATUS
MesonMmcSendCommand(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ UCHAR CommandIndex,
    _In_ ULONG Argument,
    _In_ USHORT CommandFlags,
    _Out_opt_ PULONG Response)
{
    return MesonIssueCommand(FdoExtension,
                             CommandIndex,
                             Argument,
                             CommandFlags,
                             FALSE,
                             TRUE,
                             0,
                             0,
                             0,
                             0,
                             Response);
}

NTSTATUS
MesonMmcExecuteDataCommand(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ UCHAR CommandIndex,
    _In_ ULONG Argument,
    _In_ USHORT CommandFlags,
    _In_ BOOLEAN IsRead,
    _In_ BOOLEAN SendStopCommand,
    _Inout_updates_bytes_(DataLength) PVOID Buffer,
    _In_ ULONG DataLength,
    _Out_opt_ PULONG Response)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    ULONG ResponseWord = 0;
    NTSTATUS Status;

    if (Extension == NULL || Buffer == NULL || DataLength == 0 ||
        DataLength > Extension->BounceBufferLength)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (!IsRead)
    {
        RtlCopyMemory(Extension->BounceBuffer, Buffer, DataLength);
        KeMemoryBarrier();
    }

    Status = MesonIssueCommand(FdoExtension,
                               CommandIndex,
                               Argument,
                               CommandFlags,
                               TRUE,
                               IsRead,
                               DataLength,
                               DataLength,
                               1,
                               (ULONG)Extension->BounceLogical.QuadPart,
                               &ResponseWord);
    if (Response != NULL)
    {
        Response[0] = ResponseWord;
    }
    if (NT_SUCCESS(Status) && IsRead)
    {
        KeMemoryBarrier();
        RtlCopyMemory(Buffer, Extension->BounceBuffer, DataLength);
    }
    if (NT_SUCCESS(Status) && SendStopCommand)
    {
        Status = MesonMmcSendCommand(FdoExtension,
                                     SDCMD_STOP_TRANSMISSION,
                                     0,
                                     SDHCI_CMD_RESP_48_BUSY | SDHCI_CMD_CRC_CHECK |
                                         SDHCI_CMD_INDEX_CHECK,
                                     NULL);
    }
    return Status;
}

NTSTATUS
MesonMmcExecuteRequest(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ PSDCMD_DESCRIPTOR CmdDesc,
    _In_ ULONG Argument,
    _Inout_opt_ PMDL Mdl,
    _In_ ULONG DataLength,
    _In_ ULONG BlockSize,
    _In_ USHORT RequestFlags,
    _Out_opt_ PULONG Response)
{
    PSDBUS_MESON_EXTENSION Extension = MesonGetExtension(FdoExtension);
    BOOLEAN HasData;
    BOOLEAN IsRead;
    BOOLEAN SendStop;
    PVOID Buffer;
    ULONG BlockCount;
    ULONG ResponseWord = 0;
    USHORT CommandFlags;
    NTSTATUS Status;

    if (Extension == NULL || CmdDesc == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    HasData = (DataLength != 0 && Mdl != NULL && CmdDesc->TransferType != SDTT_CMD_ONLY);
    CommandFlags = SdBusResponseTypeToFlags(CmdDesc->ResponseType);
    if (!HasData)
    {
        if ((RequestFlags & SDRP_FLAG_WAIT_FOR_BUSY) &&
            (CommandFlags & SDHCI_CMD_RESP_MASK) == SDHCI_CMD_RESP_48)
        {
            CommandFlags = (USHORT)((CommandFlags & ~SDHCI_CMD_RESP_MASK) | SDHCI_CMD_RESP_48_BUSY);
        }
        return MesonMmcSendCommand(FdoExtension,
                                   (UCHAR)CmdDesc->Cmd,
                                   Argument,
                                   CommandFlags,
                                   Response);
    }

    if (BlockSize == 0 || DataLength % BlockSize != 0 ||
        DataLength > Extension->BounceBufferLength ||
        (DataLength > MmGetMdlByteCount(Mdl)))
    {
        return STATUS_INVALID_BUFFER_SIZE;
    }
    BlockCount = DataLength / BlockSize;
    if ((BlockSize & (BlockSize - 1)) != 0 &&
        (BlockCount != 1 || DataLength > MESON_CMD_CFG_LENGTH_MASK))
    {
        return STATUS_INVALID_BUFFER_SIZE;
    }
    if (BlockCount == 0)
    {
        return STATUS_INVALID_BUFFER_SIZE;
    }

    Buffer = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
    if (Buffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    IsRead = (CmdDesc->TransferDirection == SDTD_READ);
    SendStop = (CmdDesc->TransferType == SDTT_MULTI_BLOCK);
    if (!IsRead)
    {
        RtlCopyMemory(Extension->BounceBuffer, Buffer, DataLength);
        KeMemoryBarrier();
    }

    Status = MesonIssueCommand(FdoExtension,
                               (UCHAR)CmdDesc->Cmd,
                               Argument,
                               CommandFlags,
                               TRUE,
                               IsRead,
                               DataLength,
                               BlockSize,
                               BlockCount,
                               (ULONG)Extension->BounceLogical.QuadPart,
                               &ResponseWord);
    if (Response != NULL)
    {
        Response[0] = ResponseWord;
    }

    if (NT_SUCCESS(Status) && IsRead)
    {
        KeMemoryBarrier();
        RtlCopyMemory(Buffer, Extension->BounceBuffer, DataLength);
    }

    if (NT_SUCCESS(Status) && SendStop)
    {
        Status = MesonMmcSendCommand(FdoExtension,
                                     SDCMD_STOP_TRANSMISSION,
                                     0,
                                     SDHCI_CMD_RESP_48_BUSY | SDHCI_CMD_CRC_CHECK |
                                         SDHCI_CMD_INDEX_CHECK,
                                     NULL);
    }
    return Status;
}
