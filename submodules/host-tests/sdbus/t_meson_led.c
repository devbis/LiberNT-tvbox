/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The system LED of a Meson box blinks while its storage works and is on otherwise
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bus/sd/sdbus.h"
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) (*(PULONG)(Register))
#define WRITE_REGISTER_ULONG(Register, Value) (*(PULONG)(Register) = (Value))
#include "drivers/bus/sd/mesonled.c"
#include <hostrt.h>

#define OTHER_PINS 0x000005A5UL
#define LED_PIN (1UL << 11)

static ULONG Registers[5];

static VOID NTAPI HostUnmap(PVOID Address, ULONG Size) { HOST_CHECK(Address == Registers && Size == sizeof(Registers)); }
static const FDT_DRIVER_IO HostIo = { .Unmap = HostUnmap };
PCFDT_DRIVER_IO NTAPI FdtDriverGetSystemIo(VOID) { return &HostIo; }
/* This test sets up the registers itself: the device tree has no LED for the driver to find */
NTSTATUS NTAPI FdtDriverOpenByCompatible(PCSTR Compatible, PFDT_DRIVER_TREE Tree) { return STATUS_NOT_FOUND; }

static BOOLEAN PinHigh(VOID)
{
    ULONG Value = Registers[MESONLED_OUTPUT / 4];

    HOST_CHECK_MSG((Value & ~LED_PIN) == OTHER_PINS, "other pins changed: 0x%x", (unsigned)Value);
    return (Value & LED_PIN) != 0;
}

static VOID Expire(VOID)
{
    HOST_CHECK_MSG(MesonLed.Timer.Header.Inserted, "the timer is not armed");
    KeCancelTimer(&MesonLed.Timer);
    MesonLedDpc(&MesonLed.Dpc, NULL, NULL, NULL);
}

static VOID TestBlink(BOOLEAN ActiveLow)
{
    static FDO_EXTENSION Storage, Other;

    Registers[MESONLED_OUTPUT / 4] = OTHER_PINS;
    SdBusMesonLedAttach(&Storage);
    SdBusMesonLedActivity(&Storage);
    HOST_CHECK_MSG(!MesonLed.Timer.Header.Inserted, "blinks without an LED");

    MesonLed.Registers = (PUCHAR)Registers;
    MesonLed.Length = sizeof(Registers);
    MesonLed.Mask = LED_PIN;
    MesonLed.ActiveLow = ActiveLow;
    MesonLedSet(TRUE);
    MesonLed.Ready = TRUE;
    HOST_CHECK(PinHigh() == !ActiveLow);

    SdBusMesonLedActivity(&Other);
    HOST_CHECK_MSG(!MesonLed.Timer.Header.Inserted, "a host that is no storage blinks the LED");

    SdBusMesonLedActivity(&Storage);
    Expire();
    HOST_CHECK_MSG(PinHigh() == ActiveLow, "on after the first transfer");
    SdBusMesonLedActivity(&Storage);
    Expire();
    HOST_CHECK_MSG(PinHigh() == !ActiveLow, "does not blink under load");
    SdBusMesonLedActivity(&Storage);
    Expire();
    HOST_CHECK(PinHigh() == ActiveLow);
    Expire();
    HOST_CHECK_MSG(PinHigh() == !ActiveLow, "stays off when the storage is idle");
    HOST_CHECK_MSG(!MesonLed.Timer.Header.Inserted, "the timer runs while the storage is idle");

    SdBusMesonLedAttach(&Other);
    SdBusMesonLedActivity(&Storage);
    Expire();
    SdBusMesonLedRelease(&Storage);
    HOST_CHECK_MSG(MesonLed.Ready, "stopped with one storage host left");
    SdBusMesonLedRelease(&Other);
    HOST_CHECK(PinHigh() == !ActiveLow && !MesonLed.Timer.Header.Inserted && !MesonLed.Ready && !MesonLed.Claimed);
}

int main(void)
{
    TestBlink(FALSE);
    TestBlink(TRUE);
    return HOST_CHECK_DONE();
}
