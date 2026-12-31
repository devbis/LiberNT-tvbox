/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An SDIO chip that stops answering or whose radio is stuck gets its firmware loaded again
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "cyw43455.h"
#undef DPRINT1
#define DPRINT1(...) ((void)(0, __VA_ARGS__))
#undef DPRINT
#define DPRINT(...) ((void)(0, __VA_ARGS__))
#include <hostrt.h>

static CYW_ADAPTER Adapter;
static ULONG BringUps, Starts, Stops, Disconnects, LinkDowns, Aborts;
static UCHAR IoEnable, IntEnable;
static NTSTATUS BringUpStatus, BusStatus;

VOID CywStopBusThread(PCYW_ADAPTER Context) { Stops++; Context->BusThreadRunning = 0; }
NTSTATUS CywStartBusThread(PCYW_ADAPTER Context) { Starts++; Context->BusThreadRunning = 1; return STATUS_SUCCESS; }
VOID CywAbortPendingOids(PCYW_ADAPTER Context, NDIS_STATUS Status) { Aborts++; HOST_CHECK(Status == NDIS_STATUS_RESET_IN_PROGRESS); }
VOID CywClearLinkStateLocked(PCYW_ADAPTER Context) { Context->LinkUp = Context->Associated = FALSE; }
VOID CywIndicateDisassociation(PCYW_ADAPTER Context, ULONG Reason) { Disconnects++; HOST_CHECK(Reason == DOT11_ASSOC_STATUS_UNREACHABLE); }
VOID CywIndicateLinkState(PCYW_ADAPTER Context, BOOLEAN Connected, ULONG64 SpeedBps) { LinkDowns += !Connected; }

NTSTATUS CywSdioReadByte(PCYW_ADAPTER Context, UCHAR Function, ULONG Address, PUCHAR Value)
{
    HOST_CHECK(Function == CYW_SDIO_FUNC_BUS && Address == SDIO_CCCR_IOEx);
    *Value = IoEnable;
    return BusStatus;
}

NTSTATUS CywSdioWriteByte(PCYW_ADAPTER Context, UCHAR Function, ULONG Address, UCHAR Value)
{
    HOST_CHECK(Function == CYW_SDIO_FUNC_BUS && (Address == SDIO_CCCR_IOEx || Address == SDIO_CCCR_INTEN));
    *(Address == SDIO_CCCR_IOEx ? &IoEnable : &IntEnable) = Value;
    return BusStatus;
}

NTSTATUS CywChipBringUp(PCYW_ADAPTER Context)
{
    BringUps++;
    HOST_CHECK_MSG(!Context->BusThreadRunning, "the bus thread reads the FIFO during the reload");
    HOST_CHECK_MSG(!Context->Associated, "data may be sent during the reload");
    HOST_CHECK(IntEnable == 0 && IoEnable == SDIO_FUNC_ENABLE_1);
    HOST_CHECK(Context->TxSeq == 0 && Context->TxMax == 0 && Context->TxFlow == 0 && !Context->RxSeqValid);
    HOST_CHECK(Context->CurrentBackplaneWindow == MAXULONG && !Context->FirmwareHalted);
    return BringUpStatus;
}

VOID CywIndicateDot11Status(PCYW_ADAPTER Context, NDIS_STATUS Status, PVOID Buffer, ULONG Length) { HOST_CHECK(Status == NDIS_STATUS_DOT11_SCAN_CONFIRM); }

#include "sdio_reload.h"
#include "scan_end.h"

static VOID Reset(BOOLEAN LinkUp)
{
    Adapter.BusThreadRunning = 1;
    Adapter.LinkUp = Adapter.Associated = LinkUp;
    Adapter.TxSeq = 7;
    Adapter.TxMax = 9;
    Adapter.TxFlow = 1;
    Adapter.RxSeqValid = TRUE;
    Adapter.CurrentBackplaneWindow = 0x18000000;
    Adapter.FirmwareHalted = FALSE;
    Adapter.Halting = 0;
    Adapter.ReloadTries = 0;
    Adapter.SilentCommands = CYW_SILENT_COMMANDS;
    Adapter.StuckScans = Adapter.StuckReloads = 0;
    IoEnable = SDIO_FUNC_ENABLE_1 | SDIO_FUNC_ENABLE_2;
    IntEnable = 7;
    BringUps = Starts = Stops = Disconnects = LinkDowns = Aborts = 0;
    BringUpStatus = BusStatus = STATUS_SUCCESS;
}

static VOID Scan(NDIS_STATUS Status, BOOLEAN TimedOut, ULONG DataFrames)
{
    Adapter.ScanInProgress = TRUE;
    Adapter.ScanRxFrames = Adapter.RxOkCount;
    Adapter.RxOkCount += DataFrames;
    HOST_CHECK(CywIndicateScanCompleteInternal(&Adapter, Status, TimedOut, Adapter.ScanSeq));
}

static VOID TestStuckRadio(VOID)
{
    ULONG Tries;

    Reset(TRUE);
    Adapter.SilentCommands = 0;
    Scan(NDIS_STATUS_SUCCESS, FALSE, 0);
    Scan(NDIS_STATUS_FAILURE, TRUE, 0);
    HOST_CHECK_MSG(!CywSdioChipSilent(&Adapter), "one lost scan reloads the firmware");
    Scan(NDIS_STATUS_FAILURE, FALSE, 0);
    HOST_CHECK_MSG(CywSdioChipSilent(&Adapter), "a stuck radio is not noticed");
    HOST_CHECK(CywSdioRecover(&Adapter) == STATUS_SUCCESS && BringUps == 1);
    HOST_CHECK(!CywSdioChipSilent(&Adapter));

    Scan(NDIS_STATUS_FAILURE, TRUE, 0);
    Scan(NDIS_STATUS_FAILURE, TRUE, 3);
    Scan(NDIS_STATUS_FAILURE, TRUE, 0);
    HOST_CHECK_MSG(!CywSdioChipSilent(&Adapter), "a radio that receives data is taken for a stuck one");
    Scan(NDIS_STATUS_SUCCESS, FALSE, 0);
    Scan(NDIS_STATUS_FAILURE, FALSE, 0);
    Scan(NDIS_STATUS_FAILURE, FALSE, 0);
    Scan(NDIS_STATUS_FAILURE, FALSE, 0);
    HOST_CHECK_MSG(!CywSdioChipSilent(&Adapter), "scans the firmware gave up are taken for a stuck radio");

    Reset(TRUE);
    Adapter.SilentCommands = 0;
    for (Tries = 0; Tries < 100; Tries++)
    {
        Scan(NDIS_STATUS_FAILURE, TRUE, 0);
        Scan(NDIS_STATUS_FAILURE, TRUE, 0);
        if (!CywSdioChipSilent(&Adapter))
            break;
        HOST_CHECK(CywSdioRecover(&Adapter) == STATUS_SUCCESS);
        InterlockedExchange(&Adapter.ReloadTries, 0);
    }
    HOST_CHECK_MSG(Tries == CYW_RELOAD_TRIES, "a radio that stays stuck was reloaded %u times", Tries);
    Scan(NDIS_STATUS_SUCCESS, FALSE, 0);
    Scan(NDIS_STATUS_FAILURE, TRUE, 0);
    Scan(NDIS_STATUS_FAILURE, TRUE, 0);
    HOST_CHECK_MSG(CywSdioChipSilent(&Adapter), "a radio that worked again is not reloaded any more");
}

int main(void)
{
    ULONG Tries;

    NdisAllocateSpinLock(&Adapter.Lock);
    KeInitializeMutex(&Adapter.F2Lock, 0);
    KeInitializeMutex(&Adapter.CmdLock, 0);
    KeInitializeEvent(&Adapter.ScanDoneEvent, NotificationEvent, FALSE);

    Reset(TRUE);
    HOST_CHECK(CywSdioChipSilent(&Adapter));
    Adapter.SilentCommands = CYW_SILENT_COMMANDS - 1;
    HOST_CHECK(!CywSdioChipSilent(&Adapter));
    Adapter.FirmwareHalted = TRUE;
    HOST_CHECK(CywSdioChipSilent(&Adapter));

    Reset(TRUE);
    HOST_CHECK(CywSdioRecover(&Adapter) == STATUS_SUCCESS);
    HOST_CHECK(BringUps == 1 && Stops == 1 && Starts == 1 && Aborts == 1);
    HOST_CHECK_MSG(Disconnects == 1 && LinkDowns == 1, "the lost link was not reported");
    HOST_CHECK(Adapter.BusThreadRunning && !CywSdioChipSilent(&Adapter));

    Reset(FALSE);
    HOST_CHECK(CywSdioRecover(&Adapter) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Disconnects == 0 && LinkDowns == 0, "a link that was down was reported lost");

    Reset(TRUE);
    BringUpStatus = STATUS_IO_TIMEOUT;
    for (Tries = 0; Tries < 100 && CywSdioChipSilent(&Adapter); Tries++)
        HOST_CHECK(CywSdioRecover(&Adapter) == STATUS_IO_TIMEOUT);
    HOST_CHECK_MSG(Tries == CYW_RELOAD_TRIES, "a dead chip was reloaded %u times", Tries);
    HOST_CHECK(Starts == 0 && Adapter.FirmwareHalted && Disconnects == 1);

    Reset(TRUE);
    BusStatus = STATUS_IO_TIMEOUT;
    HOST_CHECK(CywSdioRecover(&Adapter) == STATUS_IO_TIMEOUT && BringUps == 0 && Adapter.FirmwareHalted);

    Reset(TRUE);
    Adapter.Halting = 1;
    HOST_CHECK(!NT_SUCCESS(CywSdioRecover(&Adapter)) && Starts == 0);
    Reset(FALSE);
    TestStuckRadio();
    return HOST_CHECK_DONE();
}
