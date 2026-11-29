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
#define MESON_CLOCK_SOURCE_CLKIN0       0UL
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

#define MESON_START                     0x040
#define MESON_START_DESC_BUSY           (1UL << 1)

#define MESON_CONFIG                    0x044
#define MESON_CONFIG_BUS_WIDTH_MASK     0x00000003UL
#define MESON_CONFIG_BUS_WIDTH_1        0UL
#define MESON_CONFIG_BUS_WIDTH_4        1UL
#define MESON_CONFIG_BUS_WIDTH_8        2UL
#define MESON_CONFIG_BLOCK_LENGTH_MASK  0x000000F0UL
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
#define MESON_BOUNCE_BUFFER_SIZE        (256UL * 1024)
#define MESON_MAX_BLOCKS_PER_COMMAND    511UL
#define MESON_COMMAND_TIMEOUT_MS        1024UL
#define MESON_DATA_TIMEOUT_MS           4096UL
#define MESON_POLL_INTERVAL_US          10UL

typedef struct _SDBUS_MESON_EXTENSION
{
    SDBUS_HARDWARE_EXTENSION Header;
    ULONG BusWidth;
    ULONG ClockHz;
    ULONG CurrentClockSource;
    ULONG CurrentDivider;
    PDMA_ADAPTER DmaAdapter;
    ULONG DmaMapRegisters;
    PVOID BounceBuffer;
    PHYSICAL_ADDRESS BounceLogical;
    ULONG BounceBufferLength;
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

    Provider = FdtDriverFindPhandle(Tree, Phandle);
    if (Provider == FDT_NO_NODE)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Compatible = FdtGetProperty(&Tree->Fdt, Provider, "compatible", &Length);
    if (Compatible == NULL ||
        (!FdtStringListContains(Compatible, Length, "amlogic,sm1-clkc") &&
         !FdtStringListContains(Compatible, Length, "amlogic,g12a-clkc")))
    {
        return STATUS_NOT_SUPPORTED;
    }

    Parent = FdtDriverFindParentNode(Tree, Provider);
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
    if (Resets == NULL)
    {
        Status = STATUS_SUCCESS;
        goto Exit;
    }
    if (Length < 2 * sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }
    ResetPhandle = FdtReadBigEndian32(Resets);
    ResetId = FdtReadBigEndian32(Resets + sizeof(ULONG));
    Status = MesonMapResetProvider(&Tree, ResetPhandle, ResetId, Extension);

Exit:
    FdtDriverClose(&Tree);
    return Status;
}

static NTSTATUS
MesonEnablePlatformControls(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ PSDBUS_MESON_EXTENSION Extension)
{
    PUCHAR ClockRegisters = Extension->ClockRegisters;
    PUCHAR ResetRegisters = Extension->ResetRegisters;
    ULONG ResetOffset = MESON_RESET_LEVEL_OFFSET + (Extension->ResetId / 32) * sizeof(ULONG);
    ULONG ResetMask = 1UL << (Extension->ResetId % 32);
    ULONG Value;

    if (ClockRegisters == NULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (ResetRegisters != NULL)
    {
        Value = READ_REGISTER_ULONG((PULONG)(ResetRegisters + ResetOffset));
        WRITE_REGISTER_ULONG((PULONG)(ResetRegisters + ResetOffset), Value & ~ResetMask);
        KeStallExecutionProcessor(10);
        Value = READ_REGISTER_ULONG((PULONG)(ResetRegisters + ResetOffset));
        WRITE_REGISTER_ULONG((PULONG)(ResetRegisters + ResetOffset), Value | ResetMask);
    }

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
    DPRINT1("[MESON] enabled G12A/SM1 core/input clocks and deasserted reset for host at %p\n",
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

    Divider = MesonClockDivider(Extension->ClockHz, TargetClockKhz);
    if (Divider == 0)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Clock = MESON_CLOCK_ALWAYS_ON |
            (MESON_CLOCK_SOURCE_CLKIN0 << 6) |
            Divider |
            (MESON_CLOCK_PHASE_180 << 8);
    MesonWrite(FdoExtension, MESON_CLOCK, Clock);

    Config &= ~MESON_CONFIG_STOP_CLOCK;
    MesonWrite(FdoExtension, MESON_CONFIG, Config);

    ActualClockKhz = Extension->ClockHz / Divider / 1000;
    Extension->CurrentClockSource = MESON_CLOCK_SOURCE_CLKIN0;
    Extension->CurrentDivider = Divider;
    InterlockedExchange(&FdoExtension->CurrentClockKhz, (LONG)ActualClockKhz);
    return STATUS_SUCCESS;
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
    FdoExtension->UseAdma2 = FALSE;
    FdoExtension->UseSdma = FALSE;
    FdoExtension->CurrentBusWidth = 1;
    InterlockedExchange(&FdoExtension->CurrentClockKhz, 0);
    InterlockedExchange(&FdoExtension->CommandInterruptStatus, 0);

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

    MesonWrite(FdoExtension, MESON_CMD_CONFIG, Config);
    MesonWrite(FdoExtension, MESON_CMD_RESPONSE, 0);
    KeMemoryBarrier();
    MesonWrite(FdoExtension, MESON_CMD_ARGUMENT, Argument);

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
        (DataLength > MmGetMdlByteCount(Mdl)) ||
        (BlockSize & (BlockSize - 1)) != 0)
    {
        return STATUS_INVALID_BUFFER_SIZE;
    }
    BlockCount = DataLength / BlockSize;
    if (BlockCount == 0 || BlockCount > MESON_MAX_BLOCKS_PER_COMMAND)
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
