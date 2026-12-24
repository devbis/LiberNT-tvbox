/*
 * PROJECT:     LiberNT SD/SDIO/eMMC Bus Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Hardware-specific SDHCI hooks
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#ifndef _SDBUS_HARDWARE_H_
#define _SDBUS_HARDWARE_H_

#include "sdbus.h"

typedef struct _SDBUS_HARDWARE_OPS
{
    VOID (*Release)(_In_ PFDO_EXTENSION FdoExtension);
    VOID (*InitializeController)(_In_ PFDO_EXTENSION FdoExtension);
    VOID (*SelectPins)(_In_ PFDO_EXTENSION FdoExtension,
                       _In_ BOOLEAN MmcTiming);
    BOOLEAN (*CanVoltageSwitch)(_In_ PFDO_EXTENSION FdoExtension);
    NTSTATUS (*VoltageSwitch)(_In_ PFDO_EXTENSION FdoExtension,
                              _In_ BOOLEAN To18);
    NTSTATUS (*QueryUhsModes)(_In_ PFDO_EXTENSION FdoExtension,
                              _Out_ PULONG Modes);
    VOID (*GetSlotCapabilities)(_In_ PFDO_EXTENSION FdoExtension,
                                _Inout_ PULONG Capabilities,
                                _Inout_ PULONG Capabilities2);
    ULONG (*GetBaseClock)(_In_ PFDO_EXTENSION FdoExtension);
    NTSTATUS (*SetHs400EnhancedStrobe)(_In_ PFDO_EXTENSION FdoExtension,
                                       _In_ BOOLEAN Enable);
    NTSTATUS (*PreInitializeController)(_In_ PFDO_EXTENSION FdoExtension);
    NTSTATUS (*PostInitializeController)(_In_ PFDO_EXTENSION FdoExtension);
} SDBUS_HARDWARE_OPS, *PSDBUS_HARDWARE_OPS;

typedef struct _SDBUS_HARDWARE_EXTENSION
{
    const SDBUS_HARDWARE_OPS *Ops;
} SDBUS_HARDWARE_EXTENSION, *PSDBUS_HARDWARE_EXTENSION;

NTSTATUS
SdBusHardwareMapResources(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ PHYSICAL_ADDRESS HostPhysicalAddress,
    _In_ PCM_PARTIAL_RESOURCE_LIST PartialList);

VOID
SdBusHardwareGetSlotCapabilities(
    _In_ PFDO_EXTENSION FdoExtension,
    _Inout_ PULONG Capabilities,
    _Inout_ PULONG Capabilities2);

VOID
SdBusHardwareRelease(
    _In_ PFDO_EXTENSION FdoExtension);

VOID
SdBusHardwareInitializeController(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusHardwarePreInitializeController(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusHardwarePostInitializeController(
    _In_ PFDO_EXTENSION FdoExtension);

VOID
SdBusHardwareSelectPins(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ BOOLEAN MmcTiming);

BOOLEAN
SdBusHardwareCanVoltageSwitch(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusHardwareVoltageSwitch(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ BOOLEAN To18);

NTSTATUS
SdBusHardwareQueryUhsModes(
    _In_ PFDO_EXTENSION FdoExtension,
    _Out_ PULONG Modes);

ULONG
SdBusHardwareGetBaseClock(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusHardwareSetHs400EnhancedStrobe(
    _In_ PFDO_EXTENSION FdoExtension,
    _In_ BOOLEAN Enable);

NTSTATUS
SdBusHardwareAttach(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusK1xAttach(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusJh7110Attach(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusMesonAttach(
    _In_ PFDO_EXTENSION FdoExtension);

NTSTATUS
SdBusRk3328Attach(
    _In_ PFDO_EXTENSION FdoExtension);

/* Blinks the LED of the device tree while a Meson storage host transfers data */
VOID
SdBusMesonLedAttach(
    _In_ PFDO_EXTENSION FdoExtension);

VOID
SdBusMesonLedRelease(
    _In_ PFDO_EXTENSION FdoExtension);

VOID
SdBusMesonLedActivity(
    _In_ PFDO_EXTENSION FdoExtension);

/* Flashes the activity LED (H96 Max V11 SD card controller only; no-op elsewhere). */
VOID
SdBusRk3328Activity(
    _In_ PFDO_EXTENSION FdoExtension);

#endif /* _SDBUS_HARDWARE_H_ */
