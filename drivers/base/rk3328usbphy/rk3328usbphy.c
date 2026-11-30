/*
 * PROJECT:     LiberNT RK3328/RK3318 USB 2.0 PHY filter
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Enables the RK3328 host clock and USB2 PHY for generic EHCI/OHCI
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include "rk3328usbphy_prepare.h"

#define NDEBUG
#include <debug.h>

typedef struct _RK3328USBPHY_DEVICE
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Lower;
    PDEVICE_OBJECT PhysicalDevice;
} RK3328USBPHY_DEVICE, *PRK3328USBPHY_DEVICE;
static NTSTATUS
NTAPI
Rk3328UsbPhyPnp(_In_ PDEVICE_OBJECT DeviceObject,
                _Inout_ PIRP Irp)
{
    PRK3328USBPHY_DEVICE Device = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

    if (Stack->MinorFunction == IRP_MN_START_DEVICE)
    {
        NTSTATUS Status;

        DPRINT1("RK3328USBPHY: START_DEVICE for PDO %p\n",
                Device->PhysicalDevice);
        Status = Rk3328UsbPhyPrepare(Device->PhysicalDevice);

        DPRINT1("RK3328USBPHY: START_DEVICE preparation returned 0x%08lx\n",
                Status);

        if (!NT_SUCCESS(Status))
        {
            Irp->IoStatus.Status = Status;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;
        }
    }
    else if (Stack->MinorFunction == IRP_MN_REMOVE_DEVICE)
    {
        PDEVICE_OBJECT Lower = Device->Lower;
        PDEVICE_OBJECT Self = Device->Self;
        NTSTATUS Status;

        IoSkipCurrentIrpStackLocation(Irp);
        Status = IoCallDriver(Lower, Irp);
        IoDetachDevice(Lower);
        IoDeleteDevice(Self);
        return Status;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
NTAPI
Rk3328UsbPhyPass(_In_ PDEVICE_OBJECT DeviceObject,
                 _Inout_ PIRP Irp)
{
    PRK3328USBPHY_DEVICE Device = DeviceObject->DeviceExtension;

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
NTAPI
Rk3328UsbPhyPower(_In_ PDEVICE_OBJECT DeviceObject,
                  _Inout_ PIRP Irp)
{
    PRK3328USBPHY_DEVICE Device = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
NTAPI
Rk3328UsbPhyAddDevice(_In_ PDRIVER_OBJECT DriverObject,
                      _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT DeviceObject;
    PRK3328USBPHY_DEVICE Device;
    NTSTATUS Status;

    Status = IoCreateDevice(DriverObject, sizeof(*Device), NULL,
                            FILE_DEVICE_CONTROLLER, FILE_DEVICE_SECURE_OPEN, FALSE,
                            &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RK3328USBPHY: IoCreateDevice failed 0x%08lx\n", Status);
        return Status;
    }

    Device = DeviceObject->DeviceExtension;
    RtlZeroMemory(Device, sizeof(*Device));
    Device->Self = DeviceObject;
    Device->PhysicalDevice = PhysicalDeviceObject;
    Status = IoAttachDeviceToDeviceStackSafe(DeviceObject, PhysicalDeviceObject, &Device->Lower);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RK3328USBPHY: IoAttachDeviceToDeviceStackSafe failed 0x%08lx\n",
                Status);
        IoDeleteDevice(DeviceObject);
        return Status;
    }

    DeviceObject->Flags |= Device->Lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE);
    DeviceObject->DeviceType = Device->Lower->DeviceType;
    DeviceObject->Characteristics = Device->Lower->Characteristics;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    DPRINT1("RK3328USBPHY: attached filter %p below PDO %p\n",
            DeviceObject, PhysicalDeviceObject);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DriverEntry(_In_ PDRIVER_OBJECT DriverObject,
            _In_ PUNICODE_STRING RegistryPath)
{
    ULONG Index;

    UNREFERENCED_PARAMETER(RegistryPath);
    DPRINT1("RK3328USBPHY: DriverEntry\n");
    for (Index = 0; Index <= IRP_MJ_MAXIMUM_FUNCTION; ++Index)
        DriverObject->MajorFunction[Index] = Rk3328UsbPhyPass;
    DriverObject->MajorFunction[IRP_MJ_PNP] = Rk3328UsbPhyPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = Rk3328UsbPhyPower;
    DriverObject->DriverExtension->AddDevice = Rk3328UsbPhyAddDevice;
    return STATUS_SUCCESS;
}
