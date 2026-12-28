/*
 * PROJECT:     LiberNT Amlogic Meson infrared receiver driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keyboard port driver for the remote control of Amlogic TV boxes
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <ntddkbd.h>
#include <kbdmou.h>
#include <libernt/drivers/fdtdrv.h>
#include <libernt/drivers/mesonsc2.h>

#include "nec.h"
#include "keymap.h"

#define NDEBUG
#include <debug.h>

#define MESONIR_REG0                0x10
#define MESONIR_REG0_BASE_TIME      0x00000FFFUL
#define MESONIR_STATUS              0x18
#define MESONIR_REG1                0x1C
#define MESONIR_REG1_RESET          (1UL << 0)
#define MESONIR_REG1_IRQ_MASK       (3UL << 2)
#define MESONIR_REG1_IRQ_BOTH_EDGES (1UL << 2)
#define MESONIR_REG1_ENABLE         (1UL << 15)
#define MESONIR_REG1_TIME_SHIFT     16
#define MESONIR_REG1_TIME_MASK      0x1FFFUL
#define MESONIR_REG2                0x20
#define MESONIR_REG2_MODE_MASK      0x0FUL
#define MESONIR_REG2_MODE_RAW       0x02UL
#define MESONIR_REGISTERS_LENGTH    0x24
#define MESONIR_TICK_US             10

#define MESONIR_PIN_FUNCTION        1UL
#define MESONIR_PIN_SHIFT           20

#define MESONIR_QUEUE_SIZE          8
#define MESONIR_RELEASE_MS          250
#define MESONIR_REPEATS_BEFORE_TYPEMATIC 4

typedef struct _MESONIR_EVENT
{
    NEC_EVENT Type;
    ULONG Frame;
} MESONIR_EVENT, *PMESONIR_EVENT;

typedef struct _MESONIR_EXTENSION
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT Pdo;
    IO_REMOVE_LOCK RemoveLock;
    PUCHAR Registers;
    PKINTERRUPT Interrupt;

    /* Owned by the interrupt lock */
    NEC_DECODER Decoder;
    MESONIR_EVENT Queue[MESONIR_QUEUE_SIZE];
    ULONG QueueHead;
    ULONG QueueCount;

    /* Owned by Lock */
    KSPIN_LOCK Lock;
    CONNECT_DATA ConnectData;
    USHORT HeldScanCode;
    ULONG RepeatCount;
    BOOLEAN Started;

    KDPC EventDpc;
    KTIMER ReleaseTimer;
    KDPC ReleaseDpc;
    KEYBOARD_INDICATOR_PARAMETERS Indicators;
    KEYBOARD_TYPEMATIC_PARAMETERS Typematic;
} MESONIR_EXTENSION, *PMESONIR_EXTENSION;

typedef struct _MESONIR_POP
{
    PMESONIR_EXTENSION Extension;
    MESONIR_EVENT Event;
} MESONIR_POP, *PMESONIR_POP;

static ULONG
MesonIrRead(
    _In_ PMESONIR_EXTENSION Extension,
    _In_ ULONG Register)
{
    return READ_REGISTER_ULONG((PULONG)(Extension->Registers + Register));
}

static VOID
MesonIrUpdate(
    _In_ PMESONIR_EXTENSION Extension,
    _In_ ULONG Register,
    _In_ ULONG Mask,
    _In_ ULONG Value)
{
    ASSERT((Value & ~Mask) == 0);
    WRITE_REGISTER_ULONG((PULONG)(Extension->Registers + Register), (MesonIrRead(Extension, Register) & ~Mask) | Value);
}

static BOOLEAN
NTAPI
MesonIrInterruptService(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID Context)
{
    PMESONIR_EXTENSION Extension = Context;
    PMESONIR_EVENT Event;
    NEC_EVENT Type;
    ULONG Ticks;

    UNREFERENCED_PARAMETER(Interrupt);
    ASSERT(Extension->Registers != NULL);
    ASSERT(Extension->QueueCount <= MESONIR_QUEUE_SIZE);

    MesonIrRead(Extension, MESONIR_STATUS);
    Ticks = (MesonIrRead(Extension, MESONIR_REG1) >> MESONIR_REG1_TIME_SHIFT) & MESONIR_REG1_TIME_MASK;
    Type = NecDecodeEdge(&Extension->Decoder, Ticks * MESONIR_TICK_US);
    if (Type != NecEventNone && Extension->QueueCount < MESONIR_QUEUE_SIZE)
    {
        Event = &Extension->Queue[(Extension->QueueHead + Extension->QueueCount) % MESONIR_QUEUE_SIZE];
        Event->Type = Type;
        Event->Frame = Extension->Decoder.Frame;
        Extension->QueueCount++;
        KeInsertQueueDpc(&Extension->EventDpc, NULL, NULL);
    }
    return TRUE;
}

static BOOLEAN
NTAPI
MesonIrPopEvent(
    _In_ PVOID Context)
{
    PMESONIR_POP Pop = Context;
    PMESONIR_EXTENSION Extension = Pop->Extension;

    ASSERT(Extension->QueueHead < MESONIR_QUEUE_SIZE);
    ASSERT(Extension->QueueCount <= MESONIR_QUEUE_SIZE);
    if (Extension->QueueCount == 0)
        return FALSE;
    Pop->Event = Extension->Queue[Extension->QueueHead];
    Extension->QueueHead = (Extension->QueueHead + 1) % MESONIR_QUEUE_SIZE;
    Extension->QueueCount--;
    return TRUE;
}

static VOID
MesonIrReportKeyLocked(
    _In_ PMESONIR_EXTENSION Extension,
    _In_ USHORT ScanCode,
    _In_ BOOLEAN Release)
{
    PSERVICE_CALLBACK_ROUTINE ClassService = (PSERVICE_CALLBACK_ROUTINE)Extension->ConnectData.ClassService;
    KEYBOARD_INPUT_DATA Input;
    ULONG Consumed = 0;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(ScanCode != 0);
    if (ClassService == NULL)
        return;

    RtlZeroMemory(&Input, sizeof(Input));
    Input.MakeCode = ScanCode & 0xFF;
    Input.Flags = (Release ? KEY_BREAK : KEY_MAKE) | ((ScanCode & MESONIR_E0) ? KEY_E0 : 0);
    ClassService(Extension->ConnectData.ClassDeviceObject, &Input, &Input + 1, &Consumed);
}

static VOID
MesonIrReleaseHeldKeyLocked(
    _In_ PMESONIR_EXTENSION Extension)
{
    if (Extension->HeldScanCode != 0)
    {
        MesonIrReportKeyLocked(Extension, Extension->HeldScanCode, TRUE);
        Extension->HeldScanCode = 0;
    }
}

static VOID
MesonIrHandleEventLocked(
    _In_ PMESONIR_EXTENSION Extension,
    _In_ const MESONIR_EVENT *Event)
{
    LARGE_INTEGER DueTime;

    ASSERT(Event->Type == NecEventFrame || Event->Type == NecEventRepeat);
    if (Event->Type == NecEventFrame)
    {
        MesonIrReleaseHeldKeyLocked(Extension);
        Extension->HeldScanCode = MesonIrFindScanCode(Event->Frame);
        Extension->RepeatCount = 0;
        if (Extension->HeldScanCode == 0)
        {
            DPRINT1("MESONIR: no key for address 0x%04lx command 0x%02lx\n", Event->Frame & 0xFFFF, (Event->Frame >> 16) & 0xFF);
            return;
        }
        MesonIrReportKeyLocked(Extension, Extension->HeldScanCode, FALSE);
    }
    else
    {
        if (Extension->HeldScanCode == 0)
            return;
        if (++Extension->RepeatCount >= MESONIR_REPEATS_BEFORE_TYPEMATIC)
            MesonIrReportKeyLocked(Extension, Extension->HeldScanCode, FALSE);
    }

    DueTime.QuadPart = -10000LL * MESONIR_RELEASE_MS;
    KeSetTimer(&Extension->ReleaseTimer, DueTime, &Extension->ReleaseDpc);
}

static VOID
NTAPI
MesonIrEventDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PMESONIR_EXTENSION Extension = Context;
    MESONIR_POP Pop;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    Pop.Extension = Extension;
    KeAcquireSpinLockAtDpcLevel(&Extension->Lock);
    while (Extension->Started && KeSynchronizeExecution(Extension->Interrupt, MesonIrPopEvent, &Pop))
        MesonIrHandleEventLocked(Extension, &Pop.Event);
    KeReleaseSpinLockFromDpcLevel(&Extension->Lock);
}

static VOID
NTAPI
MesonIrReleaseDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PMESONIR_EXTENSION Extension = Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLockAtDpcLevel(&Extension->Lock);
    /* A repeat that arrived while this DPC waited for the lock has set the timer again */
    if (KeReadStateTimer(&Extension->ReleaseTimer))
        MesonIrReleaseHeldKeyLocked(Extension);
    KeReleaseSpinLockFromDpcLevel(&Extension->Lock);
}

typedef struct _MESONIR_PIN
{
    PCSTR Controller;
    PCSTR Group;
    ULONG Offset;
    BOOLEAN Sc2Clock;
} MESONIR_PIN;

/* GPIOAO_5 on the G12A family, GPIOD_5 on the SC2 */
static const MESONIR_PIN MesonIrPins[] =
{
    { "amlogic,meson-g12a-aobus-pinctrl", "remote_ao_input", 0x00, FALSE },
    { "amlogic,meson-sc2-periphs-pinctrl", "remote_input_d5", 0x40, TRUE },
};

static const MESONIR_PIN *
MesonIrFindPin(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Controller,
    _In_ ULONG Mux)
{
    const VOID *Compatible, *Groups;
    ULONG CompatibleLength, GroupsLength, Index;

    PAGED_CODE();
    Compatible = FdtGetProperty(&Tree->Fdt, Controller, "compatible", &CompatibleLength);
    Groups = FdtGetProperty(&Tree->Fdt, Mux, "groups", &GroupsLength);
    if (Compatible == NULL || Groups == NULL)
        return NULL;
    for (Index = 0; Index < RTL_NUMBER_OF(MesonIrPins); ++Index)
    {
        if (FdtStringListContains(Compatible, CompatibleLength, MesonIrPins[Index].Controller) &&
            FdtStringListContains(Groups, GroupsLength, MesonIrPins[Index].Group))
            return &MesonIrPins[Index];
    }
    return NULL;
}

/* Routes the receiver to its pin, as the pinctrl-0 of the node asks */
static NTSTATUS
MesonIrSelectPin(
    _In_ PMESONIR_EXTENSION Extension)
{
    const MESONIR_PIN *Pin;
    FDT_DRIVER_TREE Tree;
    ULONG Phandle, Pins, Mux, Controller, Bank, Index, Length;
    PUCHAR Registers;
    PULONG Register;
    NTSTATUS Status;

    PAGED_CODE();
    Status = FdtDriverOpen(Extension->Pdo, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!FdtReadU32(&Tree.Fdt, Tree.Node, "pinctrl-0", &Phandle))
        goto Exit;
    Pins = FdtDriverFindPhandle(&Tree, Phandle);
    if (Pins == FDT_NO_NODE)
        goto Exit;
    Mux = FdtFirstChild(&Tree.Fdt, Pins);
    Controller = FdtDriverFindParentNode(&Tree, Pins);
    if (Mux == FDT_NO_NODE || Controller == FDT_NO_NODE)
        goto Exit;
    Pin = MesonIrFindPin(&Tree, Controller, Mux);
    if (Pin == NULL)
        goto Exit;
    if (Pin->Sc2Clock)
    {
        Status = MesonSc2EnableClock(&Tree, Tree.Node, 0);
        if (!NT_SUCCESS(Status))
            goto Exit;
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    for (Bank = FdtFirstChild(&Tree.Fdt, Controller); Bank != FDT_NO_NODE; Bank = FdtNextSibling(&Tree.Fdt, Bank))
    {
        if (FdtGetProperty(&Tree.Fdt, Bank, "gpio-controller", &Length) != NULL)
            break;
    }
    if (Bank == FDT_NO_NODE)
        goto Exit;
    Index = FdtDriverFindRegIndex(&Tree, Bank, "mux");
    if (Index == MAXULONG)
        goto Exit;
    Registers = FdtDriverMapReg(&Tree, Bank, Index, NULL, &Length);
    if (Registers == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }
    if (Length >= Pin->Offset + sizeof(ULONG))
    {
        Register = (PULONG)(Registers + Pin->Offset);
        WRITE_REGISTER_ULONG(Register, (READ_REGISTER_ULONG(Register) & ~(0xFUL << MESONIR_PIN_SHIFT)) |
                                       (MESONIR_PIN_FUNCTION << MESONIR_PIN_SHIFT));
        Status = STATUS_SUCCESS;
    }
    Tree.Io->Unmap(Registers, Length);

Exit:
    FdtDriverClose(&Tree);
    return Status;
}

static VOID
MesonIrStop(
    _In_ PMESONIR_EXTENSION Extension)
{
    KIRQL OldIrql;

    PAGED_CODE();
    KeAcquireSpinLock(&Extension->Lock, &OldIrql);
    Extension->Started = FALSE;
    MesonIrReleaseHeldKeyLocked(Extension);
    KeReleaseSpinLock(&Extension->Lock, OldIrql);

    if (Extension->Interrupt != NULL)
    {
        MesonIrUpdate(Extension, MESONIR_REG1, MESONIR_REG1_ENABLE, 0);
        IoDisconnectInterrupt(Extension->Interrupt);
    }
    KeCancelTimer(&Extension->ReleaseTimer);
    KeFlushQueuedDpcs();
    Extension->Interrupt = NULL;
    if (Extension->Registers != NULL)
    {
        MmUnmapIoSpace(Extension->Registers, MESONIR_REGISTERS_LENGTH);
        Extension->Registers = NULL;
    }
}

static NTSTATUS
MesonIrStart(
    _In_ PMESONIR_EXTENSION Extension,
    _In_opt_ PCM_RESOURCE_LIST Resources)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor, Memory = NULL, Interrupt = NULL;
    PHYSICAL_ADDRESS Address;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG i;

    PAGED_CODE();
    ASSERT(Extension->Interrupt == NULL);
    ASSERT(Extension->Registers == NULL);
    if (Resources == NULL || Resources->Count == 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (i = 0; i < Resources->List[0].PartialResourceList.Count; i++)
    {
        Descriptor = &Resources->List[0].PartialResourceList.PartialDescriptors[i];
        if (Descriptor->Type == CmResourceTypeMemory && Memory == NULL)
            Memory = Descriptor;
        else if (Descriptor->Type == CmResourceTypeInterrupt && Interrupt == NULL)
            Interrupt = Descriptor;
    }
    if (Memory == NULL || Interrupt == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    /* The device tree gives 0x20 bytes, but the decoder mode is in the register right after them */
    Address = Memory->u.Memory.Start;
    Extension->Registers = MmMapIoSpace(Address, MESONIR_REGISTERS_LENGTH, MmNonCached);
    if (Extension->Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = MesonIrSelectPin(Extension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MESONIR: cannot select the receiver pin (0x%08lx)\n", Status);
        goto Failure;
    }

    RtlZeroMemory(&Extension->Decoder, sizeof(Extension->Decoder));
    Extension->QueueHead = 0;
    Extension->QueueCount = 0;
    MesonIrUpdate(Extension, MESONIR_REG1, MESONIR_REG1_ENABLE, 0);
    MesonIrUpdate(Extension, MESONIR_REG1, MESONIR_REG1_RESET, MESONIR_REG1_RESET);
    MesonIrUpdate(Extension, MESONIR_REG1, MESONIR_REG1_RESET, 0);
    MesonIrUpdate(Extension, MESONIR_REG2, MESONIR_REG2_MODE_MASK, MESONIR_REG2_MODE_RAW);
    MesonIrUpdate(Extension, MESONIR_REG0, MESONIR_REG0_BASE_TIME, MESONIR_TICK_US - 1);
    MesonIrUpdate(Extension, MESONIR_REG1, MESONIR_REG1_IRQ_MASK, MESONIR_REG1_IRQ_BOTH_EDGES);

    Status = IoConnectInterrupt(&Extension->Interrupt,
                                MesonIrInterruptService,
                                Extension,
                                NULL,
                                Interrupt->u.Interrupt.Vector,
                                (KIRQL)Interrupt->u.Interrupt.Level,
                                (KIRQL)Interrupt->u.Interrupt.Level,
                                (Interrupt->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive,
                                Interrupt->ShareDisposition == CmResourceShareShared,
                                Interrupt->u.Interrupt.Affinity,
                                FALSE);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MESONIR: cannot connect the interrupt (0x%08lx)\n", Status);
        Extension->Interrupt = NULL;
        goto Failure;
    }

    KeAcquireSpinLock(&Extension->Lock, &OldIrql);
    Extension->HeldScanCode = 0;
    Extension->Started = TRUE;
    KeReleaseSpinLock(&Extension->Lock, OldIrql);
    MesonIrUpdate(Extension, MESONIR_REG1, MESONIR_REG1_ENABLE, MESONIR_REG1_ENABLE);
    return STATUS_SUCCESS;

Failure:
    MmUnmapIoSpace(Extension->Registers, MESONIR_REGISTERS_LENGTH);
    Extension->Registers = NULL;
    return Status;
}

static NTSTATUS
MesonIrComplete(
    _Inout_ PIRP Irp,
    _In_ NTSTATUS Status,
    _In_ ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS
MesonIrReturnData(
    _Inout_ PIRP Irp,
    _In_reads_bytes_(Length) const VOID *Data,
    _In_ ULONG Length)
{
    if (IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength < Length)
        return MesonIrComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);
    RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, Data, Length);
    return MesonIrComplete(Irp, STATUS_SUCCESS, Length);
}

static NTSTATUS
MesonIrTakeData(
    _Inout_ PIRP Irp,
    _Out_writes_bytes_(Length) PVOID Data,
    _In_ ULONG Length)
{
    if (IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.InputBufferLength < Length)
        return MesonIrComplete(Irp, STATUS_INVALID_PARAMETER, 0);
    RtlCopyMemory(Data, Irp->AssociatedIrp.SystemBuffer, Length);
    return MesonIrComplete(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS
NTAPI
MesonIrInternalDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    static const KEYBOARD_INDICATOR_TRANSLATION NoIndicators = { 0 };
    PMESONIR_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    KEYBOARD_ATTRIBUTES Attributes;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_INTERNAL_KEYBOARD_CONNECT:
            if (Stack->Parameters.DeviceIoControl.InputBufferLength < sizeof(CONNECT_DATA))
                return MesonIrComplete(Irp, STATUS_INVALID_PARAMETER, 0);
            KeAcquireSpinLock(&Extension->Lock, &OldIrql);
            if (Extension->ConnectData.ClassService != NULL)
                Status = STATUS_SHARING_VIOLATION;
            else
                Extension->ConnectData = *(PCONNECT_DATA)Stack->Parameters.DeviceIoControl.Type3InputBuffer;
            KeReleaseSpinLock(&Extension->Lock, OldIrql);
            return MesonIrComplete(Irp, Status, 0);

        case IOCTL_INTERNAL_KEYBOARD_DISCONNECT:
            KeAcquireSpinLock(&Extension->Lock, &OldIrql);
            RtlZeroMemory(&Extension->ConnectData, sizeof(Extension->ConnectData));
            KeReleaseSpinLock(&Extension->Lock, OldIrql);
            return MesonIrComplete(Irp, STATUS_SUCCESS, 0);

        case IOCTL_KEYBOARD_QUERY_ATTRIBUTES:
            RtlZeroMemory(&Attributes, sizeof(Attributes));
            Attributes.KeyboardIdentifier.Type = 4;
            Attributes.KeyboardMode = 1;
            Attributes.NumberOfFunctionKeys = 12;
            Attributes.NumberOfKeysTotal = 101;
            Attributes.InputDataQueueLength = 1;
            Attributes.KeyRepeatMinimum = Extension->Typematic;
            Attributes.KeyRepeatMaximum = Extension->Typematic;
            return MesonIrReturnData(Irp, &Attributes, sizeof(Attributes));

        case IOCTL_KEYBOARD_QUERY_INDICATORS:
            return MesonIrReturnData(Irp, &Extension->Indicators, sizeof(Extension->Indicators));

        case IOCTL_KEYBOARD_SET_INDICATORS:
            return MesonIrTakeData(Irp, &Extension->Indicators, sizeof(Extension->Indicators));

        case IOCTL_KEYBOARD_QUERY_TYPEMATIC:
            return MesonIrReturnData(Irp, &Extension->Typematic, sizeof(Extension->Typematic));

        case IOCTL_KEYBOARD_SET_TYPEMATIC:
            return MesonIrTakeData(Irp, &Extension->Typematic, sizeof(Extension->Typematic));

        case IOCTL_KEYBOARD_QUERY_INDICATOR_TRANSLATION:
            return MesonIrReturnData(Irp, &NoIndicators, sizeof(NoIndicators));

        default:
            return MesonIrComplete(Irp, STATUS_NOT_SUPPORTED, 0);
    }
}

static NTSTATUS
NTAPI
MesonIrPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMESONIR_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    PAGED_CODE();
    Status = IoAcquireRemoveLock(&Extension->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return MesonIrComplete(Irp, Status, 0);

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status))
                Status = MesonIrStart(Extension, Stack->Parameters.StartDevice.AllocatedResourcesTranslated);
            IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
            return MesonIrComplete(Irp, Status, 0);

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            MesonIrStop(Extension);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            MesonIrStop(Extension);
            IoReleaseRemoveLockAndWait(&Extension->RemoveLock, Irp);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(Extension->LowerDevice, Irp);
            IoDetachDevice(Extension->LowerDevice);
            IoDeleteDevice(DeviceObject);
            return Status;

        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(Extension->LowerDevice, Irp);
    IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
    return Status;
}

static NTSTATUS
NTAPI
MesonIrPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMESONIR_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS
NTAPI
MesonIrPassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMESONIR_EXTENSION Extension = DeviceObject->DeviceExtension;

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS
NTAPI
MesonIrCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return MesonIrComplete(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS
NTAPI
MesonIrAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PMESONIR_EXTENSION Extension;
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    PAGED_CODE();
    Status = IoCreateDevice(DriverObject,
                            sizeof(MESONIR_EXTENSION),
                            NULL,
                            FILE_DEVICE_KEYBOARD,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    Extension = DeviceObject->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Self = DeviceObject;
    Extension->Pdo = PhysicalDeviceObject;
    Extension->Typematic.Rate = 30;
    Extension->Typematic.Delay = 250;
    IoInitializeRemoveLock(&Extension->RemoveLock, 'rIsM', 0, 0);
    KeInitializeSpinLock(&Extension->Lock);
    KeInitializeDpc(&Extension->EventDpc, MesonIrEventDpc, Extension);
    KeInitializeTimer(&Extension->ReleaseTimer);
    KeInitializeDpc(&Extension->ReleaseDpc, MesonIrReleaseDpc, Extension);

    Extension->LowerDevice = IoAttachDeviceToDeviceStack(DeviceObject, PhysicalDeviceObject);
    if (Extension->LowerDevice == NULL)
    {
        IoDeleteDevice(DeviceObject);
        return STATUS_NO_SUCH_DEVICE;
    }

    DeviceObject->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID
NTAPI
MesonIrUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);

    DriverObject->DriverExtension->AddDevice = MesonIrAddDevice;
    DriverObject->DriverUnload = MesonIrUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = MesonIrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = MesonIrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = MesonIrInternalDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = MesonIrPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = MesonIrPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = MesonIrPassThrough;
    return STATUS_SUCCESS;
}
