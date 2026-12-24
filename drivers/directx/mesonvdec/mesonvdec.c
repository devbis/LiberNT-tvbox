/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Plug and Play binding, interrupts and device control
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "mesonvdec.h"

static UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\MesonVdec");
static UNICODE_STRING LinkName = RTL_CONSTANT_STRING(L"\\DosDevices\\MesonVdec");

static BOOLEAN
NTAPI
MvdecVdecInterrupt(
    _In_ PKINTERRUPT Interrupt,
    _In_opt_ PVOID Context)
{
    PMVDEC_DEVICE Device = Context;

    UNREFERENCED_PARAMETER(Interrupt);
    if (!Device->Powered)
        return TRUE;
    MvdecWrite(&Device->Dos, DOS_MBOX1_CLEAR, 1);
    InterlockedIncrement(&Device->VdecInterrupts);
    KeInsertQueueDpc(&Device->Dpc, NULL, NULL);
    return TRUE;
}

static BOOLEAN
NTAPI
MvdecParserInterrupt(
    _In_ PKINTERRUPT Interrupt,
    _In_opt_ PVOID Context)
{
    PMVDEC_DEVICE Device = Context;
    ULONG Status;

    UNREFERENCED_PARAMETER(Interrupt);
    if (!Device->Powered)
        return TRUE;
    Status = MvdecRead(&Device->Parser, PARSER_INT_STATUS);
    MvdecWrite(&Device->Parser, PARSER_INT_STATUS, Status);
    InterlockedIncrement(&Device->ParserInterrupts);
    if (Status & PARSER_INT_CODE_FOUND)
    {
        MvdecWrite(&Device->Parser, PARSER_FIFO_READ, 0);
        MvdecWrite(&Device->Parser, PARSER_FIFO_WRITE, 0);
        InterlockedExchange(&Device->ParserDone, 1);
        KeInsertQueueDpc(&Device->Dpc, NULL, NULL);
    }
    return TRUE;
}

static VOID
NTAPI
MvdecDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    PMVDEC_DEVICE Device = Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);
    KeSetEvent(&Device->Event, IO_VIDEO_INCREMENT, FALSE);
}

static VOID
MvdecLock(
    _Inout_ PMVDEC_DEVICE Device)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    KeWaitForSingleObject(&Device->Mutex, Executive, KernelMode, FALSE, NULL);
}

static VOID
MvdecUnlock(
    _Inout_ PMVDEC_DEVICE Device)
{
    KeReleaseMutex(&Device->Mutex, FALSE);
}

static VOID
MvdecUnmap(
    _In_ PMVDEC_DEVICE Device,
    _Inout_ PMVDEC_REGION Region)
{
    if (Region->Base != NULL)
        Device->Io->Unmap(Region->Base, Region->Length);
    Region->Base = NULL;
    Region->Length = 0;
}

static BOOLEAN
MvdecMap(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index,
    _In_ ULONG MinimumLength,
    _Out_ PMVDEC_REGION Region)
{
    if (Node == FDT_NO_NODE)
        return FALSE;
    Region->Base = FdtDriverMapReg(Tree, Node, Index, NULL, &Region->Length);
    return Region->Base != NULL && Region->Length >= MinimumLength;
}

static ULONG
MvdecFindInterrupt(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_z_ PCSTR Name)
{
    ULONG Length, Offset = 0, Index;
    const CHAR *Names = FdtGetProperty(&Tree->Fdt, Tree->Node, "interrupt-names", &Length);

    if (Names == NULL || Length == 0 || Names[Length - 1] != ANSI_NULL)
        return MAXULONG;
    for (Index = 0; Offset < Length; Index++)
    {
        if (strcmp(Names + Offset, Name) == 0)
            return Index;
        Offset += (ULONG)strlen(Names + Offset) + 1;
    }
    return MAXULONG;
}

static ULONG
MvdecFindReference(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_z_ PCSTR Property,
    _Out_opt_ PULONG Argument)
{
    ULONG Length;
    ULONGLONG Handle, Value;
    const VOID *Cells = FdtGetProperty(&Tree->Fdt, Tree->Node, Property, &Length);

    if (Cells == NULL || !FdtReadCells(Cells, Length, 0, 1, &Handle))
        return FDT_NO_NODE;
    if (Argument != NULL)
    {
        if (!FdtReadCells(Cells, Length, 1, 1, &Value))
            return FDT_NO_NODE;
        *Argument = (ULONG)Value;
    }
    return FdtDriverFindPhandle(Tree, (ULONG)Handle);
}

static NTSTATUS
MvdecMapHardware(
    _Inout_ PMVDEC_DEVICE Device)
{
    FDT_DRIVER_TREE Tree;
    ULONG Clock, Reset, ResetId = 0;
    BOOLEAN Mapped;
    NTSTATUS Status;

    Status = FdtDriverOpen(Device->Physical, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    Device->Io = Tree.Io;
    Clock = MvdecFindReference(&Tree, "clocks", NULL);
    if (Clock != FDT_NO_NODE)
        Clock = FdtDriverFindParentNode(&Tree, Clock);
    Reset = MvdecFindReference(&Tree, "resets", &ResetId);

    Mapped = MvdecMap(&Tree, Tree.Node, 0, DOS_LENGTH, &Device->Dos) &&
             MvdecMap(&Tree, Tree.Node, 1, PARSER_LENGTH, &Device->Parser) &&
             MvdecMap(&Tree, MvdecFindReference(&Tree, "amlogic,ao-sysctrl", NULL), 0,
                      AO_POWER_ISO0 + sizeof(ULONG), &Device->Ao) &&
             MvdecMap(&Tree, MvdecFindReference(&Tree, "amlogic,canvas", NULL), 0,
                      CANVAS_ADDRESS + sizeof(ULONG), &Device->Canvas) &&
             MvdecMap(&Tree, Clock, 0, HHI_VDEC_CLOCK + sizeof(ULONG), &Device->Hhi) &&
             MvdecMap(&Tree, Reset, 0, (ResetId / 32 + 1) * sizeof(ULONG), &Device->Reset);
    Device->ParserResetOffset = ResetId / 32 * sizeof(ULONG);
    Device->ParserResetBit = 1UL << (ResetId % 32);
    Device->VdecInterruptIndex = MvdecFindInterrupt(&Tree, "vdec");
    Device->ParserInterruptIndex = MvdecFindInterrupt(&Tree, "esparser");
    FdtDriverClose(&Tree);

    if (!Mapped || Device->VdecInterruptIndex == MAXULONG || Device->ParserInterruptIndex == MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static PCM_PARTIAL_RESOURCE_DESCRIPTOR
MvdecInterruptResource(
    _In_opt_ PCM_RESOURCE_LIST Resources,
    _In_ ULONG Wanted)
{
    PCM_PARTIAL_RESOURCE_LIST List;
    ULONG Index, Found = 0;

    if (Resources == NULL || Resources->Count == 0)
        return NULL;
    List = &Resources->List[0].PartialResourceList;
    for (Index = 0; Index < List->Count; Index++)
    {
        if (List->PartialDescriptors[Index].Type != CmResourceTypeInterrupt)
            continue;
        if (Found++ == Wanted)
            return &List->PartialDescriptors[Index];
    }
    return NULL;
}

static NTSTATUS
MvdecConnectInterrupts(
    _Inout_ PMVDEC_DEVICE Device,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Vdec = MvdecInterruptResource(Translated, Device->VdecInterruptIndex);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Parser = MvdecInterruptResource(Translated, Device->ParserInterruptIndex);
    KIRQL Synchronize;
    NTSTATUS Status;

    if (Vdec == NULL || Parser == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Synchronize = (KIRQL)max(Vdec->u.Interrupt.Level, Parser->u.Interrupt.Level);
    Status = IoConnectInterrupt(&Device->VdecInterrupt, MvdecVdecInterrupt, Device, &Device->InterruptLock,
                                Vdec->u.Interrupt.Vector, (KIRQL)Vdec->u.Interrupt.Level, Synchronize, Latched, FALSE,
                                Vdec->u.Interrupt.Affinity, FALSE);
    if (!NT_SUCCESS(Status))
    {
        Device->VdecInterrupt = NULL;
        return Status;
    }
    Status = IoConnectInterrupt(&Device->ParserInterrupt, MvdecParserInterrupt, Device, &Device->InterruptLock,
                                Parser->u.Interrupt.Vector, (KIRQL)Parser->u.Interrupt.Level, Synchronize, Latched,
                                FALSE, Parser->u.Interrupt.Affinity, FALSE);
    if (!NT_SUCCESS(Status))
        Device->ParserInterrupt = NULL;
    return Status;
}

static VOID
MvdecReleaseHardware(
    _Inout_ PMVDEC_DEVICE Device)
{
    MvdecLock(Device);
    Device->HardwareReady = FALSE;
    if (Device->Session.Owner != NULL)
        MvdecSessionStop(Device);
    MvdecUnlock(Device);

    if (Device->LinkCreated)
        IoDeleteSymbolicLink(&LinkName);
    Device->LinkCreated = FALSE;
    if (Device->ParserInterrupt != NULL)
        IoDisconnectInterrupt(Device->ParserInterrupt);
    if (Device->VdecInterrupt != NULL)
        IoDisconnectInterrupt(Device->VdecInterrupt);
    Device->ParserInterrupt = NULL;
    Device->VdecInterrupt = NULL;
    KeRemoveQueueDpc(&Device->Dpc);
    KeFlushQueuedDpcs();
    MvdecUnmap(Device, &Device->Dos);
    MvdecUnmap(Device, &Device->Parser);
    MvdecUnmap(Device, &Device->Ao);
    MvdecUnmap(Device, &Device->Hhi);
    MvdecUnmap(Device, &Device->Reset);
    MvdecUnmap(Device, &Device->Canvas);
}

static NTSTATUS
MvdecStartHardware(
    _Inout_ PMVDEC_DEVICE Device,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    NTSTATUS Status;

    ASSERT(!Device->HardwareReady);
    Status = MvdecMapHardware(Device);
    if (NT_SUCCESS(Status))
        Status = MvdecConnectInterrupts(Device, Translated);
    if (NT_SUCCESS(Status))
    {
        Status = IoCreateSymbolicLink(&LinkName, &DeviceName);
        Device->LinkCreated = NT_SUCCESS(Status);
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MESONVDEC: device start failed 0x%08lx\n", Status);
        MvdecReleaseHardware(Device);
        return Status;
    }
    MvdecLock(Device);
    Device->HardwareReady = TRUE;
    MvdecUnlock(Device);
    return STATUS_SUCCESS;
}

static NTSTATUS
MvdecComplete(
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
NTAPI
MvdecCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return MvdecComplete(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS
NTAPI
MvdecCleanup(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMVDEC_DEVICE Device = DeviceObject->DeviceExtension;
    PFILE_OBJECT File = IoGetCurrentIrpStackLocation(Irp)->FileObject;

    MvdecLock(Device);
    if (Device->Session.Owner == File)
        MvdecSessionStop(Device);
    MvdecUnlock(Device);
    return MvdecComplete(Irp, STATUS_SUCCESS, 0);
}

static NTSTATUS
MvdecControlLocked(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION Stack,
    _Out_ PULONG Information)
{
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    ULONG InputLength = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutputLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG Code = Stack->Parameters.DeviceIoControl.IoControlCode;
    PVOID Direct = NULL;

    *Information = 0;
    if (!Device->HardwareReady)
        return STATUS_DEVICE_NOT_READY;

    if (Code == IOCTL_MVDEC_START)
    {
        if (InputLength < sizeof(MVDEC_START_IN))
            return STATUS_BUFFER_TOO_SMALL;
        if (((MVDEC_START_IN *)Buffer)->Codec != MVDEC_CODEC_H264)
            return STATUS_NOT_SUPPORTED;
        if (Device->Session.Owner != NULL)
            return STATUS_DEVICE_BUSY;
        return MvdecSessionStart(Device, Stack->FileObject);
    }
    if (Code == IOCTL_MVDEC_QUERY)
    {
        if (OutputLength < sizeof(MVDEC_QUERY_OUT))
            return STATUS_BUFFER_TOO_SMALL;
        MvdecSessionQuery(Device, Buffer);
        *Information = sizeof(MVDEC_QUERY_OUT);
        return STATUS_SUCCESS;
    }

    if (Device->Session.Owner != Stack->FileObject)
        return STATUS_INVALID_DEVICE_STATE;
    if (Code == IOCTL_MVDEC_RESTART)
        return MvdecSessionRestart(Device);
    if (!Device->Session.Running)
        return STATUS_INVALID_DEVICE_STATE;

    if (Code == IOCTL_MVDEC_QUEUE || Code == IOCTL_MVDEC_COPY_FRAME)
    {
        if (OutputLength == 0 || Irp->MdlAddress == NULL)
            return STATUS_INVALID_PARAMETER;
        Direct = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
        if (Direct == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    switch (Code)
    {
        case IOCTL_MVDEC_QUEUE:
        {
            ULONG Offset;
            NTSTATUS Status;

            Status = MvdecSessionQueue(Device, Direct, OutputLength, &Offset);
            *Information = NT_SUCCESS(Status) ? Offset : 0;
            return Status;
        }

        case IOCTL_MVDEC_COPY_FRAME:
            return MvdecSessionCopyFrame(Device, Direct, OutputLength, Information);

        case IOCTL_MVDEC_DRAIN:
            return MvdecSessionDrain(Device);

        case IOCTL_MVDEC_WAIT:
        {
            ULONG Timeout;

            if (InputLength < sizeof(MVDEC_WAIT_IN) || OutputLength < sizeof(MVDEC_WAIT_OUT))
                return STATUS_BUFFER_TOO_SMALL;
            Timeout = ((MVDEC_WAIT_IN *)Buffer)->TimeoutMs;
            *Information = sizeof(MVDEC_WAIT_OUT);
            return MvdecSessionWait(Device, Timeout, Buffer);
        }
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS
NTAPI
MvdecControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMVDEC_DEVICE Device = DeviceObject->DeviceExtension;
    ULONG Information;
    NTSTATUS Status;

    MvdecLock(Device);
    Status = MvdecControlLocked(Device, Irp, IoGetCurrentIrpStackLocation(Irp), &Information);
    MvdecUnlock(Device);
    return MvdecComplete(Irp, Status, Information);
}

static NTSTATUS
NTAPI
MvdecPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMVDEC_DEVICE Device = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            if (!IoForwardIrpSynchronously(Device->Lower, Irp))
                Status = STATUS_UNSUCCESSFUL;
            else
                Status = Irp->IoStatus.Status;
            if (NT_SUCCESS(Status))
            {
                Status = MvdecStartHardware(Device,
                                            Stack->Parameters.StartDevice.AllocatedResourcesTranslated);
            }
            return MvdecComplete(Irp, Status, 0);

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            MvdecReleaseHardware(Device);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
        {
            PDEVICE_OBJECT Lower = Device->Lower;

            MvdecReleaseHardware(Device);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(Lower, Irp);
            IoDetachDevice(Lower);
            IoDeleteDevice(DeviceObject);
            return Status;
        }

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
NTAPI
MvdecPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMVDEC_DEVICE Device = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
NTAPI
MvdecForward(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PMVDEC_DEVICE Device = DeviceObject->DeviceExtension;

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
NTAPI
MvdecAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT DeviceObject;
    PMVDEC_DEVICE Device;
    NTSTATUS Status;

    Status = IoCreateDevice(DriverObject, sizeof(MVDEC_DEVICE), &DeviceName, FILE_DEVICE_MVDEC,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;
    Device = DeviceObject->DeviceExtension;
    RtlZeroMemory(Device, sizeof(*Device));
    Device->Self = DeviceObject;
    Device->Physical = PhysicalDeviceObject;
    KeInitializeSpinLock(&Device->InterruptLock);
    KeInitializeDpc(&Device->Dpc, MvdecDpc, Device);
    KeInitializeEvent(&Device->Event, SynchronizationEvent, FALSE);
    KeInitializeMutex(&Device->Mutex, 0);
    Status = IoAttachDeviceToDeviceStackSafe(DeviceObject, PhysicalDeviceObject, &Device->Lower);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(DeviceObject);
        return Status;
    }
    DeviceObject->Flags |= DO_POWER_PAGABLE;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID
NTAPI
MvdecUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    ASSERT(DriverObject->DeviceObject == NULL);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    ULONG Index;

    UNREFERENCED_PARAMETER(RegistryPath);
    for (Index = 0; Index <= IRP_MJ_MAXIMUM_FUNCTION; Index++)
        DriverObject->MajorFunction[Index] = MvdecForward;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = MvdecCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = MvdecCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = MvdecCleanup;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = MvdecControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = MvdecPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = MvdecPower;
    DriverObject->DriverExtension->AddDevice = MvdecAddDevice;
    DriverObject->DriverUnload = MvdecUnload;
    return STATUS_SUCCESS;
}
