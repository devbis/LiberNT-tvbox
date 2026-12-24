/*
 * PROJECT:     LiberNT SD Bus Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Storage activity on the system LED of Amlogic G12A and SM1 boxes
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "sdbus.h"
#include "hardware.h"
#include <libernt/drivers/fdtdrv.h>

#define NDEBUG
#include <debug.h>

#define MESONLED_DIRECTION          0x00
#define MESONLED_OUTPUT             0x10
#define MESONLED_GPIO_LENGTH        (MESONLED_OUTPUT + sizeof(ULONG))
#define MESONLED_AO_PINS            12
#define MESONLED_ACTIVE_LOW         1UL
#define MESONLED_BLINK_MS           50
#define MESONLED_MAX_OWNERS         4

typedef struct _MESONLED
{
    volatile PFDO_EXTENSION Owners[MESONLED_MAX_OWNERS];
    PUCHAR Registers;
    ULONG Length;
    ULONG Mask;
    BOOLEAN ActiveLow;
    BOOLEAN Lit;
    volatile LONG Claimed;
    volatile LONG Ready;
    volatile LONG Blinking;
    volatile LONG Busy;
    KTIMER Timer;
    KDPC Dpc;
} MESONLED;

static MESONLED MesonLed;

static VOID
MesonLedSet(_In_ BOOLEAN Lit)
{
    PULONG Register = (PULONG)(MesonLed.Registers + MESONLED_OUTPUT);
    ULONG Value = READ_REGISTER_ULONG(Register);

    MesonLed.Lit = Lit;
    if (Lit != MesonLed.ActiveLow)
        Value |= MesonLed.Mask;
    else
        Value &= ~MesonLed.Mask;
    WRITE_REGISTER_ULONG(Register, Value);
}

static VOID
MesonLedArm(VOID)
{
    LARGE_INTEGER DueTime;

    DueTime.QuadPart = -10000LL * MESONLED_BLINK_MS;
    KeSetTimer(&MesonLed.Timer, DueTime, &MesonLed.Dpc);
}

/* The LED is on while the storage is idle, so it still shows that the box runs */
static VOID
NTAPI
MesonLedDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (InterlockedExchange(&MesonLed.Busy, FALSE))
    {
        MesonLedSet(!MesonLed.Lit);
        MesonLedArm();
        return;
    }
    MesonLedSet(TRUE);
    InterlockedExchange(&MesonLed.Blinking, FALSE);
}

static BOOLEAN
MesonLedOpen(VOID)
{
    FDT_DRIVER_TREE Tree;
    const UCHAR *Property;
    ULONG Led, Bank, Controller, Pin, Index, Length, MuxLength;
    PUCHAR Mux;
    PULONG Register;

    PAGED_CODE();
    if (!NT_SUCCESS(FdtDriverOpenByCompatible("gpio-leds", &Tree)))
        return FALSE;

    Led = FdtFirstChild(&Tree.Fdt, Tree.Node);
    if (Led == FDT_NO_NODE)
        goto Exit;
    Property = FdtGetProperty(&Tree.Fdt, Led, "gpios", &Length);
    if (Property == NULL || Length != 3 * sizeof(ULONG))
        goto Exit;
    Bank = FdtDriverFindPhandle(&Tree, FdtReadBigEndian32(Property));
    Pin = FdtReadBigEndian32(Property + sizeof(ULONG));
    MesonLed.ActiveLow = (FdtReadBigEndian32(Property + 2 * sizeof(ULONG)) & MESONLED_ACTIVE_LOW) != 0;
    if (Bank == FDT_NO_NODE || Pin >= MESONLED_AO_PINS)
        goto Exit;
    Controller = FdtDriverFindParentNode(&Tree, Bank);
    if (Controller == FDT_NO_NODE)
        goto Exit;
    Property = FdtGetProperty(&Tree.Fdt, Controller, "compatible", &Length);
    if (Property == NULL || !FdtStringListContains(Property, Length, "amlogic,meson-g12a-aobus-pinctrl"))
        goto Exit;

    Index = FdtDriverFindRegIndex(&Tree, Bank, "mux");
    if (Index == MAXULONG)
        goto Exit;
    Mux = FdtDriverMapReg(&Tree, Bank, Index, NULL, &MuxLength);
    if (Mux == NULL)
        goto Exit;
    Index = FdtDriverFindRegIndex(&Tree, Bank, "gpio");
    if (Index != MAXULONG)
        MesonLed.Registers = FdtDriverMapReg(&Tree, Bank, Index, NULL, &MesonLed.Length);
    if (MesonLed.Registers != NULL &&
        (MesonLed.Length < MESONLED_GPIO_LENGTH || MuxLength < (Pin / 8 + 1) * sizeof(ULONG)))
    {
        Tree.Io->Unmap(MesonLed.Registers, MesonLed.Length);
        MesonLed.Registers = NULL;
    }
    if (MesonLed.Registers != NULL)
    {
        MesonLed.Mask = 1UL << Pin;
        MesonLedSet(TRUE);
        Register = (PULONG)(MesonLed.Registers + MESONLED_DIRECTION);
        WRITE_REGISTER_ULONG(Register, READ_REGISTER_ULONG(Register) & ~MesonLed.Mask);
        Register = (PULONG)Mux + Pin / 8;
        WRITE_REGISTER_ULONG(Register, READ_REGISTER_ULONG(Register) & ~(0xFUL << (Pin % 8 * 4)));
    }
    Tree.Io->Unmap(Mux, MuxLength);

Exit:
    FdtDriverClose(&Tree);
    return MesonLed.Registers != NULL;
}

VOID
SdBusMesonLedAttach(_In_ PFDO_EXTENSION FdoExtension)
{
    ULONG Index;

    PAGED_CODE();
    if (InterlockedCompareExchange(&MesonLed.Claimed, TRUE, FALSE) == FALSE)
    {
        KeInitializeTimer(&MesonLed.Timer);
        KeInitializeDpc(&MesonLed.Dpc, MesonLedDpc, NULL);
        if (MesonLedOpen())
            InterlockedExchange(&MesonLed.Ready, TRUE);
    }
    for (Index = 0; Index < MESONLED_MAX_OWNERS; Index++)
    {
        if (InterlockedCompareExchangePointer((PVOID volatile *)&MesonLed.Owners[Index], FdoExtension, NULL) == NULL)
            return;
    }
}

VOID
SdBusMesonLedActivity(_In_ PFDO_EXTENSION FdoExtension)
{
    ULONG Index;

    if (!MesonLed.Ready)
        return;
    for (Index = 0; MesonLed.Owners[Index] != FdoExtension; Index++)
    {
        if (Index == MESONLED_MAX_OWNERS - 1)
            return;
    }
    InterlockedExchange(&MesonLed.Busy, TRUE);
    if (InterlockedCompareExchange(&MesonLed.Blinking, TRUE, FALSE) == FALSE)
        MesonLedArm();
}

VOID
SdBusMesonLedRelease(_In_ PFDO_EXTENSION FdoExtension)
{
    BOOLEAN Owned = FALSE, Released = FALSE;
    ULONG Index;

    PAGED_CODE();
    for (Index = 0; Index < MESONLED_MAX_OWNERS; Index++)
    {
        if (MesonLed.Owners[Index] == FdoExtension)
        {
            MesonLed.Owners[Index] = NULL;
            Released = TRUE;
        }
        else if (MesonLed.Owners[Index] != NULL)
        {
            Owned = TRUE;
        }
    }
    if (!Released || Owned || !MesonLed.Ready)
        return;
    InterlockedExchange(&MesonLed.Ready, FALSE);
    /* An expiry that already runs arms the timer at most once more: the storage of the last owner is idle */
    InterlockedExchange(&MesonLed.Busy, FALSE);
    KeCancelTimer(&MesonLed.Timer);
    KeFlushQueuedDpcs();
    KeCancelTimer(&MesonLed.Timer);
    KeFlushQueuedDpcs();
    MesonLedSet(TRUE);
    FdtDriverGetSystemIo()->Unmap(MesonLed.Registers, MesonLed.Length);
    MesonLed.Registers = NULL;
    InterlockedExchange(&MesonLed.Blinking, FALSE);
    InterlockedExchange(&MesonLed.Claimed, FALSE);
}
