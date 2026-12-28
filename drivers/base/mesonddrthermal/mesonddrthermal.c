/*
 * PROJECT:     LiberNT Amlogic G12A memory temperature sensor driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Reports the temperature at the memory controller of Amlogic SoCs as a thermal zone
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <initguid.h>
#include <poclass.h>
#include <libernt/drivers/fdtdrv.h>
#include <libernt/drivers/mesonsc2.h>

#include "tsensor.h"

#define NDEBUG
#include <debug.h>

#define DDRTHERMAL_CONFIG           0x04
#define DDRTHERMAL_CONFIG_ENABLE    ((1UL << 10) | (1UL << 9) | (1UL << 5) | (1UL << 3) | 3UL)
#define DDRTHERMAL_STATUS           0x40
#define DDRTHERMAL_LENGTH           (DDRTHERMAL_STATUS + sizeof(ULONG))
#define DDRTHERMAL_TRIM             0xF0

#define HHI_TS_CLK_CNTL             0x190
#define HHI_TS_CLK_ENABLE           (1UL << 8)

#define DDRTHERMAL_PERIOD_MS        1000
#define DDRTHERMAL_SETTLE_MS        20
#define DDRTHERMAL_SETTLE_ATTEMPTS  50
#define DDRTHERMAL_STEP_TENTHS      20
#define DDRTHERMAL_KELVIN(Tenths)   ((ULONG)((Tenths) + 2732))
#define DDRTHERMAL_CRITICAL_TENTHS  1100
#define DDRTHERMAL_SC2_CRITICAL     1050
#define DDRTHERMAL_SC2_TRIM_REGION  1
#define DDRTHERMAL_NO_TRIP          MAXULONG

typedef struct _DDRTHERMAL_EXTENSION
{
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT Pdo;
    IO_REMOVE_LOCK RemoveLock;
    PUCHAR Registers;
    ULONG Trim;
    LONG CriticalTenths;
    UNICODE_STRING InterfaceName;
    KTIMER Timer;
    KDPC Dpc;
    IO_CSQ Csq;
    KSPIN_LOCK Lock;

    /* Owned by Lock */
    LIST_ENTRY Queries;
    BOOLEAN Started;
    ULONG Stamp;
    LONG Tenths;
    LONG ReportedTenths;
} DDRTHERMAL_EXTENSION, *PDDRTHERMAL_EXTENSION;

DRIVER_INITIALIZE DriverEntry;

/* A query with the current stamp waits for the next temperature change, the kernel sends one after another */
static NTSTATUS NTAPI
DdrThermalInsertQuery(_In_ PIO_CSQ Csq, _In_ PIRP Irp, _In_opt_ PVOID InsertContext)
{
    PDDRTHERMAL_EXTENSION Extension = CONTAINING_RECORD(Csq, DDRTHERMAL_EXTENSION, Csq);

    UNREFERENCED_PARAMETER(InsertContext);
    if (!Extension->Started)
        return STATUS_DEVICE_NOT_READY;
    if (*(PULONG)Irp->AssociatedIrp.SystemBuffer != Extension->Stamp)
        return STATUS_RETRY;
    InsertTailList(&Extension->Queries, &Irp->Tail.Overlay.ListEntry);
    return STATUS_SUCCESS;
}

static VOID NTAPI
DdrThermalRemoveQuery(_In_ PIO_CSQ Csq, _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}

static PIRP NTAPI
DdrThermalPeekQuery(_In_ PIO_CSQ Csq, _In_opt_ PIRP Irp, _In_opt_ PVOID Context)
{
    PDDRTHERMAL_EXTENSION Extension = CONTAINING_RECORD(Csq, DDRTHERMAL_EXTENSION, Csq);
    PLIST_ENTRY Entry = Irp ? Irp->Tail.Overlay.ListEntry.Flink : Extension->Queries.Flink;

    UNREFERENCED_PARAMETER(Context);
    return (Entry == &Extension->Queries) ? NULL : CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
}

static VOID NTAPI
DdrThermalAcquireQueries(_In_ PIO_CSQ Csq, _Out_ PKIRQL Irql)
{
    KeAcquireSpinLock(&CONTAINING_RECORD(Csq, DDRTHERMAL_EXTENSION, Csq)->Lock, Irql);
}

static VOID NTAPI
DdrThermalReleaseQueries(_In_ PIO_CSQ Csq, _In_ KIRQL Irql)
{
    KeReleaseSpinLock(&CONTAINING_RECORD(Csq, DDRTHERMAL_EXTENSION, Csq)->Lock, Irql);
}

static NTSTATUS
DdrThermalComplete(
    _Inout_ PIRP Irp,
    _In_ NTSTATUS Status,
    _In_ ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static VOID NTAPI
DdrThermalCancelQuery(_In_ PIO_CSQ Csq, _In_ PIRP Irp)
{
    PDDRTHERMAL_EXTENSION Extension = CONTAINING_RECORD(Csq, DDRTHERMAL_EXTENSION, Csq);

    DdrThermalComplete(Irp, STATUS_CANCELLED, 0);
    IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
}

static BOOLEAN
DdrThermalRead(
    _In_ PDDRTHERMAL_EXTENSION Extension,
    _Out_ PLONG Tenths)
{
    return TSensorConvert(Extension->Trim, READ_REGISTER_ULONG((PULONG)(Extension->Registers + DDRTHERMAL_STATUS)), Tenths);
}

/* Returns TRUE when the pending queries have a new temperature to report */
static BOOLEAN
DdrThermalSample(
    _In_ PDDRTHERMAL_EXTENSION Extension)
{
    LONG Tenths;

    if (!DdrThermalRead(Extension, &Tenths))
        return FALSE;
    Extension->Tenths = Tenths;
    if (Tenths < Extension->ReportedTenths + DDRTHERMAL_STEP_TENTHS &&
        Tenths > Extension->ReportedTenths - DDRTHERMAL_STEP_TENTHS &&
        (Tenths >= Extension->CriticalTenths) == (Extension->ReportedTenths >= Extension->CriticalTenths))
    {
        return FALSE;
    }
    Extension->ReportedTenths = Tenths;
    if (++Extension->Stamp == MAXULONG)
        Extension->Stamp = 1;
    return TRUE;
}

static NTSTATUS
DdrThermalAnswer(
    _In_ PDDRTHERMAL_EXTENSION Extension,
    _Inout_ PIRP Irp)
{
    PTHERMAL_INFORMATION Information = Irp->AssociatedIrp.SystemBuffer;
    KIRQL OldIrql;

    ASSERT(IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(*Information));
    RtlZeroMemory(Information, sizeof(*Information));
    Information->PassiveTripPoint = DDRTHERMAL_NO_TRIP;
    Information->CriticalTripPoint = DDRTHERMAL_KELVIN(Extension->CriticalTenths);
    KeAcquireSpinLock(&Extension->Lock, &OldIrql);
    Information->ThermalStamp = Extension->Stamp;
    Information->CurrentTemperature = DDRTHERMAL_KELVIN(Extension->Tenths);
    KeReleaseSpinLock(&Extension->Lock, OldIrql);
    return DdrThermalComplete(Irp, STATUS_SUCCESS, sizeof(*Information));
}

static VOID
NTAPI
DdrThermalDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PDDRTHERMAL_EXTENSION Extension = Context;
    LARGE_INTEGER DueTime;
    BOOLEAN Changed = FALSE;
    PIRP Irp;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLockAtDpcLevel(&Extension->Lock);
    if (Extension->Started)
    {
        Changed = DdrThermalSample(Extension);
        DueTime.QuadPart = -10000LL * DDRTHERMAL_PERIOD_MS;
        KeSetTimer(&Extension->Timer, DueTime, &Extension->Dpc);
    }
    KeReleaseSpinLockFromDpcLevel(&Extension->Lock);

    while (Changed && (Irp = IoCsqRemoveNextIrp(&Extension->Csq, NULL)) != NULL)
    {
        DdrThermalAnswer(Extension, Irp);
        IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
    }
}

static VOID
DdrThermalStop(
    _In_ PDDRTHERMAL_EXTENSION Extension)
{
    KIRQL OldIrql;
    PIRP Irp;

    PAGED_CODE();
    if (Extension->InterfaceName.Buffer != NULL)
    {
        (VOID)IoSetDeviceInterfaceState(&Extension->InterfaceName, FALSE);
        RtlFreeUnicodeString(&Extension->InterfaceName);
    }
    KeAcquireSpinLock(&Extension->Lock, &OldIrql);
    Extension->Started = FALSE;
    KeReleaseSpinLock(&Extension->Lock, OldIrql);
    KeCancelTimer(&Extension->Timer);
    KeFlushQueuedDpcs();
    while ((Irp = IoCsqRemoveNextIrp(&Extension->Csq, NULL)) != NULL)
    {
        DdrThermalComplete(Irp, STATUS_NO_SUCH_DEVICE, 0);
        IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
    }
    if (Extension->Registers != NULL)
    {
        MmUnmapIoSpace(Extension->Registers, DDRTHERMAL_LENGTH);
        Extension->Registers = NULL;
    }
}

static NTSTATUS
DdrThermalAccess(
    _In_z_ PCSTR Compatible,
    _In_ ULONG Offset,
    _In_ ULONG SetBits,
    _Out_ PULONG Value)
{
    FDT_DRIVER_TREE Tree;
    PUCHAR Registers;
    PULONG Register;
    ULONG Length;
    NTSTATUS Status;

    PAGED_CODE();
    *Value = 0;
    Status = FdtDriverOpenByCompatible(Compatible, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    Registers = FdtDriverMapReg(&Tree, Tree.Node, 0, NULL, &Length);
    if (Registers == NULL)
    {
        FdtDriverClose(&Tree);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Length >= Offset + sizeof(ULONG))
    {
        Register = (PULONG)(Registers + Offset);
        *Value = READ_REGISTER_ULONG(Register);
        if ((*Value & SetBits) != SetBits)
            WRITE_REGISTER_ULONG(Register, *Value | SetBits);
    }
    else
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Tree.Io->Unmap(Registers, Length);
    FdtDriverClose(&Tree);
    return Status;
}

static NTSTATUS
DdrThermalPrepareSc2(
    _In_ PFDT_DRIVER_TREE Tree,
    _Out_ PULONG Trim)
{
    PULONG Register;
    ULONG Length;

    PAGED_CODE();
    *Trim = 0;
    Register = (PULONG)FdtDriverMapReg(Tree, Tree->Node, DDRTHERMAL_SC2_TRIM_REGION, NULL, &Length);
    if (Register == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (Length >= sizeof(ULONG))
        *Trim = READ_REGISTER_ULONG(Register);
    Tree->Io->Unmap(Register, Length);
    return MesonSc2EnableClock(Tree, Tree->Node, 0);
}

static NTSTATUS
DdrThermalPrepare(
    _Inout_ PDDRTHERMAL_EXTENSION Extension)
{
    FDT_DRIVER_TREE Tree;
    const VOID *List;
    ULONG Length, Clock;
    NTSTATUS Status;

    PAGED_CODE();
    Status = FdtDriverOpen(Extension->Pdo, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    List = FdtGetProperty(&Tree.Fdt, Tree.Node, "compatible", &Length);
    if (List != NULL && FdtStringListContains(List, Length, "amlogic,sc2-ddr-thermal"))
    {
        Extension->CriticalTenths = DDRTHERMAL_SC2_CRITICAL;
        Status = DdrThermalPrepareSc2(&Tree, &Extension->Trim);
        FdtDriverClose(&Tree);
        return Status;
    }
    FdtDriverClose(&Tree);

    Extension->CriticalTenths = DDRTHERMAL_CRITICAL_TENTHS;
    Status = DdrThermalAccess("amlogic,meson-gx-ao-secure", DDRTHERMAL_TRIM, 0, &Extension->Trim);
    if (!NT_SUCCESS(Status))
        return Status;
    return DdrThermalAccess("amlogic,meson-gx-hhi-sysctrl", HHI_TS_CLK_CNTL, HHI_TS_CLK_ENABLE, &Clock);
}

static NTSTATUS
DdrThermalStart(
    _In_ PDDRTHERMAL_EXTENSION Extension,
    _In_opt_ PCM_RESOURCE_LIST Resources)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor, Memory = NULL;
    LARGE_INTEGER DueTime;
    PULONG Config;
    LARGE_INTEGER Delay;
    ULONG Index;
    KIRQL OldIrql;
    NTSTATUS Status;

    PAGED_CODE();
    ASSERT(Extension->Registers == NULL && !Extension->Started);
    if (Resources == NULL || Resources->Count == 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (Index = 0; Index < Resources->List[0].PartialResourceList.Count && Memory == NULL; Index++)
    {
        Descriptor = &Resources->List[0].PartialResourceList.PartialDescriptors[Index];
        if (Descriptor->Type == CmResourceTypeMemory && Descriptor->u.Memory.Length >= DDRTHERMAL_LENGTH)
            Memory = Descriptor;
    }
    if (Memory == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Status = DdrThermalPrepare(Extension);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!(Extension->Trim & TSENSOR_TRIM_CALIBRATED))
    {
        DPRINT1("DDRTHERMAL: the sensor is not calibrated (0x%08lx)\n", Extension->Trim);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Extension->Registers = MmMapIoSpace(Memory->u.Memory.Start, DDRTHERMAL_LENGTH, MmNonCached);
    if (Extension->Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Config = (PULONG)(Extension->Registers + DDRTHERMAL_CONFIG);
    WRITE_REGISTER_ULONG(Config, READ_REGISTER_ULONG(Config) | DDRTHERMAL_CONFIG_ENABLE);

    Delay.QuadPart = -10000LL * DDRTHERMAL_SETTLE_MS;
    for (Index = 0; Index < DDRTHERMAL_SETTLE_ATTEMPTS; Index++)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        if (DdrThermalRead(Extension, &Extension->Tenths))
            break;
    }
    if (Index == DDRTHERMAL_SETTLE_ATTEMPTS)
    {
        DPRINT1("DDRTHERMAL: the sensor gives no valid temperature\n");
        DdrThermalStop(Extension);
        return STATUS_DEVICE_NOT_READY;
    }
    Extension->ReportedTenths = Extension->Tenths;

    Status = IoRegisterDeviceInterface(Extension->Pdo, &GUID_DEVICE_THERMAL_ZONE, NULL, &Extension->InterfaceName);
    if (!NT_SUCCESS(Status))
    {
        RtlInitUnicodeString(&Extension->InterfaceName, NULL);
        DdrThermalStop(Extension);
        return Status;
    }

    KeAcquireSpinLock(&Extension->Lock, &OldIrql);
    Extension->Started = TRUE;
    DueTime.QuadPart = -10000LL * DDRTHERMAL_PERIOD_MS;
    KeSetTimer(&Extension->Timer, DueTime, &Extension->Dpc);
    KeReleaseSpinLock(&Extension->Lock, OldIrql);

    Status = IoSetDeviceInterfaceState(&Extension->InterfaceName, TRUE);
    if (!NT_SUCCESS(Status))
        DdrThermalStop(Extension);
    return Status;
}

static NTSTATUS
DdrThermalQuery(
    _In_ PDDRTHERMAL_EXTENSION Extension,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    if (Stack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(THERMAL_INFORMATION))
        return DdrThermalComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);
    if (Stack->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG))
        return DdrThermalAnswer(Extension, Irp);

    /* The queue marks every query pending, also one it refuses, so all of them return STATUS_PENDING */
    Status = IoCsqInsertIrpEx(&Extension->Csq, Irp, NULL, NULL);
    if (!NT_SUCCESS(Status))
    {
        if (Status == STATUS_RETRY)
            DdrThermalAnswer(Extension, Irp);
        else
            DdrThermalComplete(Irp, Status, 0);
        IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
    }
    return STATUS_PENDING;
}

static NTSTATUS
NTAPI
DdrThermalDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PDDRTHERMAL_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    BOOLEAN Started;
    KIRQL OldIrql;
    NTSTATUS Status;

    Status = IoAcquireRemoveLock(&Extension->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return DdrThermalComplete(Irp, Status, 0);

    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_THERMAL_QUERY_INFORMATION:
            Status = DdrThermalQuery(Extension, Irp);
            if (Status == STATUS_PENDING)
                return Status;
            break;

        case IOCTL_THERMAL_READ_TEMPERATURE:
            if (Stack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(ULONG))
            {
                Status = DdrThermalComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);
                break;
            }
            KeAcquireSpinLock(&Extension->Lock, &OldIrql);
            Started = Extension->Started;
            *(PULONG)Irp->AssociatedIrp.SystemBuffer = DDRTHERMAL_KELVIN(Extension->Tenths);
            KeReleaseSpinLock(&Extension->Lock, OldIrql);
            Status = Started ? DdrThermalComplete(Irp, STATUS_SUCCESS, sizeof(ULONG))
                             : DdrThermalComplete(Irp, STATUS_DEVICE_NOT_READY, 0);
            break;

        default:
            Status = DdrThermalComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
            break;
    }
    IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
    return Status;
}

static NTSTATUS
NTAPI
DdrThermalCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return DdrThermalComplete(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS
NTAPI
DdrThermalPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PDDRTHERMAL_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    PAGED_CODE();
    Status = IoAcquireRemoveLock(&Extension->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return DdrThermalComplete(Irp, Status, 0);

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status))
                Status = DdrThermalStart(Extension, Stack->Parameters.StartDevice.AllocatedResourcesTranslated);
            IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
            return DdrThermalComplete(Irp, Status, 0);

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            DdrThermalStop(Extension);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            DdrThermalStop(Extension);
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
DdrThermalPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PDDRTHERMAL_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS
NTAPI
DdrThermalPassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PDDRTHERMAL_EXTENSION Extension = DeviceObject->DeviceExtension;

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS
NTAPI
DdrThermalAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDDRTHERMAL_EXTENSION Extension;
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    PAGED_CODE();
    Status = IoCreateDevice(DriverObject, sizeof(DDRTHERMAL_EXTENSION), NULL, FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    Extension = DeviceObject->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    IoInitializeRemoveLock(&Extension->RemoveLock, 'hTsM', 0, 0);
    Extension->Pdo = PhysicalDeviceObject;
    Extension->Stamp = 1;
    KeInitializeSpinLock(&Extension->Lock);
    InitializeListHead(&Extension->Queries);
    KeInitializeTimer(&Extension->Timer);
    KeInitializeDpc(&Extension->Dpc, DdrThermalDpc, Extension);
    Status = IoCsqInitializeEx(&Extension->Csq, DdrThermalInsertQuery, DdrThermalRemoveQuery, DdrThermalPeekQuery,
                               DdrThermalAcquireQueries, DdrThermalReleaseQueries, DdrThermalCancelQuery);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(DeviceObject);
        return Status;
    }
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
DdrThermalUnload(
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

    DriverObject->DriverExtension->AddDevice = DdrThermalAddDevice;
    DriverObject->DriverUnload = DdrThermalUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = DdrThermalCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = DdrThermalCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DdrThermalDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = DdrThermalPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = DdrThermalPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = DdrThermalPassThrough;
    return STATUS_SUCCESS;
}
