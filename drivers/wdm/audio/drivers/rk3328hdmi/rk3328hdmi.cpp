/*
 * PROJECT:         LiberNT Rockchip RK3328 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         Driver entry and PortCls adapter registration
 * COPYRIGHT:       Copyright 2026 Ahmed Arif <arif193@gmail.com>
 */

#include "private.h"

PVOID
__cdecl
operator new(size_t Size, POOL_TYPE PoolType, ULONG Tag)
{
    PVOID Allocation = ExAllocatePoolWithTag(PoolType, Size, Tag);
    if (Allocation)
        RtlZeroMemory(Allocation, Size);
    return Allocation;
}

void
__cdecl
operator delete(PVOID Allocation)
{
    if (Allocation)
        ExFreePool(Allocation);
}

void
__cdecl
operator delete(PVOID Allocation, UINT_PTR)
{
    if (Allocation)
        ExFreePool(Allocation);
}

static NTSTATUS
InstallSubdevice(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    PCWSTR Name,
    REFGUID PortClassId,
    PUNKNOWN Miniport,
    CRk3328HdmiAdapter *Adapter,
    PRESOURCELIST ResourceList,
    PUNKNOWN *PortUnknown)
{
    PPORT Port;
    NTSTATUS Status;

    Status = PcNewPort(&Port, PortClassId);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = Port->Init(DeviceObject, Irp, Miniport, static_cast<PUNKNOWN>(Adapter), ResourceList);
    if (NT_SUCCESS(Status))
        Status = PcRegisterSubdevice(DeviceObject, const_cast<PWSTR>(Name), Port);
    if (NT_SUCCESS(Status) && PortUnknown)
        Status = Port->QueryInterface(IID_IUnknown, reinterpret_cast<PVOID *>(PortUnknown));

    Port->Release();
    return Status;
}

static NTSTATUS
NTAPI
Rk3328HdmiStartDevice(PDEVICE_OBJECT DeviceObject, PIRP Irp, PRESOURCELIST ResourceList)
{
    PRK3328_HDMI_DEVICE_EXTENSION DeviceExtension;
    CRk3328HdmiAdapter *Adapter;
    PUNKNOWN TopologyMiniport = NULL;
    PUNKNOWN WaveMiniport = NULL;
    PUNKNOWN TopologyPort = NULL;
    PUNKNOWN WavePort = NULL;
    PDEVICE_OBJECT PhysicalDeviceObject = NULL;
    NTSTATUS Status;

    DbgPrintEx(101, 0, "RK3328HDMI: StartDevice\n");
    DeviceExtension = static_cast<PRK3328_HDMI_DEVICE_EXTENSION>(DeviceObject->DeviceExtension);
    Adapter = new (NonPagedPool, TAG_RK3328_HDMI) CRk3328HdmiAdapter();
    if (!Adapter)
        return STATUS_INSUFFICIENT_RESOURCES;
    Adapter->AddRef();

    Status = PcGetPhysicalDeviceObject(DeviceObject, &PhysicalDeviceObject);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Status = Adapter->Initialize(DeviceObject, PhysicalDeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(101, 0, "RK3328HDMI: Initialize failed 0x%08lx\n", Status);
        goto Cleanup;
    }

    Status = Rk3328HdmiCreateTopology(&TopologyMiniport, Adapter);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = InstallSubdevice(
        DeviceObject,
        Irp,
        L"Topology",
        CLSID_PortTopology,
        TopologyMiniport,
        Adapter,
        ResourceList,
        &TopologyPort);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Status = Rk3328HdmiCreateWaveCyclic(&WaveMiniport, Adapter);
    if (!NT_SUCCESS(Status))
        goto Cleanup;
    Status = InstallSubdevice(
        DeviceObject,
        Irp,
        L"Wave",
        CLSID_PortWaveCyclic,
        WaveMiniport,
        Adapter,
        ResourceList,
        &WavePort);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Status = PcRegisterPhysicalConnection(DeviceObject, WavePort, 1, TopologyPort, 0);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    DeviceExtension->Adapter = Adapter;

Cleanup:
    if (WavePort)
        WavePort->Release();
    if (TopologyPort)
        TopologyPort->Release();
    if (WaveMiniport)
        WaveMiniport->Release();
    if (TopologyMiniport)
        TopologyMiniport->Release();
    if (!NT_SUCCESS(Status))
    {
        Adapter->Shutdown();
        Adapter->Release();
    }
    DbgPrintEx(101, 0, "RK3328HDMI: StartDevice result 0x%08lx\n", Status);
    return Status;
}

static NTSTATUS
NTAPI
Rk3328HdmiAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT PhysicalDeviceObject)
{
    DbgPrintEx(101, 0, "RK3328HDMI: AddDevice\n");
    if (!DriverObject || !PhysicalDeviceObject)
        return STATUS_INVALID_PARAMETER;

    return PcAddAdapterDevice(
        DriverObject,
        PhysicalDeviceObject,
        Rk3328HdmiStartDevice,
        2,
        sizeof(RK3328_HDMI_DEVICE_EXTENSION));
}

static NTSTATUS
NTAPI
Rk3328HdmiPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

    if (Stack->MinorFunction == IRP_MN_STOP_DEVICE ||
        Stack->MinorFunction == IRP_MN_SURPRISE_REMOVAL ||
        Stack->MinorFunction == IRP_MN_REMOVE_DEVICE)
    {
        PRK3328_HDMI_DEVICE_EXTENSION DeviceExtension =
            static_cast<PRK3328_HDMI_DEVICE_EXTENSION>(DeviceObject->DeviceExtension);
        CRk3328HdmiAdapter *Adapter = DeviceExtension->Adapter;
        if (Adapter)
        {
            DeviceExtension->Adapter = NULL;
            Adapter->Shutdown();
            Adapter->Release();
        }
    }

    return PcDispatchIrp(DeviceObject, Irp);
}

static VOID
NTAPI
Rk3328HdmiUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

extern "C" DRIVER_INITIALIZE DriverEntry;

extern "C"
NTSTATUS
NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    DbgPrintEx(101, 0, "RK3328HDMI: DriverEntry\n");
    NTSTATUS Status = PcInitializeAdapterDriver(DriverObject, RegistryPath, Rk3328HdmiAddDevice);
    if (NT_SUCCESS(Status))
    {
        DriverObject->DriverUnload = Rk3328HdmiUnload;
        DriverObject->MajorFunction[IRP_MJ_PNP] = Rk3328HdmiPnp;
    }
    return Status;
}
