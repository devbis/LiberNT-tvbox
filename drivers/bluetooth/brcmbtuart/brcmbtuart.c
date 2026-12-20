/*
 * PROJECT:     LiberNT Broadcom Bluetooth UART transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Vontar X3 Broadcom AP6335i Bluetooth transport driver
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "brcmbtuart.h"

#define NDEBUG
#include <debug.h>

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD BrcmBtEvtDeviceAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE BrcmBtEvtPrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE BrcmBtEvtReleaseHardware;
static EVT_WDF_DEVICE_D0_ENTRY BrcmBtEvtD0Entry;
static EVT_WDF_DEVICE_D0_EXIT BrcmBtEvtD0Exit;

static
VOID
BrcmBtSleep(
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -(LONGLONG)Milliseconds * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static
VOID
NTAPI
BrcmBtThread(
    _In_ PVOID Context)
{
    PBRCMBT_DEVICE Dev = Context;
    PBRCMBT_PACKET Packet;
    NTSTATUS Status;

    Status = BrcmBtMuxUartPins(Dev);
    if (NT_SUCCESS(Status))
        Status = BrcmBtSetShutdown(Dev, FALSE);
    if (NT_SUCCESS(Status))
    {
        BrcmBtSleep(50);
        Status = BrcmBtConfigureUart(Dev, BRCMBT_INIT_BAUD);
    }
    if (NT_SUCCESS(Status))
        WdfTimerStart(Dev->RxTimer, WDF_REL_TIMEOUT_IN_MS(1));
    if (NT_SUCCESS(Status) && !Dev->StopThread)
        Status = BrcmBtSetShutdown(Dev, TRUE);
    else if (NT_SUCCESS(Status))
        Status = STATUS_CANCELLED;
    if (NT_SUCCESS(Status))
        BrcmBtSleep(300);
    if (NT_SUCCESS(Status) && !Dev->StopThread)
        Status = BrcmBtInitializeController(Dev);
    else if (NT_SUCCESS(Status))
        Status = STATUS_CANCELLED;
    if (NT_SUCCESS(Status))
        Dev->Ready = TRUE;
    if (NT_SUCCESS(Status) && !Dev->Child)
        Status = BrcmBtCreatePdo(Dev);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("BRCMBT: controller bring-up failed 0x%08lx\n", Status);
        Dev->Ready = FALSE;
        BrcmBtSetShutdown(Dev, FALSE);
        WdfTimerStop(Dev->RxTimer, TRUE);
        KeSetEvent(&Dev->RxEvent, IO_NO_INCREMENT, FALSE);
        PsTerminateSystemThread(Status);
    }
    while (!Dev->StopThread)
    {
        Status = BrcmBtReadHciPacket(Dev, &Packet, MAXULONG);
        if (!NT_SUCCESS(Status))
        {
            if (Status != STATUS_CANCELLED && !Dev->StopThread)
            {
                DPRINT1("BRCMBT: HCI receive stopped 0x%08lx\n", Status);
                Dev->Ready = FALSE;
            }
            break;
        }
        Status = BrcmBtQueuePacket(Dev, Packet->Type, Packet->Data, Packet->Length);
        ExFreePoolWithTag(Packet, BRCMBT_TAG);
        if (!NT_SUCCESS(Status))
            DPRINT1("BRCMBT: could not queue received HCI packet 0x%08lx\n", Status);
    }

    Dev->Ready = FALSE;
    BrcmBtFlushPackets(Dev);
    WdfTimerStop(Dev->RxTimer, TRUE);
    BrcmBtSetShutdown(Dev, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
NTSTATUS
NTAPI
BrcmBtEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    return BrcmBtPrepareHardware(Device);
}

static
NTSTATUS
NTAPI
BrcmBtEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    BrcmBtReleaseHardware(BrcmBtGetDevice(Device));
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
BrcmBtEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PBRCMBT_DEVICE Dev = BrcmBtGetDevice(Device);
    HANDLE ThreadHandle;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(PreviousState);
    Dev->StopThread = FALSE;
    Dev->Ready = FALSE;
    {
        KIRQL OldIrql;

        KeAcquireSpinLock(&Dev->RxLock, &OldIrql);
        Dev->RxHead = 0;
        Dev->RxCount = 0;
        Dev->RxDropped = 0;
        KeClearEvent(&Dev->RxEvent);
        KeReleaseSpinLock(&Dev->RxLock, OldIrql);
    }
    Status = PsCreateSystemThread(&ThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, BrcmBtThread, Dev);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ObReferenceObjectByHandle(ThreadHandle, SYNCHRONIZE, *PsThreadType, KernelMode,
                                       (PVOID *)&Dev->Thread, NULL);
    if (!NT_SUCCESS(Status))
    {
        Dev->StopThread = TRUE;
        KeSetEvent(&Dev->RxEvent, IO_NO_INCREMENT, FALSE);
    }
    ZwClose(ThreadHandle);
    return Status;
}

static
NTSTATUS
NTAPI
BrcmBtEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PBRCMBT_DEVICE Dev = BrcmBtGetDevice(Device);

    UNREFERENCED_PARAMETER(TargetState);
    Dev->StopThread = TRUE;
    KeSetEvent(&Dev->RxEvent, IO_NO_INCREMENT, FALSE);
    WdfTimerStop(Dev->RxTimer, TRUE);
    if (Dev->Thread)
    {
        KeWaitForSingleObject(Dev->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Dev->Thread);
        Dev->Thread = NULL;
    }
    Dev->Ready = FALSE;
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
BrcmBtEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Callbacks;
    WDF_OBJECT_ATTRIBUTES Attributes, TimerAttributes;
    WDF_TIMER_CONFIG TimerConfig;
    PBRCMBT_DEVICE Dev;
    WDFDEVICE Device;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Callbacks);
    Callbacks.EvtDevicePrepareHardware = BrcmBtEvtPrepareHardware;
    Callbacks.EvtDeviceReleaseHardware = BrcmBtEvtReleaseHardware;
    Callbacks.EvtDeviceD0Entry = BrcmBtEvtD0Entry;
    Callbacks.EvtDeviceD0Exit = BrcmBtEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &Callbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BRCMBT_DEVICE);
    Status = WdfDeviceCreate(&DeviceInit, &Attributes, &Device);
    if (!NT_SUCCESS(Status))
        return Status;

    Dev = BrcmBtGetDevice(Device);
    Dev->Device = Device;
    KeInitializeMutex(&Dev->WriteLock, 0);
    KeInitializeSpinLock(&Dev->RxLock);
    KeInitializeEvent(&Dev->RxEvent, SynchronizationEvent, FALSE);
    InitializeListHead(&Dev->RxPackets);

    WDF_TIMER_CONFIG_INIT_PERIODIC(&TimerConfig, BrcmBtRxTimer, 1);
    WDF_OBJECT_ATTRIBUTES_INIT(&TimerAttributes);
    TimerAttributes.ParentObject = Device;
    TimerAttributes.ExecutionLevel = WdfExecutionLevelDispatch;
    Status = WdfTimerCreate(&TimerConfig, &TimerAttributes, &Dev->RxTimer);
    return Status;
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG Config;

    WDF_DRIVER_CONFIG_INIT(&Config, BrcmBtEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
