/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Opening a disk without buffering mounts RAW, which moves the file position after each transfer
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntoskrnl.h>
#undef PsGetCurrentThread
#define PsGetCurrentThread() NULL
#include "ntos/io/iomgr/iovolume.c"
#include <hostrt.h>

static DEVICE_OBJECT Raw;
static struct { DEVICE_OBJECT Device; EXTENDED_DEVOBJ_EXTENSION Extension; } Disk, Volume;
static struct { IRP Irp; IO_STACK_LOCATION Stack[2]; } Request;
static ULONG Mounts;
static UCHAR MountFlags;

KIRQL KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK SpinLock) { return PASSIVE_LEVEL; }
VOID KeReleaseSpinLock(PKSPIN_LOCK SpinLock, KIRQL NewIrql) { }
BOOLEAN NTAPI ExAcquireResourceSharedLite(PERESOURCE Resource, BOOLEAN Wait) { return TRUE; }
VOID FASTCALL ExReleaseResourceLite(PERESOURCE Resource) { }
NTSTATUS NTAPI KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout) { return STATUS_SUCCESS; }
LONG NTAPI KeSetEvent(PKEVENT Event, KPRIORITY Increment, BOOLEAN Wait) { return 0; }
VOID NTAPI KeInitializeEvent(PKEVENT Event, EVENT_TYPE Type, BOOLEAN State) { }
PDEVICE_OBJECT NTAPI IoGetAttachedDevice(PDEVICE_OBJECT DeviceObject) { return DeviceObject; }
LONG_PTR FASTCALL ObfReferenceObject(PVOID Object) { return 1; }
LONG_PTR FASTCALL ObfDereferenceObject(PVOID Object) { return 0; }
BOOLEAN NTAPI RawFsIsRawFileSystemDeviceObject(PDEVICE_OBJECT DeviceObject) { return DeviceObject == &Raw; }

PIRP NTAPI IoAllocateIrp(CCHAR StackSize, BOOLEAN ChargeQuota)
{
    RtlZeroMemory(&Request, sizeof(Request));
    Request.Irp.CurrentLocation = 2;
    Request.Irp.Tail.Overlay.CurrentStackLocation = &Request.Stack[1];
    return &Request.Irp;
}

NTSTATUS FASTCALL IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = &Request.Stack[0];

    HOST_CHECK(DeviceObject == &Raw && Stack->MinorFunction == IRP_MN_MOUNT_VOLUME);
    MountFlags = Stack->Flags;
    Stack->Parameters.MountVolume.Vpb->DeviceObject = &Volume.Device;
    ++Mounts;
    return STATUS_SUCCESS;
}

static PVPB Open(PVPB Vpb, ULONG CreateOptions, BOOLEAN DeleteOnly)
{
    UNICODE_STRING Name = { 0 };
    OPEN_PACKET Packet;
    NTSTATUS Status = STATUS_UNSUCCESSFUL;
    PVPB Result;

    RtlZeroMemory(&Packet, sizeof(Packet));
    RtlZeroMemory(Vpb, sizeof(*Vpb));
    Packet.CreateOptions = CreateOptions;
    Packet.DeleteOnly = DeleteOnly;
    Vpb->RealDevice = &Disk.Device;
    Disk.Device.Vpb = Vpb;
    Disk.Device.DeviceType = FILE_DEVICE_DISK;
    Mounts = 0;
    MountFlags = 0;
    Result = IopCheckVpbMounted(&Packet, &Disk.Device, &Name, &Status);
    HOST_CHECK(Status == STATUS_SUCCESS);
    return Result;
}

int main(void)
{
    static const ULONG Options[] = { 0, FILE_NO_INTERMEDIATE_BUFFERING, FILE_NO_INTERMEDIATE_BUFFERING | FILE_WRITE_THROUGH };
    VPB Vpb;
    ULONG Index;

    Volume.Device.DeviceObjectExtension = (PDEVOBJ_EXTENSION)&Volume.Extension;
    InitializeListHead(&IopDiskFileSystemQueueHead);
    InsertTailList(&IopDiskFileSystemQueueHead, &Raw.Queue.ListEntry);

    for (Index = 0; Index < RTL_NUMBER_OF(Options); ++Index)
    {
        HOST_CHECK_MSG(Open(&Vpb, Options[Index], FALSE) == &Vpb && Mounts == 1 && (Vpb.Flags & VPB_MOUNTED),
                       "create options 0x%x: %u mounts", (unsigned)Options[Index], (unsigned)Mounts);
        HOST_CHECK_MSG(MountFlags == SL_ALLOW_RAW_MOUNT, "create options 0x%x: mount flags %u", (unsigned)Options[Index], MountFlags);
    }
    HOST_CHECK(Open(&Vpb, 0, TRUE) == NULL && Mounts == 0);
    return HOST_CHECK_DONE();
}
