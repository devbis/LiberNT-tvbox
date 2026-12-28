/*
 * PROJECT:     LiberNT Amlogic Meson random number generator driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Feeds the hardware random number generator of Amlogic SoCs to the kernel security driver
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <libernt/drivers/fdtdrv.h>

#include "health.h"

#define NDEBUG
#include <debug.h>

#define MESONRNG_WORDS              64
#define MESONRNG_WORD_INTERVAL_US   10
#define MESONRNG_PERIOD_SECONDS     300

#define MESONRNG_S4_CONFIG          0x00
#define MESONRNG_S4_START           (1UL << 31)
#define MESONRNG_S4_BUSY            (1UL << 0)
#define MESONRNG_S4_DATA            0x08
#define MESONRNG_S4_POLLS           100

#define HHI_GCLK_MPEG0              0x140
#define HHI_GCLK_MPEG0_RNG0         (1UL << 12)

typedef struct _MESONRNG_EXTENSION
{
    PDEVICE_OBJECT LowerDevice;
    IO_REMOVE_LOCK RemoveLock;
    FDT_DRIVER_TREE Tree;
    PULONG Register;
    ULONG Length;
    BOOLEAN S4;
    PKTHREAD Thread;
    KEVENT StopEvent;
} MESONRNG_EXTENSION, *PMESONRNG_EXTENSION;

DRIVER_INITIALIZE DriverEntry;

static NTSTATUS
MesonRngEnableClock(VOID)
{
    FDT_DRIVER_TREE Tree;
    PUCHAR Registers;
    PULONG Gate;
    ULONG Length;
    NTSTATUS Status;

    PAGED_CODE();
    Status = FdtDriverOpenByCompatible("amlogic,meson-gx-hhi-sysctrl", &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    Registers = FdtDriverMapReg(&Tree, Tree.Node, 0, NULL, &Length);
    if (Registers == NULL)
    {
        FdtDriverClose(&Tree);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Length >= HHI_GCLK_MPEG0 + sizeof(ULONG))
    {
        Gate = (PULONG)(Registers + HHI_GCLK_MPEG0);
        if (!(READ_REGISTER_ULONG(Gate) & HHI_GCLK_MPEG0_RNG0))
            WRITE_REGISTER_ULONG(Gate, READ_REGISTER_ULONG(Gate) | HHI_GCLK_MPEG0_RNG0);
    }
    else
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Tree.Io->Unmap(Registers, Length);
    FdtDriverClose(&Tree);
    return Status;
}

static BOOLEAN
MesonRngWaitClear(
    _In_ PULONG Register,
    _In_ ULONG Bit)
{
    ULONG Poll;

    PAGED_CODE();
    for (Poll = 0; Poll < MESONRNG_S4_POLLS; ++Poll)
    {
        if (!(READ_REGISTER_ULONG(Register) & Bit))
            return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static BOOLEAN
MesonRngReadWord(
    _In_ PMESONRNG_EXTENSION Extension,
    _Out_ PULONG Word)
{
    PULONG Config = Extension->Register + MESONRNG_S4_CONFIG / sizeof(ULONG);

    PAGED_CODE();
    *Word = 0;
    if (!Extension->S4)
    {
        *Word = READ_REGISTER_ULONG(Extension->Register);
        return TRUE;
    }
    WRITE_REGISTER_ULONG(Config, READ_REGISTER_ULONG(Config) | MESONRNG_S4_START);
    if (!MesonRngWaitClear(Config, MESONRNG_S4_START) || !MesonRngWaitClear(Config, MESONRNG_S4_BUSY))
        return FALSE;
    *Word = READ_REGISTER_ULONG(Extension->Register + MESONRNG_S4_DATA / sizeof(ULONG));
    return TRUE;
}

static NTSTATUS
MesonRngFeed(
    _In_ PMESONRNG_EXTENSION Extension)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\KsecDD");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;
    ULONG Words[MESONRNG_WORDS];
    HANDLE Handle;
    NTSTATUS Status;
    ULONG Index;

    PAGED_CODE();
    for (Index = 0; Index < MESONRNG_WORDS; Index++)
    {
        if (!MesonRngReadWord(Extension, &Words[Index]))
            return STATUS_IO_TIMEOUT;
        KeStallExecutionProcessor(MESONRNG_WORD_INTERVAL_US);
    }
    if (!MesonRngIsHealthy(Words, MESONRNG_WORDS))
        return STATUS_DEVICE_DATA_ERROR;

    InitializeObjectAttributes(&Attributes, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = ZwOpenFile(&Handle, FILE_WRITE_DATA | SYNCHRONIZE, &Attributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(Status))
    {
        Status = ZwWriteFile(Handle, NULL, NULL, NULL, &IoStatus, Words, sizeof(Words), NULL, NULL);
        ZwClose(Handle);
    }
    RtlSecureZeroMemory(Words, sizeof(Words));
    return Status;
}

static VOID
NTAPI
MesonRngThread(
    _In_ PVOID Context)
{
    PMESONRNG_EXTENSION Extension = Context;
    LARGE_INTEGER Period;
    NTSTATUS Status;

    PAGED_CODE();
    Period.QuadPart = -10000000LL * MESONRNG_PERIOD_SECONDS;
    do
    {
        Status = MesonRngFeed(Extension);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("MESONRNG: the generator is not used any more (0x%08lx)\n", Status);
            break;
        }
    } while (KeWaitForSingleObject(&Extension->StopEvent, Executive, KernelMode, FALSE, &Period) == STATUS_TIMEOUT);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID
MesonRngStop(
    _In_ PMESONRNG_EXTENSION Extension)
{
    PAGED_CODE();
    if (Extension->Thread != NULL)
    {
        KeSetEvent(&Extension->StopEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Extension->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Extension->Thread);
        Extension->Thread = NULL;
    }
    if (Extension->Register != NULL)
    {
        Extension->Tree.Io->Unmap(Extension->Register, Extension->Length);
        FdtDriverClose(&Extension->Tree);
        Extension->Register = NULL;
    }
}

static NTSTATUS
MesonRngStart(
    _In_ PMESONRNG_EXTENSION Extension)
{
    HANDLE Handle;
    NTSTATUS Status;

    PAGED_CODE();
    ASSERT(Extension->Register == NULL && Extension->Thread == NULL);
    /* FIXME: the HAL translates the address in the resources through one bus only, the generator is behind two */
    Status = FdtDriverOpenByCompatible("amlogic,meson-s4-rng", &Extension->Tree);
    Extension->S4 = NT_SUCCESS(Status);
    if (!Extension->S4)
    {
        Status = MesonRngEnableClock();
        if (NT_SUCCESS(Status))
            Status = FdtDriverOpenByCompatible("amlogic,meson-rng", &Extension->Tree);
    }
    if (!NT_SUCCESS(Status))
        return Status;
    Extension->Register = (PULONG)FdtDriverMapReg(&Extension->Tree, Extension->Tree.Node, 0, NULL, &Extension->Length);
    if (Extension->Register == NULL)
    {
        FdtDriverClose(&Extension->Tree);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Extension->Length < (Extension->S4 ? MESONRNG_S4_DATA : 0) + sizeof(ULONG))
    {
        MesonRngStop(Extension);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    KeClearEvent(&Extension->StopEvent);
    Status = PsCreateSystemThread(&Handle, THREAD_ALL_ACCESS, NULL, NULL, NULL, MesonRngThread, Extension);
    if (NT_SUCCESS(Status))
    {
        Status = ObReferenceObjectByHandle(Handle, SYNCHRONIZE, *PsThreadType, KernelMode,
                                           (PVOID *)&Extension->Thread, NULL);
        ASSERT(NT_SUCCESS(Status));
        ZwClose(Handle);
    }
    if (!NT_SUCCESS(Status))
        MesonRngStop(Extension);
    return Status;
}

static NTSTATUS
MesonRngComplete(
    _Inout_ PIRP Irp,
    _In_ NTSTATUS Status)
{
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS
NTAPI
MesonRngPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMESONRNG_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    PAGED_CODE();
    Status = IoAcquireRemoveLock(&Extension->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return MesonRngComplete(Irp, Status);

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status))
                Status = MesonRngStart(Extension);
            IoReleaseRemoveLock(&Extension->RemoveLock, Irp);
            return MesonRngComplete(Irp, Status);

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            MesonRngStop(Extension);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            MesonRngStop(Extension);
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
MesonRngPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMESONRNG_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS
NTAPI
MesonRngPassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMESONRNG_EXTENSION Extension = DeviceObject->DeviceExtension;

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS
NTAPI
MesonRngAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PMESONRNG_EXTENSION Extension;
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    PAGED_CODE();
    Status = IoCreateDevice(DriverObject, sizeof(MESONRNG_EXTENSION), NULL, FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    Extension = DeviceObject->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    IoInitializeRemoveLock(&Extension->RemoveLock, 'gRsM', 0, 0);
    KeInitializeEvent(&Extension->StopEvent, NotificationEvent, FALSE);
    Extension->LowerDevice = IoAttachDeviceToDeviceStack(DeviceObject, PhysicalDeviceObject);
    if (Extension->LowerDevice == NULL)
    {
        IoDeleteDevice(DeviceObject);
        return STATUS_NO_SUCH_DEVICE;
    }
    DeviceObject->Flags |= DO_POWER_PAGABLE;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID
NTAPI
MesonRngUnload(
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

    DriverObject->DriverExtension->AddDevice = MesonRngAddDevice;
    DriverObject->DriverUnload = MesonRngUnload;
    DriverObject->MajorFunction[IRP_MJ_PNP] = MesonRngPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = MesonRngPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = MesonRngPassThrough;
    return STATUS_SUCCESS;
}
