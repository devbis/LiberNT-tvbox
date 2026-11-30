/*
 * PROJECT:     LiberNT Broadcom Bluetooth UART transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     H4 packet transport and the BTHX radio child device
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "brcmbtuart.h"

#define NDEBUG
#include <debug.h>

static
PBRCMBT_PACKET
BrcmTakePacket(
    _In_ PBRCMBT_DEVICE Dev)
{
    PBRCMBT_PACKET Packet = NULL;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Dev->RxLock, &OldIrql);
    if (!IsListEmpty(&Dev->RxPackets))
    {
        Packet = CONTAINING_RECORD(RemoveHeadList(&Dev->RxPackets), BRCMBT_PACKET, Link);
        Dev->RxPacketCount--;
    }
    KeReleaseSpinLock(&Dev->RxLock, OldIrql);
    return Packet;
}

NTSTATUS
BrcmBtQueuePacket(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BTHX_HCI_PACKET_TYPE Type,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    PBRCMBT_PACKET Packet;
    KIRQL OldIrql;

    if (Length > BRCMBT_MAX_HCI_PACKET)
        return STATUS_INVALID_BUFFER_SIZE;
    Packet = ExAllocatePoolWithTag(NonPagedPool, FIELD_OFFSET(BRCMBT_PACKET, Data) + Length, BRCMBT_TAG);
    if (Packet == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Packet->Type = Type;
    Packet->Length = Length;
    RtlCopyMemory(Packet->Data, Data, Length);

    KeAcquireSpinLock(&Dev->RxLock, &OldIrql);
    if (Dev->RxPacketCount >= BRCMBT_RX_QUEUE_LIMIT)
    {
        KeReleaseSpinLock(&Dev->RxLock, OldIrql);
        ExFreePoolWithTag(Packet, BRCMBT_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    InsertTailList(&Dev->RxPackets, &Packet->Link);
    Dev->RxPacketCount++;
    KeReleaseSpinLock(&Dev->RxLock, OldIrql);
    BrcmBtDeliverPackets(Dev);
    return STATUS_SUCCESS;
}

VOID
BrcmBtFlushPackets(
    _In_ PBRCMBT_DEVICE Dev)
{
    PBRCMBT_PACKET Packet;

    while ((Packet = BrcmTakePacket(Dev)) != NULL)
        ExFreePoolWithTag(Packet, BRCMBT_TAG);
}

static
WDFQUEUE
BrcmReadQueueForType(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BTHX_HCI_PACKET_TYPE Type)
{
    return Type == HciPacketEvent ? Dev->EventQueue : Dev->AclQueue;
}

VOID
BrcmBtDeliverPackets(
    _In_ PBRCMBT_DEVICE Dev)
{
    for (;;)
    {
        PBRCMBT_PACKET Packet;
        WDFREQUEST Request;
        WDFMEMORY Memory;
        PBTHX_HCI_READ_WRITE_CONTEXT Context;
        size_t Size;

        Packet = BrcmTakePacket(Dev);
        if (Packet == NULL)
            return;
        if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(BrcmReadQueueForType(Dev, Packet->Type), &Request)))
        {
            KIRQL OldIrql;

            KeAcquireSpinLock(&Dev->RxLock, &OldIrql);
            InsertHeadList(&Dev->RxPackets, &Packet->Link);
            Dev->RxPacketCount++;
            KeReleaseSpinLock(&Dev->RxLock, OldIrql);
            return;
        }
        if (NT_SUCCESS(WdfRequestRetrieveOutputMemory(Request, &Memory)))
        {
            Context = WdfMemoryGetBuffer(Memory, &Size);
            if (Size >= FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + Packet->Length)
            {
                Context->DataLen = Packet->Length;
                Context->Type = Packet->Type;
                RtlCopyMemory(Context->Data, Packet->Data, Packet->Length);
                WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS,
                                                  FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + Packet->Length);
            }
            else
            {
                WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            }
        }
        else
        {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        }
        ExFreePoolWithTag(Packet, BRCMBT_TAG);
    }
}

NTSTATUS
BrcmBtReadHciPacket(
    _In_ PBRCMBT_DEVICE Dev,
    _Out_ PBRCMBT_PACKET *PacketResult,
    _In_ ULONG TimeoutMs)
{
    UCHAR Type, Header[4];
    ULONG HeaderLength, PayloadLength, Index;
    BTHX_HCI_PACKET_TYPE PacketType;
    PBRCMBT_PACKET Packet;
    NTSTATUS Status;

    *PacketResult = NULL;
    for (;;)
    {
        Status = BrcmBtUartReadByte(Dev, &Type, TimeoutMs);
        if (!NT_SUCCESS(Status))
            return Status;
        if (Type == BRCM_UART_HCI_EVENT)
        {
            PacketType = HciPacketEvent;
            HeaderLength = 2;
        }
        else if (Type == BRCM_UART_HCI_ACL)
        {
            PacketType = HciPacketAclData;
            HeaderLength = 4;
        }
        else
        {
            DPRINT1("BRCMBT: ignoring unsupported incoming H4 packet 0x%02x\n", Type);
            continue;
        }

        for (Index = 0; Index < HeaderLength; Index++)
        {
            Status = BrcmBtUartReadByte(Dev, &Header[Index], 5000);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        PayloadLength = PacketType == HciPacketEvent ? Header[1] : (ULONG)(Header[2] | ((ULONG)Header[3] << 8));
        if (PayloadLength > BRCMBT_MAX_ACL_IN || HeaderLength + PayloadLength > BRCMBT_MAX_HCI_PACKET)
            return STATUS_DEVICE_PROTOCOL_ERROR;

        Packet = ExAllocatePoolWithTag(NonPagedPool,
                                       FIELD_OFFSET(BRCMBT_PACKET, Data) + HeaderLength + PayloadLength,
                                       BRCMBT_TAG);
        if (Packet == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        Packet->Type = PacketType;
        Packet->Length = HeaderLength + PayloadLength;
        RtlCopyMemory(Packet->Data, Header, HeaderLength);
        for (Index = 0; Index < PayloadLength; Index++)
        {
            Status = BrcmBtUartReadByte(Dev, &Packet->Data[HeaderLength + Index], 5000);
            if (!NT_SUCCESS(Status))
            {
                ExFreePoolWithTag(Packet, BRCMBT_TAG);
                return Status;
            }
        }
        *PacketResult = Packet;
        return STATUS_SUCCESS;
    }
}

NTSTATUS
BrcmBtWriteHciPacket(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BTHX_HCI_PACKET_TYPE Type,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    PUCHAR Packet;
    ULONG H4Type;
    NTSTATUS Status;

    if (Data == NULL || Length == 0 || Length > BRCMBT_MAX_HCI_PACKET)
        return STATUS_INVALID_PARAMETER;
    if (Type == HciPacketCommand)
    {
        if (Length < 3 || Data[2] != Length - 3)
            return STATUS_INVALID_PARAMETER;
        H4Type = BRCM_UART_HCI_COMMAND;
    }
    else if (Type == HciPacketAclData)
    {
        if (Length < 4 || ((ULONG)Data[2] | ((ULONG)Data[3] << 8)) != Length - 4)
            return STATUS_INVALID_PARAMETER;
        H4Type = BRCM_UART_HCI_ACL;
    }
    else
    {
        return STATUS_INVALID_PARAMETER;
    }

    Packet = ExAllocatePoolWithTag(NonPagedPool, Length + 1, BRCMBT_TAG);
    if (Packet == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Packet[0] = (UCHAR)H4Type;
    RtlCopyMemory(Packet + 1, Data, Length);
    KeWaitForSingleObject(&Dev->WriteLock, Executive, KernelMode, FALSE, NULL);
    Status = BrcmBtUartWrite(Dev, Packet, Length + 1);
    KeReleaseMutex(&Dev->WriteLock, FALSE);
    ExFreePoolWithTag(Packet, BRCMBT_TAG);
    return Status;
}

static
VOID
NTAPI
BrcmBtEvtPdoIoctl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    PBRCMBT_DEVICE Dev = BrcmBtGetPdo(WdfIoQueueGetDevice(Queue))->Parent;
    WDFMEMORY Input, Output;
    PVOID InBuffer, OutBuffer;
    size_t InSize, OutSize;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode)
    {
        case IOCTL_BTHX_GET_VERSION:
            Status = WdfRequestRetrieveOutputMemory(Request, &Output);
            if (!NT_SUCCESS(Status))
                break;
            OutBuffer = WdfMemoryGetBuffer(Output, &OutSize);
            if (OutSize < sizeof(BTHX_VERSION))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            ((PBTHX_VERSION)OutBuffer)->Version = BTHX_DDI_VERSION_1;
            WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(BTHX_VERSION));
            return;

        case IOCTL_BTHX_SET_VERSION:
            Status = WdfRequestRetrieveInputMemory(Request, &Input);
            if (!NT_SUCCESS(Status))
                break;
            InBuffer = WdfMemoryGetBuffer(Input, &InSize);
            Status = InSize >= sizeof(BTHX_VERSION) && ((PBTHX_VERSION)InBuffer)->Version == BTHX_DDI_VERSION_1 ?
                     STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
            break;

        case IOCTL_BTHX_QUERY_CAPABILITIES:
            Status = WdfRequestRetrieveOutputMemory(Request, &Output);
            if (!NT_SUCCESS(Status))
                break;
            OutBuffer = WdfMemoryGetBuffer(Output, &OutSize);
            if (OutSize < sizeof(BTHX_CAPABILITIES))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            RtlZeroMemory(OutBuffer, sizeof(BTHX_CAPABILITIES));
            ((PBTHX_CAPABILITIES)OutBuffer)->MaxAclTransferInSize = BRCMBT_MAX_ACL_IN;
            ((PBTHX_CAPABILITIES)OutBuffer)->ScoSupport = ScoSupportNone;
            WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(BTHX_CAPABILITIES));
            return;

        case IOCTL_BTHX_WRITE_HCI:
        {
            PBTHX_HCI_READ_WRITE_CONTEXT Context;
            ULONG Written = 0;

            Status = WdfRequestRetrieveInputMemory(Request, &Input);
            if (!NT_SUCCESS(Status))
                break;
            Context = WdfMemoryGetBuffer(Input, &InSize);
            if (InSize < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) ||
                Context->DataLen > InSize - FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) ||
                (Context->Type != HciPacketCommand && Context->Type != HciPacketAclData))
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            if (!Dev->Ready)
            {
                Status = STATUS_DEVICE_NOT_READY;
                break;
            }
            Status = BrcmBtWriteHciPacket(Dev, Context->Type, Context->Data, Context->DataLen);
            if (NT_SUCCESS(Status))
            {
                Status = WdfRequestRetrieveOutputMemory(Request, &Output);
                if (NT_SUCCESS(Status))
                {
                    OutBuffer = WdfMemoryGetBuffer(Output, &OutSize);
                    if (OutSize >= sizeof(ULONG))
                    {
                        Written = Context->DataLen;
                        *(PULONG)OutBuffer = Written;
                        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
                        return;
                    }
                    Status = STATUS_BUFFER_TOO_SMALL;
                }
            }
            break;
        }

        case IOCTL_BTHX_READ_HCI:
        {
            UCHAR Type;

            Status = WdfRequestRetrieveInputMemory(Request, &Input);
            if (!NT_SUCCESS(Status))
                break;
            InBuffer = WdfMemoryGetBuffer(Input, &InSize);
            if (InSize < sizeof(UCHAR))
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            Type = *(PUCHAR)InBuffer;
            if (Type != HciPacketEvent && Type != HciPacketAclData)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            Status = WdfRequestForwardToIoQueue(Request, BrcmReadQueueForType(Dev, (BTHX_HCI_PACKET_TYPE)Type));
            if (NT_SUCCESS(Status))
                return;
            break;
        }

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }
    WdfRequestComplete(Request, Status);
}

NTSTATUS
BrcmBtCreatePdo(
    _In_ PBRCMBT_DEVICE Dev)
{
    DECLARE_CONST_UNICODE_STRING(HardwareId, BRCMBT_PDO_ID);
    DECLARE_CONST_UNICODE_STRING(CompatibleId, BRCMBT_PDO_COMPATIBLE_ID);
    DECLARE_CONST_UNICODE_STRING(InstanceId, L"00");
    DECLARE_CONST_UNICODE_STRING(Description, L"Broadcom AP6335i Bluetooth Radio");
    WDF_IO_QUEUE_CONFIG QueueConfig;
    WDF_OBJECT_ATTRIBUTES Attributes;
    WDF_DEVICE_PNP_CAPABILITIES Capabilities;
    PWDFDEVICE_INIT Init;
    WDFDEVICE Child;
    NTSTATUS Status;

    Init = WdfPdoInitAllocate(Dev->Device);
    if (Init == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetDeviceType(Init, FILE_DEVICE_BLUETOOTH);
    Status = WdfPdoInitAssignDeviceID(Init, &HardwareId);
    if (NT_SUCCESS(Status))
        Status = WdfPdoInitAddHardwareID(Init, &HardwareId);
    if (NT_SUCCESS(Status))
        Status = WdfPdoInitAddCompatibleID(Init, &CompatibleId);
    if (NT_SUCCESS(Status))
        Status = WdfPdoInitAssignInstanceID(Init, &InstanceId);
    if (NT_SUCCESS(Status))
        Status = WdfPdoInitAddDeviceText(Init, &Description, &Description, 0x409);
    if (!NT_SUCCESS(Status))
    {
        WdfDeviceInitFree(Init);
        return Status;
    }
    WdfPdoInitSetDefaultLocale(Init, 0x409);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BRCMBT_PDO);
    Attributes.ExecutionLevel = WdfExecutionLevelPassive;
    Status = WdfDeviceCreate(&Init, &Attributes, &Child);
    if (!NT_SUCCESS(Status))
    {
        WdfDeviceInitFree(Init);
        return Status;
    }
    BrcmBtGetPdo(Child)->Parent = Dev;

    WDF_DEVICE_PNP_CAPABILITIES_INIT(&Capabilities);
    Capabilities.SurpriseRemovalOK = WdfTrue;
    Capabilities.Removable = WdfTrue;
    WdfDeviceSetPnpCapabilities(Child, &Capabilities);

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchParallel);
    QueueConfig.EvtIoDeviceControl = BrcmBtEvtPdoIoctl;
    QueueConfig.EvtIoInternalDeviceControl = BrcmBtEvtPdoIoctl;
    Status = WdfIoQueueCreate(Child, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (NT_SUCCESS(Status))
    {
        WDF_IO_QUEUE_CONFIG_INIT(&QueueConfig, WdfIoQueueDispatchManual);
        Status = WdfIoQueueCreate(Child, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Dev->EventQueue);
    }
    if (NT_SUCCESS(Status))
        Status = WdfIoQueueCreate(Child, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Dev->AclQueue);
    if (NT_SUCCESS(Status))
        Status = WdfFdoAddStaticChild(Dev->Device, Child);
    if (!NT_SUCCESS(Status))
    {
        WdfObjectDelete(Child);
        return Status;
    }

    Dev->Child = Child;
    IoInvalidateDeviceRelations(WdfDeviceWdmGetPhysicalDevice(Dev->Device), BusRelations);
    DPRINT1("BRCMBT: HCI radio child enumerated\n");
    return STATUS_SUCCESS;
}
