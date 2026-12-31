/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An SDIO card on a Meson host reaches its function driver by interrupt, once per acknowledgement
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bus/sd/sdbus.h"

static ULONG HostRead(PULONG Register);
static VOID HostWrite(PULONG Register, ULONG Value);
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)

#include "drivers/bus/sd/meson.c"
#include "drivers/bus/sd/interface.c"
#undef NDEBUG
#include "drivers/bus/sd/hotplug.c"
#include "drivers/bus/sd/power.c"
#include <hostrt.h>

static ULONG Registers[0x100];
static BOOLEAN CardLine;
static ULONG Callbacks;

/* The status bits are write-one-to-clear, and the card's level sets its bit again for as long as it is asserted */
static ULONG HostRead(PULONG Register)
{
    if (Register == &Registers[MESON_STATUS / 4] && CardLine)
        *Register |= MESON_IRQ_CARD;
    return *Register;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    if (Register == &Registers[MESON_STATUS / 4])
        *Register &= ~Value;
    else
        *Register = Value;
}

static VOID CardInterrupt(PVOID Context, ULONG InterruptType)
{
    HOST_CHECK(Context == &Callbacks && InterruptType == SDBUS_INTTYPE_DEVICE);
    Callbacks++;
}

static BOOLEAN IsEnabled(VOID) { return (Registers[MESON_IRQ_ENABLE / 4] & MESON_IRQ_CARD) != 0; }

/* Delivers the interrupt line as the interrupt controller would: only while the host lets it through */
static BOOLEAN Deliver(PFDO_EXTENSION Fdo)
{
    KIRQL OldIrql;
    BOOLEAN Claimed;

    if (!(HostRead(&Registers[MESON_STATUS / 4]) & Registers[MESON_IRQ_ENABLE / 4]))
        return FALSE;
    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    Claimed = MesonMmcInterruptService(Fdo->InterruptObject, Fdo);
    KeLowerIrql(OldIrql);
    HOST_CHECK_MSG(Claimed && !IsEnabled(), "claimed %d, still enabled %d: a level interrupt would storm", Claimed, IsEnabled());
    HostRunDpc(&Fdo->CardDetectDpc);
    return TRUE;
}

int main(void)
{
    static SDBUS_MESON_EXTENSION Meson;
    static FDO_EXTENSION Fdo;
    static PDO_EXTENSION Pdo;
    static SDBUS_INTERFACE_CONTEXT Interface;
    static DEVICE_OBJECT Target;
    static UCHAR InterruptObject;
    SDBUS_INTERFACE_PARAMETERS Parameters = { 0 };

    Fdo.HostType = SdBusHostMeson;
    Fdo.HardwareExtension = (PVOID)&Meson;
    Fdo.RegisterBase = (PVOID)Registers;
    Fdo.Common.DeviceState = SdBusDeviceStateStarted;
    Fdo.Common.DevicePowerState = PowerDeviceD0;
    Fdo.InterruptObject = (PKINTERRUPT)&InterruptObject;
    Meson.WifiPowerSequencePresent = TRUE;
    KeInitializeSpinLock(&Fdo.Lock);
    InitializeListHead(&Fdo.ChildPdoList);
    KeInitializeDpc(&Fdo.CardDetectDpc, SdBusCardDetectDpc, &Fdo);
    Pdo.FdoExtension = &Fdo;
    Pdo.Present = TRUE;
    Pdo.FunctionNumber = 2;
    Pdo.CardType = SdCardTypeSdio;
    InsertTailList(&Fdo.ChildPdoList, &Pdo.ListEntry);
    Interface.PdoExtension = &Pdo;
    Interface.ReferenceCount = 1;
    KeInitializeSpinLock(&Interface.TargetLock);

    SdBusRefreshCardInterrupt(&Fdo);
    HOST_CHECK_MSG(!IsEnabled(), "enabled before a function driver asked for it");

    Parameters.Size = sizeof(Parameters);
    Parameters.SdioFlags = SDIO_FLAG_DO_NOT_MANAGE_IO_ENABLE;
    Parameters.TargetObject = &Target;
    Parameters.DeviceGeneratesInterrupts = TRUE;
    Parameters.CallbackAtDpcLevel = TRUE;
    Parameters.CallbackRoutine = CardInterrupt;
    Parameters.CallbackRoutineContext = &Callbacks;
    HOST_CHECK(SdBusInitializeInterfaceImpl(&Interface, &Parameters) == STATUS_SUCCESS);
    HOST_CHECK_MSG(IsEnabled(), "the function driver registered, its card cannot interrupt");
    HOST_CHECK(!Deliver(&Fdo) && Callbacks == 0);

    CardLine = TRUE;
    HOST_CHECK(Deliver(&Fdo));
    HOST_CHECK_MSG(Callbacks == 1, "%u callbacks for one interrupt", (unsigned)Callbacks);
    HOST_CHECK_MSG(!Deliver(&Fdo) && Callbacks == 1, "interrupted again before the acknowledgement");
    SdBusRefreshCardInterrupt(&Fdo);
    HOST_CHECK_MSG(!IsEnabled(), "a refresh enabled an interrupt that is not acknowledged");

    HOST_CHECK(SdBusAcknowledgeInterruptImpl(&Interface) == STATUS_SUCCESS && IsEnabled());
    HOST_CHECK_MSG(Deliver(&Fdo) && Callbacks == 2, "the card still asserts its line and is not heard");
    CardLine = FALSE;
    HOST_CHECK(SdBusAcknowledgeInterruptImpl(&Interface) == STATUS_SUCCESS && IsEnabled());
    HostWrite(&Registers[MESON_STATUS / 4], MESON_IRQ_CARD);
    HOST_CHECK(!Deliver(&Fdo) && Callbacks == 2);

    /* Clearing the status of a command must not lose a card interrupt */
    CardLine = TRUE;
    HostRead(&Registers[MESON_STATUS / 4]);
    CardLine = FALSE;
    HOST_CHECK(MesonMmcReset(&Fdo) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Deliver(&Fdo) && Callbacks == 3, "resetting the command status dropped the card interrupt");
    HOST_CHECK(SdBusAcknowledgeInterruptImpl(&Interface) == STATUS_SUCCESS);

    /* Before the controller loses power its interrupt has to be off, and it stays off until the power is back */
    HOST_CHECK(IsEnabled());
    HOST_CHECK(SdBusCloseRegistersSynchronized(&Fdo) && Fdo.Common.DevicePowerState == PowerDeviceD3);
    HOST_CHECK_MSG(!IsEnabled(), "the card can interrupt a controller without power");
    SdBusRefreshCardInterrupt(&Fdo);
    HOST_CHECK_MSG(!IsEnabled(), "a refresh reached the registers of a controller without power");
    Fdo.RegistersMapped = TRUE;
    HOST_CHECK_MSG(SdBusRestoreControllerState(&Fdo) == STATUS_DEVICE_CONFIGURATION_ERROR,
                   "the power-up did not go through the Meson setup, which refuses a host without a clock");
    Fdo.Common.DevicePowerState = PowerDeviceD0;
    SdBusRefreshCardInterrupt(&Fdo);
    HOST_CHECK_MSG(IsEnabled(), "the card interrupt did not come back with the power");

    Parameters.DeviceGeneratesInterrupts = FALSE;
    HOST_CHECK(SdBusInitializeInterfaceImpl(&Interface, &Parameters) == STATUS_SUCCESS);
    HOST_CHECK_MSG(!IsEnabled(), "still enabled after the function driver left");

    Meson.WifiPowerSequencePresent = FALSE;
    HOST_CHECK_MSG(!MesonMmcUsesCardInterrupt(&Fdo), "a slot without the radio connects an interrupt");
    return HOST_CHECK_DONE();
}
