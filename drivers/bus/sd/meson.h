/*
 * PROJECT:     LiberNT SD/SDIO/eMMC Bus Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Amlogic Meson AXG/SM1 SD/eMMC host controller backend
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef _SDBUS_MESON_H_
#define _SDBUS_MESON_H_

#include "sdbus.h"

NTSTATUS
SdBusMesonAttach(_In_ PFDO_EXTENSION FdoExtension);

BOOLEAN
MesonMmcCardPresent(_In_ PFDO_EXTENSION FdoExtension);

VOID
MesonMmcStartCardDetectPolling(_In_ PFDO_EXTENSION FdoExtension);

VOID
MesonMmcStopCardDetectPolling(_In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
MesonMmcInitializeController(_In_ PFDO_EXTENSION FdoExtension);

BOOLEAN
MesonMmcUsesCardInterrupt(_In_ PFDO_EXTENSION FdoExtension);

BOOLEAN
NTAPI
MesonMmcInterruptService(_In_ PKINTERRUPT Interrupt, _In_ PVOID ServiceContext);

NTSTATUS
MesonMmcReset(_In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
MesonMmcEnableFastTiming(
    _In_ PFDO_EXTENSION FdoExtension,
    _Inout_updates_bytes_(512) PUCHAR ExtCsd,
    _In_ ULONG Rca);

NTSTATUS
MesonMmcVerifyFastTiming(
    _In_ PFDO_EXTENSION FdoExtension,
    _Inout_updates_bytes_(512) PUCHAR ExtCsd,
    _In_ ULONG Rca);

NTSTATUS
MesonMmcVerifyReads(_In_ PFDO_EXTENSION FdoExtension, _In_reads_bytes_(512) const UCHAR *ExtCsd);

NTSTATUS
MesonMmcSetClock(_In_ PFDO_EXTENSION FdoExtension, _In_ ULONG TargetClockKhz);

VOID
MesonMmcSetBusWidth(_In_ PFDO_EXTENSION FdoExtension, _In_ UCHAR BusWidth);

NTSTATUS
MesonMmcSendCommand(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ UCHAR CommandIndex,
    _In_ ULONG Argument,
    _In_ USHORT CommandFlags,
    _Out_opt_ PULONG Response);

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
    _Out_opt_ PULONG Response);

NTSTATUS
MesonMmcExecuteRequest(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ PSDCMD_DESCRIPTOR CmdDesc,
    _In_ ULONG Argument,
    _Inout_opt_ PMDL Mdl,
    _In_ ULONG DataLength,
    _In_ ULONG BlockSize,
    _In_ USHORT RequestFlags,
    _Out_opt_ PULONG Response);

#endif /* _SDBUS_MESON_H_ */
