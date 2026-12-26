/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Receive recovery ends and damaged register reads are repeated
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "cyw43455.h"
#include <libernt/drivers/sd/sddef.h>
#undef DPRINT1
#define DPRINT1(...) ((void)0)
#include <hostrt.h>

static CYW_ADAPTER Adapter;
static ULONG Count, Drain, Naks, Transfers, Failures;
static NTSTATUS Failure;

static NTSTATUS
CywSdioControlTransferOnce(PCYW_ADAPTER Context, BOOLEAN Direct, BOOLEAN Write, BOOLEAN BlockMode, BOOLEAN Increment,
                           ULONG Address, PUCHAR Buffer, ULONG Length, ULONG BlockSize)
{
    HOST_CHECK(Context == &Adapter && Direct && !BlockMode && !Increment && Length == 1 && BlockSize == 0);
    Transfers++;
    if (Failures != 0)
    {
        Failures--;
        return Failure;
    }
    if (Write)
        return STATUS_SUCCESS;
    if (Address == SBSDIO_FUNC1_RFRAMEBCHI)
        *Buffer = (UCHAR)(Count >> 8);
    else if (Address == SBSDIO_FUNC1_RFRAMEBCLO)
    {
        *Buffer = (UCHAR)Count;
        Count -= min(Count, Drain);
    }
    return STATUS_SUCCESS;
}

#include "sdio_retry.h"

NTSTATUS CywSdioReadByte(PCYW_ADAPTER Context, UCHAR Function, ULONG Address, PUCHAR Value)
{
    HOST_CHECK(Function == CYW_SDIO_FUNC_BACKPLANE);
    return CywSdioControlTransfer(Context, TRUE, FALSE, FALSE, FALSE, Address, Value, 1, 0);
}

NTSTATUS CywSdioWriteByte(PCYW_ADAPTER Context, UCHAR Function, ULONG Address, UCHAR Value)
{
    if (Function == CYW_SDIO_FUNC_BUS)
        return STATUS_SUCCESS;
    return CywSdioControlTransfer(Context, TRUE, TRUE, FALSE, FALSE, Address, &Value, 1, 0);
}

NTSTATUS CywBackplaneWritelSc(PCYW_ADAPTER Context, ULONG Address, ULONG Value, PUCHAR Scratch)
{
    HOST_CHECK(Address == Context->SdioCoreBase + SD_REG_TOSBMAILBOX && Value == SMB_NAK && Scratch == Context->RegScratch);
    Naks++;
    return STATUS_SUCCESS;
}

#include "rx_fail.h"

static NTSTATUS Read(ULONG FailureCount, NTSTATUS Status)
{
    UCHAR Value = 0;

    Failures = FailureCount;
    Failure = Status;
    Transfers = 0;
    return CywSdioReadByte(&Adapter, CYW_SDIO_FUNC_BACKPLANE, SBSDIO_FUNC1_RFRAMEBCHI, &Value);
}

static NTSTATUS Recover(ULONG FrameBytes, ULONG BytesPerRead, BOOLEAN SendNak)
{
    Count = FrameBytes;
    Drain = BytesPerRead;
    Failures = Naks = Transfers = 0;
    Adapter.RxSkip = FALSE;
    return CywRxFail(&Adapter, TRUE, SendNak);
}

int main(void)
{
    UCHAR Value = 0;

    Adapter.SdioCoreBase = 0x18002000;

    HOST_CHECK_MSG(Read(1, STATUS_SD_CMD_CRC_ERROR) == STATUS_SUCCESS && Transfers == 2, "one damaged response: %u transfers", Transfers);
    HOST_CHECK_MSG(Read(2, STATUS_SD_DATA_CRC_ERROR) == STATUS_SUCCESS && Transfers == 3, "two damaged blocks: %u transfers", Transfers);
    HOST_CHECK_MSG(Read(100, STATUS_SD_CMD_CRC_ERROR) == STATUS_SD_CMD_CRC_ERROR && Transfers == 3, "a dead bus: %u transfers", Transfers);
    HOST_CHECK_MSG(Read(1, STATUS_SD_CMD_TIMEOUT) == STATUS_SD_CMD_TIMEOUT && Transfers == 1, "no answer: %u transfers", Transfers);
    Failures = 1;
    Failure = STATUS_SD_CMD_CRC_ERROR;
    Transfers = 0;
    HOST_CHECK_MSG(CywSdioControlTransfer(&Adapter, TRUE, TRUE, FALSE, FALSE, SBSDIO_FUNC1_FRAMECTRL, &Value, 1, 0) ==
                   STATUS_SD_CMD_CRC_ERROR && Transfers == 1, "a write was repeated: %u transfers", Transfers);

    HOST_CHECK(Recover(1500, 64, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(!Adapter.RxRecoveryPending && Naks == 0 && !Adapter.RxSkip && Adapter.RxFlushStuckCount == 0);
    HOST_CHECK(Recover(1500, 64, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(!Adapter.RxRecoveryPending && Naks == 1 && Adapter.RxSkip);

    HOST_CHECK_MSG(Recover(1500, 0, FALSE) == STATUS_SUCCESS, "a stuck counter failed the recovery");
    HOST_CHECK_MSG(!Adapter.RxRecoveryPending, "a stuck counter leaves the recovery pending for ever");
    HOST_CHECK(Adapter.RxFlushStuckCount == 1);
    HOST_CHECK(Recover(1500, 0, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(!Adapter.RxRecoveryPending && Naks == 1 && Adapter.RxSkip && Adapter.RxFlushStuckCount == 2);
    return HOST_CHECK_DONE();
}
