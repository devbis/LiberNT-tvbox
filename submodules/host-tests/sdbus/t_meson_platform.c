/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The Meson SDIO host powers the radio of each board through the clocks and pins of its own SoC
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bus/sd/sdbus.h"

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
static PVOID HostMap(PHYSICAL_ADDRESS Physical, SIZE_T Size);
static VOID HostUnmap(PVOID Address, SIZE_T Size);
static VOID HostDelay(PLARGE_INTEGER Interval);
static VOID HostFlush(PMDL Mdl, BOOLEAN ReadOperation, BOOLEAN DmaOperation);
#undef KeFlushIoBuffers
#define KeFlushIoBuffers(Mdl, ReadOperation, DmaOperation) HostFlush(Mdl, ReadOperation, DmaOperation)
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define MmMapIoSpace(Physical, Size, Caching) HostMap(Physical, Size)
#define MmUnmapIoSpace(Address, Size) HostUnmap(Address, Size)
#define KeDelayExecutionThread(Mode, Alertable, Interval) (HostDelay(Interval), STATUS_SUCCESS)

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "drivers/bus/sd/meson.c"
#include <stdio.h>
#include <hostrt.h>

typedef struct _HOST_WINDOW { ULONG64 Physical; SIZE_T Size; PULONG Registers; } HOST_WINDOW;
typedef struct _HOST_REGISTER { ULONG64 Physical; ULONG FromOnes, FromZeros; } HOST_REGISTER;
typedef struct _HOST_CELL { ULONG64 Physical; ULONG After; } HOST_CELL;
typedef struct _HOST_BOARD
{
    PCSTR File, Host;
    ULONG64 CardInput;
    ULONG CardPin;
    ULONG64 ResetOutput;
    ULONG ResetMask;
    const HOST_REGISTER *Expected;
    ULONG ExpectedCount;
} HOST_BOARD;

static HOST_WINDOW Windows[16];
static HOST_CELL Memory[64];
static ULONG WindowCount, MemoryCount, Delays, Fill;
static const HOST_BOARD *Board;
static UCHAR Tree[131072];

static HOST_CELL *At(ULONG64 Physical)
{
    ULONG Index;

    for (Index = 0; Index < MemoryCount; ++Index)
        if (Memory[Index].Physical == Physical)
            return &Memory[Index];
    HOST_CHECK(MemoryCount < RTL_NUMBER_OF(Memory));
    Memory[MemoryCount].Physical = Physical;
    Memory[MemoryCount].After = Fill;
    return &Memory[MemoryCount++];
}

static ULONG64 PhysicalOf(PULONG Register)
{
    for (ULONG Index = 0; Index < WindowCount; ++Index)
        if (Windows[Index].Registers != NULL && Register >= Windows[Index].Registers &&
            Register < Windows[Index].Registers + Windows[Index].Size / 4)
            return Windows[Index].Physical + (ULONG64)(Register - Windows[Index].Registers) * 4;
    HOST_CHECK_MSG(FALSE, "access outside every mapping");
    return 0;
}

static ULONG64 Controller;

static VOID CheckControllerClock(ULONG64 Physical)
{
    if (Controller == 0 || Physical <= Controller || Physical >= Controller + 0x1000)
        return;
    HOST_CHECK_MSG((At(Controller)->After & MESON_CLOCK_DIV_MASK) != 0,
                   "register 0x%llx is used before the controller clock runs", (unsigned long long)Physical);
}

typedef struct _HOST_CARD
{
    BOOLEAN Present, AllGood, NoStrobe, NoHighSpeed;
    UCHAR Timing, Width;
    ULONG FirstGood, GoodCount, Writes, FastReads;
    PUCHAR Buffer;
} HOST_CARD;

static HOST_CARD Card;
static ULONG CardRun(ULONG Config, ULONG Argument);
static ULONG ChainRun(ULONG Start);

static ULONG HostRead(PULONG Register)
{
    CheckControllerClock(PhysicalOf(Register));
    return At(PhysicalOf(Register))->After;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    ULONG64 Physical = PhysicalOf(Register);

    CheckControllerClock(Physical);
    if (Card.Present && Physical == Controller + MESON_STATUS)
        Value = At(Physical)->After & ~Value;
    At(Physical)->After = Value;
    if (Card.Present && Physical == Controller + MESON_CMD_ARGUMENT)
        At(Controller + MESON_STATUS)->After = CardRun(At(Controller + MESON_CMD_CONFIG)->After, Value);
    if (Card.Present && Physical == Controller + MESON_START && (Value & MESON_START_DESC_BUSY))
        At(Controller + MESON_STATUS)->After = ChainRun(Value);
}

NTSTATUS SdBusR1Status(ULONG Response)
{
    return (Response & SD_STATUS_ERROR_MASK) ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS;
}

USHORT SdBusResponseTypeToFlags(SD_RESPONSE_TYPE ResponseType)
{
    HOST_CHECK(ResponseType == SDRT_1);
    return SDHCI_CMD_RESP_48 | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_INDEX_CHECK;
}

static BOOLEAN CardDataArrives(VOID)
{
    ULONG Divider = At(Controller)->After & MESON_CLOCK_DIV_MASK;
    ULONG Adjust = At(Controller + MESON_ADJUST)->After, Strobe = (At(Controller + MESON_INTF3)->After >> 12) & 0x3F;

    if (Card.Timing == EMMC_TIMING_HS200)
    {
        ULONG Delay = (Adjust >> 16) & 0x3F, Line = (At(Controller + MESON_DELAY1)->After >> 6) & 0x3F;

        HOST_CHECK_MSG((Adjust & (1UL << 13)) && Delay < Divider, "sampling point %u of %u", (unsigned)Delay, (unsigned)Divider);
        if (Card.AllGood)
            return Line < 20 || Delay != 3;
        return (Delay + Divider - Card.FirstGood) % Divider < Card.GoodCount;
    }
    if (Card.Timing == EMMC_TIMING_HS400)
        return !Card.NoStrobe && (Adjust & (1UL << 15)) && Strobe >= 10 && Strobe < 30;
    if (Card.Timing == EMMC_TIMING_HIGH_SPEED && ((At(Controller)->After >> 6) & 3) == 1)
        return !Card.NoHighSpeed && Adjust == (1UL << 13);
    return TRUE;
}

static ULONG CardRun(ULONG Config, ULONG Argument)
{
    ULONG Command = (Config >> 24) & 0x3F, Clock = At(Controller)->After, Delay = At(Controller + MESON_DELAY2)->After >> 24;
    ULONG Khz = 1000000 / (Clock & 0x3F);
    BOOLEAN Ddr = (At(Controller + MESON_CONFIG)->After & (1UL << 2)) != 0;

    HOST_CHECK_MSG(((Clock >> 6) & 3) == 1 || Khz >= 1000000 / 63, "clock 0x%x", (unsigned)Clock);
    if (Config & MESON_CMD_CFG_DATA_WRITE)
        ++Card.Writes;
    At(Controller + MESON_CMD_RESPONSE)->After = 0x900;
    if (Card.Timing == EMMC_TIMING_HS400 && Ddr)
    {
        HOST_CHECK((Clock & 0x3F0FC0) == ((10UL << 16) | (1UL << 6)) && Khz / 2 <= 150000);
        HOST_CHECK(At(Controller + MESON_IRQ_ENABLE)->After & (1UL << 17));
        HOST_CHECK(At(Controller + MESON_INTF3)->After & (1UL << 22));
        if (Delay < 5 || Delay >= 45)
            return MESON_IRQ_RESP_ERROR;
    }
    switch (Command)
    {
        case SDCMD_SWITCH_FUNC:
            if (((Argument >> 16) & 0xFF) == EMMC_EXT_CSD_HS_TIMING)
            {
                Card.Timing = (Argument >> 8) & 0xFF;
                HOST_CHECK_MSG(Card.Timing != EMMC_TIMING_HS400 || (Card.Width == EMMC_BUS_WIDTH_8_DDR && Khz <= 52000),
                               "HS400 from bus width %u at %u kHz", Card.Width, (unsigned)Khz);
            }
            else
            {
                HOST_CHECK(((Argument >> 16) & 0xFF) == EMMC_EXT_CSD_BUS_WIDTH);
                HOST_CHECK_MSG(Card.Timing == EMMC_TIMING_HIGH_SPEED, "bus width changes in timing %u", Card.Timing);
                Card.Width = (Argument >> 8) & 0xFF;
            }
            break;
        case MESON_CMD_SEND_TUNING_BLOCK:
            HOST_CHECK_MSG(Card.Timing == EMMC_TIMING_HS200 && !Ddr && (Config & 0x1FF) == 128, "CMD21 in timing %u", Card.Timing);
            break;
        case SDCMD_SEND_IF_COND:
            Card.Buffer[EMMC_EXT_CSD_REV] = 8;
            Card.Buffer[EMMC_EXT_CSD_DEVICE_TYPE] = 0x57;
            break;
    }
    if (Config & MESON_CMD_CFG_DATA_IO)
    {
        if (!CardDataArrives())
            return 0x01;
        Card.FastReads += Command == SDCMD_READ_MULTIPLE_BLOCK;
    }
    return MESON_IRQ_END_OF_CHAIN;
}

static PVOID HostMap(PHYSICAL_ADDRESS Physical, SIZE_T Size)
{
    HOST_CHECK(WindowCount < RTL_NUMBER_OF(Windows));
    Windows[WindowCount].Physical = Physical.QuadPart;
    Windows[WindowCount].Size = Size;
    Windows[WindowCount].Registers = calloc(1, Size);
    return Windows[WindowCount++].Registers;
}

static VOID HostUnmap(PVOID Address, SIZE_T Size)
{
    for (ULONG Index = 0; Index < WindowCount; ++Index)
    {
        if (Windows[Index].Registers == Address)
        {
            HOST_CHECK(Windows[Index].Size == Size);
            free(Address);
            Windows[Index].Registers = NULL;
            return;
        }
    }
    HOST_CHECK_MSG(FALSE, "unmaps an unknown address");
}

static VOID HostDelay(PLARGE_INTEGER Interval)
{
    ULONG Reset = At(Board->ResetOutput)->After & Board->ResetMask;

    HOST_CHECK(Interval->QuadPart <= -10 * 10000);
    HOST_CHECK_MSG(Delays == 0 ? Reset == 0 : Reset != 0, "wait %u with the radio %s", (unsigned)Delays, Reset ? "on" : "off");
    ++Delays;
}

static VOID Open(PCSTR File, PCSTR Path, PFDT_DRIVER_TREE Device)
{
    FILE *Stream = fopen(File, "rb");
    ULONG Size;

    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", File);
    Size = (ULONG)fread(Tree, 1, sizeof(Tree), Stream);
    fclose(Stream);
    RtlZeroMemory(Device, sizeof(*Device));
    Device->Blob = Tree;
    HOST_CHECK(FdtOpen(Tree, Size, &Device->Fdt));
    HOST_CHECK_MSG(FdtFindNode(&Device->Fdt, Path, &Device->Node, NULL), "no %s", Path);
    WindowCount = MemoryCount = Delays = 0;
}

static NTSTATUS Map(PFDT_DRIVER_TREE Device, PSDBUS_MESON_EXTENSION Extension)
{
    ULONG Length;
    const UCHAR *Clocks = FdtGetProperty(&Device->Fdt, Device->Node, "clocks", &Length);
    NTSTATUS Status;

    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->ClockHz = MESON_XTAL_CLOCK_HZ;
    HOST_CHECK(Clocks != NULL);
    Status = MesonMapClockProvider(Device, FdtReadBigEndian32(Clocks), Extension);
    if (NT_SUCCESS(Status))
        Status = MesonMapPowerSequence(Device, Extension);
    return Status;
}

static VOID Release(PSDBUS_MESON_EXTENSION Extension)
{
    if (Extension->ClockRegisters != NULL)
        MmUnmapIoSpace(Extension->ClockRegisters, Extension->ClockRegisterLength);
    MesonUnmapGpioRegisters(Extension);
    for (ULONG Index = 0; Index < WindowCount; ++Index)
        HOST_CHECK_MSG(Windows[Index].Registers == NULL, "0x%llx stays mapped", (unsigned long long)Windows[Index].Physical);
}

static VOID TestRadio(const HOST_BOARD *Which, ULONG Before)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;
    ULONG Index, Expected;

    Board = Which;
    Fill = Before;
    Open(Which->File, Which->Host, &Device);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MemoryCount == 0);
    HOST_CHECK(Extension.WifiPowerSequencePresent && Extension.WifiClockPresent && Extension.WifiResetActiveLow);
    HOST_CHECK(Extension.ClockHz == MESON_XTAL_CLOCK_HZ);
    HOST_CHECK(MesonEnablePlatformControls(&Fdo, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonEnableWifiPowerSequence(&Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonCompleteWifiPowerSequence(&Extension) == STATUS_SUCCESS);
    HOST_CHECK(Delays == 2);

    for (Index = 0; Index < MemoryCount; ++Index)
    {
        for (Expected = 0; Expected < Which->ExpectedCount; ++Expected)
            if (Which->Expected[Expected].Physical == Memory[Index].Physical)
                break;
        if (Expected == Which->ExpectedCount)
            HOST_CHECK_MSG(FALSE, "touches 0x%llx: 0x%x", (unsigned long long)Memory[Index].Physical, (unsigned)Memory[Index].After);
        else
            HOST_CHECK_MSG(Memory[Index].After == (Before ? Which->Expected[Expected].FromOnes : Which->Expected[Expected].FromZeros), "0x%llx is 0x%x",
                           (unsigned long long)Memory[Index].Physical, (unsigned)Memory[Index].After);
    }
    HOST_CHECK_MSG(MemoryCount == Which->ExpectedCount, "%u registers", (unsigned)MemoryCount);

    Extension.CardDetectPresent = TRUE;
    Extension.CardDetectPin = Which->CardPin;
    Fdo.HardwareExtension = &Extension;
    At(Which->CardInput)->After = 1UL << 6;
    HOST_CHECK(MesonMmcCardPresent(&Fdo));
    At(Which->CardInput)->After = 0xFFFFFFBF;
    HOST_CHECK(!MesonMmcCardPresent(&Fdo));
    Release(&Extension);
}

static VOID TestControllerClockComesFirst(const HOST_BOARD *Which, ULONG64 Base)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;
    PHYSICAL_ADDRESS Physical;

    Board = Which;
    Fill = 0;
    Open(Which->File, Which->Host, &Device);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    RtlZeroMemory(&Fdo, sizeof(Fdo));
    Physical.QuadPart = Base;
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterLength = 0x800;
    Fdo.RegisterBase = HostMap(Physical, Fdo.RegisterLength);
    Extension.BounceBuffer = &Extension;
    Controller = Base;
    HOST_CHECK(MesonMmcInitializeController(&Fdo) == STATUS_SUCCESS);
    HOST_CHECK(Delays == 2);
    HOST_CHECK(Fdo.CurrentClockKhz != 0 && Fdo.CurrentClockKhz <= SD_INIT_CLOCK_KHZ);
    Controller = 0;
    HostUnmap(Fdo.RegisterBase, Fdo.RegisterLength);
    Release(&Extension);
}

static VOID UseClocks(PFDT_DRIVER_TREE Device, UCHAR HighCore, UCHAR LowCore, UCHAR Input)
{
    ULONG Length;
    PUCHAR Clocks = (PUCHAR)FdtGetProperty(&Device->Fdt, Device->Node, "clocks", &Length);

    HOST_CHECK(Clocks != NULL && Length == 16);
    Clocks[6] = HighCore;
    Clocks[7] = LowCore;
    Clocks[15] = Input;
}

static VOID TestCardSlotClocks(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;

    Fill = 0;
    Open(VONTAR_X4_DTB, "/soc/mmc@fe088000", &Device);
    UseClocks(&Device, 1, 0x12, 0xDF);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonEnablePlatformControls(&Fdo, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(At(0xFE000044)->After == 1UL << 25);
    HOST_CHECK(At(0xFE00016C)->After == 1UL << 23);
    HOST_CHECK(MemoryCount == 2);
    Release(&Extension);
}

static VOID TestEmmc(ULONG Before)
{
    static const HOST_REGISTER Expected[] =
    {
        { 0xFE000044, 0xFFFFFFFF, 0x04000000 }, { 0xFE000168, 0xFFFFF180, 0x00000080 },
        { 0xFE004000, 0x11111111, 0x11111111 }, { 0xFE004004, 0xFF1FF1F1, 0x00100101 },
        { 0xFE00424C, 0xFFFFFEFF, 0x000024FF }, { 0xFE004250, 0xFFFFDFFF, 0x000004FF },
        { 0xFE00425C, 0xFFFFFFFF, 0x0C33FFFF },
    };
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    FDT_DRIVER_TREE Device;
    PHYSICAL_ADDRESS Physical;
    ULONG Index, Found;

    Fill = Before;
    Open(VONTAR_X4_DTB, "/soc/mmc@fe08c000", &Device);
    HOST_CHECK_MSG(FdtGetProperty(&Device.Fdt, Device.Node, "read-only", &Index) != NULL, "Android can be overwritten");
    HOST_CHECK(Map(&Device, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MemoryCount == 0 && Extension.ClockHz == MESON_XTAL_CLOCK_HZ);
    HOST_CHECK(!Extension.WifiPowerSequencePresent && !Extension.EmmcResetSequencePresent);
    RtlZeroMemory(&Fdo, sizeof(Fdo));
    HOST_CHECK(MesonEnablePlatformControls(&Fdo, &Extension) == STATUS_SUCCESS);
    HOST_CHECK(MesonRunEmmcResetSequence(&Extension) == STATUS_SUCCESS);
    for (Index = 0; Index < MemoryCount; ++Index)
    {
        for (Found = 0; Found < RTL_NUMBER_OF(Expected); ++Found)
            if (Expected[Found].Physical == Memory[Index].Physical)
                break;
        HOST_CHECK_MSG(Found < RTL_NUMBER_OF(Expected) &&
                       Memory[Index].After == (Before ? Expected[Found].FromOnes : Expected[Found].FromZeros),
                       "0x%llx is 0x%x", (unsigned long long)Memory[Index].Physical, (unsigned)Memory[Index].After);
    }
    HOST_CHECK_MSG(MemoryCount == RTL_NUMBER_OF(Expected), "%u registers", (unsigned)MemoryCount);

    Physical.QuadPart = Controller = 0xFE08C000;
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterLength = 0x800;
    Fdo.RegisterBase = HostMap(Physical, Fdo.RegisterLength);
    Extension.BounceBuffer = &Extension;
    Extension.BusWidth = 8;
    At(Controller)->After = 0;
    HOST_CHECK(MesonMmcInitializeController(&Fdo) == STATUS_SUCCESS && Delays == 0);
    HOST_CHECK_MSG(At(Controller + 0x4)->After == 0 && At(Controller + 0x8)->After == 0 &&
                   At(Controller + 0xC)->After == 0 && At(Controller + 0x38)->After == 0,
                   "the delays the boot loader tuned for HS200 stay");
    HOST_CHECK(Fdo.HostCapabilities & SDHCI_CAP_8BIT_SUPPORT);
    Controller = 0;
    HostUnmap(Fdo.RegisterBase, Fdo.RegisterLength);
    Release(&Extension);
}

static BOOLEAN Issues(PFDO_EXTENSION Fdo, UCHAR Command, ULONG Argument, BOOLEAN HasData, BOOLEAN IsRead)
{
    NTSTATUS Status;

    MemoryCount = 0;
    Status = MesonIssueCommand(Fdo, Command, Argument, 0, HasData, IsRead, HasData ? 512 : 0, 512, HasData, 0x1000, NULL, NULL);
    HOST_CHECK_MSG((Status == STATUS_MEDIA_WRITE_PROTECTED) == (MemoryCount == 0), "CMD%u: 0x%x after %u registers",
                   Command, (unsigned)Status, (unsigned)MemoryCount);
    return MemoryCount != 0;
}

static VOID TestReadOnly(VOID)
{
    static const UCHAR Reads[] = { 0, 1, 2, 3, 5, 7, 8, 9, 10, 12, 13, 16, 55 };
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    PHYSICAL_ADDRESS Physical;
    ULONG Command, Index;

    Fill = WindowCount = MemoryCount = 0;
    Physical.QuadPart = 0xFE08C000;
    RtlZeroMemory(&Fdo, sizeof(Fdo));
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterBase = HostMap(Physical, 0x800);
    HOST_CHECK(Issues(&Fdo, 25, 0, TRUE, FALSE) && Issues(&Fdo, 38, 0, FALSE, TRUE));

    Fdo.ReadOnly = TRUE;
    for (Index = 0; Index < RTL_NUMBER_OF(Reads); ++Index)
        HOST_CHECK_MSG(Issues(&Fdo, Reads[Index], 0, FALSE, TRUE), "CMD%u is refused", Reads[Index]);
    HOST_CHECK(Issues(&Fdo, 8, 0, TRUE, TRUE) && Issues(&Fdo, 17, 0, TRUE, TRUE) && Issues(&Fdo, 18, 0, TRUE, TRUE));
    for (Command = 0; Command < 64; ++Command)
        HOST_CHECK_MSG(!Issues(&Fdo, (UCHAR)Command, 0, TRUE, FALSE), "CMD%u sends data to the card", (unsigned)Command);
    for (Command = 19; Command < 64; ++Command)
        if (Command != 41 && Command != 55)
            HOST_CHECK_MSG(!Issues(&Fdo, (UCHAR)Command, 0, FALSE, TRUE), "CMD%u reaches the card", (unsigned)Command);
    for (Index = 0; Index < 256; ++Index)
        HOST_CHECK_MSG(Issues(&Fdo, 6, 0x03000100 | (Index << 16), FALSE, TRUE) == (Index == 183 || Index == 185),
                       "EXT_CSD byte %u", (unsigned)Index);
    HOST_CHECK(!Issues(&Fdo, 6, 0x01000100 | (183 << 16), FALSE, TRUE));
    HostUnmap(Fdo.RegisterBase, 0x800);
}

static NTSTATUS Speed(PSDBUS_MESON_EXTENSION Extension, PFDO_EXTENSION Fdo, PUCHAR ExtCsd, UCHAR Fastest)
{
    NTSTATUS Status;

    MemoryCount = 0;
    Fill = 0;
    At(Controller)->After = MESON_CLOCK_ALWAYS_ON | MESON_CLOCK_DIV_MASK;
    Card.Present = TRUE;
    Card.Timing = Card.Width = 0;
    Card.Writes = Card.FastReads = 0;
    Extension->FastestTiming = Fastest;
    Extension->Timing = EMMC_TIMING_LEGACY;
    Fdo->CurrentBusWidth = 8;
    RtlZeroMemory(ExtCsd, 512);
    ExtCsd[EMMC_EXT_CSD_REV] = 8;
    ExtCsd[EMMC_EXT_CSD_DEVICE_TYPE] = 0x57;
    HOST_CHECK(MesonMmcSetClock(Fdo, SD_DEFAULT_SPEED_KHZ) == STATUS_SUCCESS);
    Status = MesonMmcEnableFastTiming(Fdo, ExtCsd, 1);
    HOST_CHECK(!Extension->Tuning && Card.Writes == 0);
    return Status;
}

static VOID TestFastTimings(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    static UCHAR ExtCsd[512], Buffer[128 * 1024];
    PHYSICAL_ADDRESS Physical;

    WindowCount = 0;
    RtlZeroMemory(&Fdo, sizeof(Fdo));
    Physical.QuadPart = Controller = 0xFE08C000;
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterBase = HostMap(Physical, 0x800);
    Fdo.ReadOnly = TRUE;
    Extension.ClockHz = MESON_XTAL_CLOCK_HZ;
    Extension.HighSpeedCapable = Extension.EmmcWithoutReset = TRUE;
    Extension.MaxFrequencyHz = 150000000;
    Extension.Hs400TxDelay = 10;
    Extension.BusWidth = 8;
    Extension.BounceBuffer = Card.Buffer = Buffer;
    Extension.BounceBufferLength = sizeof(Buffer);
    Card.FirstGood = 5;
    Card.GoodCount = 4;

    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_LEGACY) == STATUS_NOT_SUPPORTED);
    HOST_CHECK_MSG(Card.Timing == 0 && Card.Width == 0, "switches the card although the tree does not ask for it");
    Extension.EmmcWithoutReset = FALSE;
    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_HS200) == STATUS_NOT_SUPPORTED);
    HOST_CHECK_MSG(Card.Timing == 0, "the X3 would change its timing");
    Extension.EmmcWithoutReset = TRUE;

    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_HS200) == STATUS_SUCCESS);
    HOST_CHECK(Card.Timing == EMMC_TIMING_HS200 && ExtCsd[EMMC_EXT_CSD_HS_TIMING] == EMMC_TIMING_HS200);
    HOST_CHECK(Fdo.CurrentClockKhz == 142857);
    HOST_CHECK_MSG(At(Controller + MESON_ADJUST)->After == ((1UL << 13) | (0UL << 16)), "sampling 0x%x",
                   (unsigned)At(Controller + MESON_ADJUST)->After);
    HOST_CHECK(MesonMmcVerifyFastTiming(&Fdo, ExtCsd, 1) == STATUS_SUCCESS && Card.Timing == EMMC_TIMING_HS200);

    Card.AllGood = TRUE;
    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_HS200) == STATUS_SUCCESS);
    HOST_CHECK(At(Controller + MESON_ADJUST)->After == ((1UL << 13) | (0UL << 16)));
    HOST_CHECK(At(Controller + MESON_DELAY1)->After == 0);
    Card.AllGood = FALSE;

    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_HS400) == STATUS_SUCCESS);
    HOST_CHECK(Card.Timing == EMMC_TIMING_HS400 && Card.Width == EMMC_BUS_WIDTH_8_DDR && Card.FastReads >= 40);
    HOST_CHECK(Fdo.CurrentClockKhz == 125000);
    HOST_CHECK(At(Controller + MESON_DELAY2)->After == 25UL << 24);
    HOST_CHECK(At(Controller + MESON_INTF3)->After == ((1UL << 22) | (20UL << 12)));

    Card.NoStrobe = TRUE;
    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_HS400) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Card.Timing == EMMC_TIMING_HS200 && Card.Width == EMMC_BUS_WIDTH_8, "timing %u, width %u", Card.Timing, Card.Width);
    HOST_CHECK(!(At(Controller + MESON_CONFIG)->After & (1UL << 2)) && !(At(Controller + MESON_IRQ_ENABLE)->After & (1UL << 17)));
    HOST_CHECK(Fdo.CurrentClockKhz == 142857);

    Card.GoodCount = 0;
    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_HS400) == STATUS_SD_TUNING_FAILED);
    HOST_CHECK(Card.Timing == EMMC_TIMING_HIGH_SPEED && Card.Width == EMMC_BUS_WIDTH_8);
    HOST_CHECK(ExtCsd[EMMC_EXT_CSD_HS_TIMING] == EMMC_TIMING_HIGH_SPEED && Fdo.CurrentClockKhz <= 25000);
    HOST_CHECK(At(Controller + MESON_ADJUST)->After == 0 && At(Controller + MESON_INTF3)->After == 0);
    HOST_CHECK(MesonMmcVerifyFastTiming(&Fdo, ExtCsd, 1) == STATUS_NOT_SUPPORTED);

    Card.Present = FALSE;
    Controller = 0;
    HostUnmap(Fdo.RegisterBase, 0x800);
}

static VOID TestHighSpeed(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    static UCHAR ExtCsd[512], Buffer[128 * 1024];
    PHYSICAL_ADDRESS Physical;

    WindowCount = 0;
    RtlZeroMemory(&Fdo, sizeof(Fdo));
    Physical.QuadPart = Controller = 0xFE08C000;
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterBase = HostMap(Physical, 0x800);
    Fdo.ReadOnly = TRUE;
    Extension.ClockHz = MESON_XTAL_CLOCK_HZ;
    Extension.HighSpeedCapable = Extension.EmmcWithoutReset = TRUE;
    Extension.MaxFrequencyHz = 150000000;
    Extension.BusWidth = 8;
    Extension.BounceBuffer = Card.Buffer = Buffer;
    Extension.BounceBufferLength = sizeof(Buffer);
    HOST_CHECK(Speed(&Extension, &Fdo, ExtCsd, EMMC_TIMING_LEGACY) == STATUS_NOT_SUPPORTED);

    Card.Timing = EMMC_TIMING_HIGH_SPEED;
    HOST_CHECK(MesonMmcSetClock(&Fdo, MMC_HIGH_SPEED_KHZ) == STATUS_SUCCESS && Fdo.CurrentClockKhz == 50000);
    HOST_CHECK_MSG(At(Controller + MESON_ADJUST)->After == (1UL << 13), "samples 50 MHz with 0x%x",
                   (unsigned)At(Controller + MESON_ADJUST)->After);
    HOST_CHECK(MesonMmcVerifyReads(&Fdo, ExtCsd) == STATUS_SUCCESS && Card.FastReads == 2);
    Card.NoHighSpeed = TRUE;
    HOST_CHECK(!NT_SUCCESS(MesonMmcVerifyReads(&Fdo, ExtCsd)));
    Card.NoHighSpeed = FALSE;
    HOST_CHECK(MesonMmcSetClock(&Fdo, SD_DEFAULT_SPEED_KHZ) == STATUS_SUCCESS);
    HOST_CHECK(At(Controller + MESON_ADJUST)->After == 0 && Card.Writes == 0);

    Extension.EmmcWithoutReset = FALSE;
    At(Controller + MESON_ADJUST)->After = 0;
    Card.FastReads = 0;
    HOST_CHECK(MesonMmcSetClock(&Fdo, MMC_HIGH_SPEED_KHZ) == STATUS_SUCCESS);
    HOST_CHECK_MSG(At(Controller + MESON_ADJUST)->After == 0, "the X3 samples differently");
    HOST_CHECK(MesonMmcVerifyReads(&Fdo, ExtCsd) == STATUS_SUCCESS && Card.FastReads == 0);

    Card.Present = FALSE;
    Controller = 0;
    HostUnmap(Fdo.RegisterBase, 0x800);
}

/* A CID as the controller holds it, with the CRC in the lowest byte; SdBusParseCid wants the layout of SDHCI */
static VOID TestLongResponse(VOID)
{
    static FDO_EXTENSION Fdo;
    PHYSICAL_ADDRESS Physical;
    ULONG Response[4];

    WindowCount = MemoryCount = Fill = 0;
    Physical.QuadPart = 0xFE08C000;
    Fdo.RegisterBase = HostMap(Physical, 0x800);
    At(0xFE08C000 + MESON_CMD_RESPONSE3)->After = 0x15010043;
    At(0xFE08C000 + MESON_CMD_RESPONSE2)->After = 0x4A4E4234;
    At(0xFE08C000 + MESON_CMD_RESPONSE1)->After = 0x52071234;
    At(0xFE08C000 + MESON_CMD_RESPONSE)->After = 0x5678EF9B;
    MesonReadResponse(&Fdo, SDHCI_CMD_RESP_136, Response);
    HOST_CHECK_MSG(Response[3] == 0x00150100 && Response[2] == 0x434A4E42 && Response[1] == 0x34520712 &&
                   Response[0] == 0x345678EF, "%08x %08x %08x %08x", (unsigned)Response[3], (unsigned)Response[2],
                   (unsigned)Response[1], (unsigned)Response[0]);
    HostUnmap(Fdo.RegisterBase, 0x800);
}

#define RAM_BASE 0x10000000ULL
#define BOUNCE_BASE 0x20000000ULL
#define CHAIN_BASE 0x30000000UL
#define READ_LENGTH (1024 * 1024)

static struct
{
    UCHAR Ram[READ_LENGTH + PAGE_SIZE], Bounce[READ_LENGTH];
    MESON_DESCRIPTOR Descriptors[MESON_DESCRIPTOR_BUFFER_SIZE / sizeof(MESON_DESCRIPTOR)];
    struct { MDL Header; PFN_NUMBER Pages[READ_LENGTH / PAGE_SIZE + 1]; } Mdl;
    ULONG Chains, Flushes, DirectBytes, BounceBytes, Longest, Fail;
} Read;

static VOID HostFlush(PMDL Mdl, BOOLEAN ReadOperation, BOOLEAN DmaOperation)
{
    HOST_CHECK(Mdl == &Read.Mdl.Header && ReadOperation && DmaOperation);
    HOST_CHECK_MSG(Read.Flushes == Read.Chains, "flush %u after %u transfers", (unsigned)Read.Flushes, (unsigned)Read.Chains);
    ++Read.Flushes;
}

static UCHAR CardByte(ULONG Offset)
{
    return (UCHAR)(Offset ^ (Offset >> 9) * 31);
}

static ULONG ChainRun(ULONG Start)
{
    ULONG Index, Byte, Done = 0;

    HOST_CHECK((Start & ~3UL) == CHAIN_BASE);
    for (Index = 0; Index < RTL_NUMBER_OF(Read.Descriptors); ++Index)
    {
        PMESON_DESCRIPTOR Descriptor = &Read.Descriptors[Index];
        ULONG Length = (Descriptor->CommandConfig & 0x1FF) * 512;
        ULONG64 Address = Descriptor->CommandData;
        BOOLEAN Direct = Address < BOUNCE_BASE;

        HOST_CHECK((Descriptor->CommandConfig & MESON_CMD_CFG_OWNER) && (Descriptor->CommandConfig & MESON_CMD_CFG_BLOCK_MODE));
        HOST_CHECK(((Descriptor->CommandConfig & MESON_CMD_CFG_NO_CMD) != 0) == (Index != 0));
        HOST_CHECK(Length != 0 && Address % 512 == 0);
        HOST_CHECK(Direct ? Address >= RAM_BASE && Address + Length <= RAM_BASE + sizeof(Read.Ram) :
                            Address + Length <= BOUNCE_BASE + sizeof(Read.Bounce));
        HOST_CHECK_MSG(!Direct || Read.Flushes == 1, "the card writes behind the cache");
        for (Byte = 0; Byte < Length; ++Byte)
            (Direct ? &Read.Ram[Address - RAM_BASE] : &Read.Bounce[Address - BOUNCE_BASE])[Byte] = CardByte(Done + Byte);
        *(Direct ? &Read.DirectBytes : &Read.BounceBytes) += Length;
        Read.Longest = max(Read.Longest, Length);
        Done += Length;
        if (Descriptor->CommandConfig & MESON_CMD_CFG_END_OF_CHAIN)
            break;
    }
    HOST_CHECK(Index < RTL_NUMBER_OF(Read.Descriptors));
    ++Read.Chains;
    return Read.Fail ? 0x01 : MESON_IRQ_END_OF_CHAIN;
}

static NTSTATUS ReadInto(PFDO_EXTENSION Fdo, PUCHAR Target, ULONG Offset, ULONG Length, BOOLEAN Contiguous)
{
    SDCMD_DESCRIPTOR Command = { SDCMD_READ_MULTIPLE_BLOCK, SDCC_STANDARD, SDTD_READ, SDTT_MULTI_BLOCK, SDRT_1 };
    ULONG Pages = (Offset + Length + PAGE_SIZE - 1) / PAGE_SIZE, Page, Byte;
    NTSTATUS Status;

    RtlZeroMemory(Read.Ram, sizeof(Read.Ram));
    Read.Chains = Read.Flushes = Read.DirectBytes = Read.BounceBytes = Read.Longest = 0;
    Read.Mdl.Header.StartVa = NULL;
    Read.Mdl.Header.ByteOffset = Offset;
    Read.Mdl.Header.ByteCount = Length;
    Read.Mdl.Header.MappedSystemVa = Target;
    Read.Mdl.Header.MdlFlags = MDL_MAPPED_TO_SYSTEM_VA;
    for (Page = 0; Page < Pages; ++Page)
        Read.Mdl.Pages[Page] = (RAM_BASE >> PAGE_SHIFT) + (Contiguous ? Page : Pages - 1 - Page);
    Status = MesonMmcExecuteRequest(Fdo, &Command, 0, &Read.Mdl.Header, Length, 512, 0, NULL);
    for (Byte = 0; NT_SUCCESS(Status) && Read.DirectBytes == Length && Byte < Length; ++Byte)
    {
        ULONG64 Address = (Read.Mdl.Pages[(Offset + Byte) / PAGE_SIZE] << PAGE_SHIFT) + (Offset + Byte) % PAGE_SIZE;

        if (Read.Ram[Address - RAM_BASE] != CardByte(Byte))
        {
            HOST_CHECK_MSG(FALSE, "byte %u of the buffer is wrong", (unsigned)Byte);
            break;
        }
    }
    return Status;
}

static VOID TestReadsWithoutCopy(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    static FDO_EXTENSION Fdo;
    static UCHAR Copy[READ_LENGTH];
    PHYSICAL_ADDRESS Physical;

    WindowCount = MemoryCount = Fill = 0;
    Physical.QuadPart = Controller = 0xFE08C000;
    Fdo.HardwareExtension = &Extension;
    Fdo.RegisterBase = HostMap(Physical, 0x800);
    Fdo.ReadOnly = TRUE;
    At(Controller)->After = (1UL << 6) | 20;
    Card.Present = TRUE;
    Card.Timing = 0;
    Extension.EmmcWithoutReset = TRUE;
    Extension.BounceBuffer = Read.Bounce;
    Extension.BounceLogical.QuadPart = BOUNCE_BASE;
    Extension.BounceBufferLength = sizeof(Read.Bounce);
    Extension.Descriptors = Read.Descriptors;
    Extension.DescriptorsLogical.QuadPart = CHAIN_BASE;

    HOST_CHECK(ReadInto(&Fdo, Copy, 0, 262144, FALSE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Read.DirectBytes == 262144 && Read.BounceBytes == 0, "%u bytes go through the bounce buffer", (unsigned)Read.BounceBytes);
    HOST_CHECK(Read.Flushes == 2 && Read.Longest == PAGE_SIZE);
    HOST_CHECK(ReadInto(&Fdo, Copy, 0, READ_LENGTH, FALSE) == STATUS_SUCCESS && Read.DirectBytes == READ_LENGTH);
    HOST_CHECK(ReadInto(&Fdo, Copy, 0, READ_LENGTH, TRUE) == STATUS_SUCCESS && Read.DirectBytes == READ_LENGTH);
    HOST_CHECK_MSG(Read.Longest == 511 * 512, "longest piece %u", (unsigned)Read.Longest);
    HOST_CHECK(ReadInto(&Fdo, Copy, 1536, 8192, FALSE) == STATUS_SUCCESS && Read.DirectBytes == 8192);

    HOST_CHECK(ReadInto(&Fdo, Copy, 512, READ_LENGTH, FALSE) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Read.BounceBytes == READ_LENGTH && Read.Flushes == 0 && Copy[1000] == CardByte(1000), "257 pages in 256 descriptors");

    Read.Fail = 1;
    HOST_CHECK(ReadInto(&Fdo, Copy, 0, 262144, FALSE) == STATUS_SD_DATA_CRC_ERROR && Read.Flushes == 2);
    Read.Fail = 0;

    Card.Present = FALSE;
    Controller = 0;
    HostUnmap(Fdo.RegisterBase, 0x800);
}

static VOID TestReadsThatNeedTheCopy(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    PFN_NUMBER *Pages = Read.Mdl.Pages;
    PMDL Mdl = &Read.Mdl.Header;

    Extension.Descriptors = Read.Descriptors;
    Extension.EmmcWithoutReset = TRUE;
    Mdl->ByteOffset = 0;
    Mdl->MdlFlags = 0;
    Pages[0] = Pages[1] = 0xFFFFF;
    HOST_CHECK(MesonReadsDirectly(&Extension, Mdl, 8192, 512));
    HOST_CHECK(!MesonReadsDirectly(&Extension, Mdl, 512, 512));
    HOST_CHECK(!MesonReadsDirectly(&Extension, Mdl, 8192, 64));
    Pages[1] = 0x100000;
    HOST_CHECK_MSG(!MesonReadsDirectly(&Extension, Mdl, 8192, 512), "a page above 4 GiB");
    Pages[1] = 1;
    Mdl->ByteOffset = 64;
    HOST_CHECK_MSG(!MesonReadsDirectly(&Extension, Mdl, 4096, 512), "a block crosses a page");
    Mdl->ByteOffset = 0;
    Mdl->MdlFlags = MDL_IO_SPACE;
    HOST_CHECK(!MesonReadsDirectly(&Extension, Mdl, 8192, 512));
    Mdl->MdlFlags = 0;
    Extension.EmmcWithoutReset = FALSE;
    HOST_CHECK_MSG(!MesonReadsDirectly(&Extension, Mdl, 8192, 512), "the X3 reads differently");
}

static VOID TestEmmcNode(VOID)
{
    FDT_DRIVER_TREE Device;
    ULONG Length;

    Open(VONTAR_X4_DTB, "/soc/mmc@fe08c000", &Device);
    HOST_CHECK(FdtGetProperty(&Device.Fdt, Device.Node, "mmc-hs200-1_8v", &Length) != NULL);
    HOST_CHECK(FdtGetProperty(&Device.Fdt, Device.Node, "mmc-hs400-1_8v", &Length) != NULL);
    HOST_CHECK_MSG(FdtGetProperty(&Device.Fdt, Device.Node, "read-only", &Length) != NULL, "Android could be overwritten");
    HOST_CHECK(FdtGetProperty(&Device.Fdt, Device.Node, "status", &Length) != NULL && Length == sizeof("disabled"));
}

static VOID TestMixedClocksAreRefused(VOID)
{
    static SDBUS_MESON_EXTENSION Extension;
    FDT_DRIVER_TREE Device;

    Open(VONTAR_X4_DTB, "/soc/mmc@fe088000", &Device);
    UseClocks(&Device, 1, 0x13, 0xDC);
    HOST_CHECK(Map(&Device, &Extension) == STATUS_NOT_SUPPORTED);
    HOST_CHECK_MSG(MemoryCount == 0, "touches the registers of a host it refuses");
    Release(&Extension);
}

static const HOST_REGISTER VontarX3[] =
{
    { 0xFF63C140, 0xFFFFFFFF, 0x00000010 }, { 0xFF63C264, 0xFFFFF180, 0x00000080 },
    { 0xFF6346CC, 0xF0111111, 0x00111111 }, { 0xFF6346D4, 0xFFFFFFF1, 0x00000001 },
    { 0xFF63445C, 0xFFFFFFFF, 0x00000040 }, { 0xFF634458, 0xFFFFFFBF, 0x00000000 },
    { 0xFF6344F0, 0xFFFFFFFF, 0x0000003F }, { 0xFF634528, 0xFFFEFFFF, 0x0000003F },
    { 0xFF634748, 0xFFFFFFFF, 0x00000FFF },
    { 0xFFD19008, 0xFFFF80CF, 0x00008001 }, { 0xFFD19000, 0x016E016E, 0x016E016E },
};
static const HOST_REGISTER VontarX4[] =
{
    { 0xFE000044, 0xFFFFFFFF, 0x01000000 }, { 0xFE00016C, 0xFFFFF180, 0x00000080 }, { 0xFE000188, 0xFFFFF900, 0x00000100 },
    { 0xFE00400C, 0xF0111111, 0x00111111 }, { 0xFE004014, 0xFFFFFFF1, 0x00000001 },
    { 0xFE004104, 0xFFFFFFFF, 0x00000040 }, { 0xFE004108, 0xFFFFFFBF, 0x00000000 },
    { 0xFE00410C, 0xFFFEFFC0, 0x00000000 }, { 0xFE00411C, 0xFFFFFFFF, 0x00000FFF },
    { 0xFE05C008, 0xFFFF80CF, 0x00008001 }, { 0xFE05C000, 0x016E016E, 0x016E016E },
};
static const HOST_BOARD X3 = { VONTAR_X3_DTB, "/soc/mmc@ffe03000", 0xFF634454, 47, 0xFF63445C, 1UL << 6, VontarX3, RTL_NUMBER_OF(VontarX3) };
static const HOST_BOARD X4 = { VONTAR_X4_DTB, "/soc/mmc@fe088000", 0xFE004200, 24, 0xFE004104, 1UL << 6, VontarX4, RTL_NUMBER_OF(VontarX4) };

int main(void)
{
    TestRadio(&X3, 0xFFFFFFFF);
    TestRadio(&X3, 0);
    TestRadio(&X4, 0xFFFFFFFF);
    TestRadio(&X4, 0);
    TestControllerClockComesFirst(&X3, 0xFFE03000);
    TestControllerClockComesFirst(&X4, 0xFE088000);
    TestCardSlotClocks();
    TestEmmc(0xFFFFFFFF);
    TestEmmc(0);
    TestReadOnly();
    TestFastTimings();
    TestHighSpeed();
    TestLongResponse();
    TestReadsWithoutCopy();
    TestReadsThatNeedTheCopy();
    TestEmmcNode();
    TestMixedClocksAreRefused();
    return HOST_CHECK_DONE();
}
