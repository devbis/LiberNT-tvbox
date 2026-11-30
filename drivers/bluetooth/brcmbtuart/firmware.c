/*
 * PROJECT:     LiberNT Broadcom Bluetooth UART transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Load the Broadcom HCD patch file and initialize the controller
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "brcmbtuart.h"

#define NDEBUG
#include <debug.h>

#define BRCMBT_COMMAND_TIMEOUT_MS 5000
#define BRCMBT_HCI_COMMAND_HEADER 4

static
USHORT
BrcmGet16(
    _In_reads_(2) const UCHAR *Data)
{
    return (USHORT)(Data[0] | ((USHORT)Data[1] << 8));
}

static
VOID
BrcmPut16(
    _Out_writes_(2) PUCHAR Data,
    _In_ USHORT Value)
{
    Data[0] = (UCHAR)Value;
    Data[1] = (UCHAR)(Value >> 8);
}

static
VOID
BrcmPut32(
    _Out_writes_(4) PUCHAR Data,
    _In_ ULONG Value)
{
    Data[0] = (UCHAR)Value;
    Data[1] = (UCHAR)(Value >> 8);
    Data[2] = (UCHAR)(Value >> 16);
    Data[3] = (UCHAR)(Value >> 24);
}

static
NTSTATUS
BrcmLoadFile(
    _In_ PCWSTR FileName,
    _Out_ PUCHAR *Data,
    _Out_ PULONG Length)
{
    FILE_STANDARD_INFORMATION FileInfo;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;
    UNICODE_STRING Path;
    HANDLE Handle;
    PUCHAR Buffer;
    ULONG Size;
    NTSTATUS Status;

    *Data = NULL;
    *Length = 0;
    RtlInitUnicodeString(&Path, FileName);
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&Handle, GENERIC_READ | SYNCHRONIZE, &Attributes, &IoStatus, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ZwQueryInformationFile(Handle, &IoStatus, &FileInfo, sizeof(FileInfo), FileStandardInformation);
    if (!NT_SUCCESS(Status) || FileInfo.EndOfFile.QuadPart < BRCMBT_HCI_COMMAND_HEADER ||
        FileInfo.EndOfFile.QuadPart > BRCMBT_FIRMWARE_MAX_SIZE)
    {
        ZwClose(Handle);
        return NT_SUCCESS(Status) ? STATUS_INVALID_IMAGE_FORMAT : Status;
    }

    Size = (ULONG)FileInfo.EndOfFile.QuadPart;
    Buffer = ExAllocatePoolWithTag(PagedPool, Size, BRCMBT_TAG);
    if (Buffer == NULL)
    {
        ZwClose(Handle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Status = ZwReadFile(Handle, NULL, NULL, NULL, &IoStatus, Buffer, Size, NULL, NULL);
    ZwClose(Handle);
    if (!NT_SUCCESS(Status) || IoStatus.Information != Size)
    {
        ExFreePoolWithTag(Buffer, BRCMBT_TAG);
        return NT_SUCCESS(Status) ? STATUS_END_OF_FILE : Status;
    }

    *Data = Buffer;
    *Length = Size;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BrcmReadCommandResponse(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ USHORT Opcode,
    _Out_writes_bytes_to_opt_(BufferSize, *ResponseLength) PUCHAR Response,
    _In_ ULONG BufferSize,
    _Out_opt_ PULONG ResponseLength)
{
    UCHAR Event[257], Type, EventCode, ParameterLength;
    ULONG Index, Length;
    USHORT EventOpcode;
    NTSTATUS Status;

    if (ResponseLength)
        *ResponseLength = 0;
    for (;;)
    {
        Status = BrcmBtUartReadByte(Dev, &Type, BRCMBT_COMMAND_TIMEOUT_MS);
        if (!NT_SUCCESS(Status))
            return Status;
        if (Type != BRCM_UART_HCI_EVENT)
        {
            DPRINT1("BRCMBT: ignoring unexpected H4 byte 0x%02x during command 0x%04x\n", Type, Opcode);
            continue;
        }

        Status = BrcmBtUartReadByte(Dev, &EventCode, BRCMBT_COMMAND_TIMEOUT_MS);
        if (NT_SUCCESS(Status))
            Status = BrcmBtUartReadByte(Dev, &ParameterLength, BRCMBT_COMMAND_TIMEOUT_MS);
        if (!NT_SUCCESS(Status))
            return Status;
        Event[0] = EventCode;
        Event[1] = ParameterLength;
        Length = (ULONG)ParameterLength + 2;
        for (Index = 2; Index < Length; Index++)
        {
            Status = BrcmBtUartReadByte(Dev, &Event[Index], BRCMBT_COMMAND_TIMEOUT_MS);
            if (!NT_SUCCESS(Status))
                return Status;
        }

        if (EventCode == BRCM_UART_HCI_COMMAND_COMPLETE && ParameterLength >= 4)
        {
            EventOpcode = BrcmGet16(Event + 3);
            if (EventOpcode != Opcode)
                continue;
            if (Event[5] != 0)
            {
                DPRINT1("BRCMBT: command 0x%04x completed with status 0x%02x\n", Opcode,
                        ParameterLength >= 5 ? Event[5] : 0xff);
                return STATUS_DEVICE_PROTOCOL_ERROR;
            }
            if (Response && BufferSize)
            {
                ULONG DataLength = ParameterLength - 4;

                if (DataLength > BufferSize)
                    return STATUS_BUFFER_TOO_SMALL;
                RtlCopyMemory(Response, Event + 6, DataLength);
                if (ResponseLength)
                    *ResponseLength = DataLength;
            }
            return STATUS_SUCCESS;
        }
        if (EventCode == BRCM_UART_HCI_COMMAND_STATUS && ParameterLength >= 4)
        {
            EventOpcode = BrcmGet16(Event + 4);
            if (EventOpcode != Opcode)
                continue;
            if (Event[2] != 0)
            {
                DPRINT1("BRCMBT: command 0x%04x was rejected with status 0x%02x\n", Opcode, Event[2]);
                return STATUS_DEVICE_PROTOCOL_ERROR;
            }
            return STATUS_SUCCESS;
        }
    }
}

static
NTSTATUS
BrcmHciCommand(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ USHORT Opcode,
    _In_reads_bytes_opt_(ParameterLength) const UCHAR *Parameters,
    _In_ UCHAR ParameterLength,
    _Out_writes_bytes_to_opt_(ResponseSize, *ResponseLength) PUCHAR Response,
    _In_ ULONG ResponseSize,
    _Out_opt_ PULONG ResponseLength)
{
    UCHAR Command[4 + 255];
    NTSTATUS Status;

    if (ParameterLength && Parameters == NULL)
        return STATUS_INVALID_PARAMETER;
    Command[0] = BRCM_UART_HCI_COMMAND;
    BrcmPut16(Command + 1, Opcode);
    Command[3] = ParameterLength;
    if (ParameterLength)
        RtlCopyMemory(Command + 4, Parameters, ParameterLength);
    Status = BrcmBtUartWrite(Dev, Command, 4 + ParameterLength);
    if (NT_SUCCESS(Status))
        Status = BrcmReadCommandResponse(Dev, Opcode, Response, ResponseSize, ResponseLength);
    return Status;
}

static
NTSTATUS
BrcmDownloadPatch(
    _In_ PBRCMBT_DEVICE Dev)
{
    PUCHAR Firmware = NULL;
    ULONG FirmwareLength = 0, Offset = 0;
    NTSTATUS Status;

    Status = BrcmLoadFile(BRCMBT_FIRMWARE_PATH, &Firmware, &FirmwareLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("BRCMBT: cannot load %ws (0x%08lx); provide the external Broadcom HCD firmware\n",
                BRCMBT_FIRMWARE_PATH, Status);
        return Status;
    }

    Status = BrcmHciCommand(Dev, BRCM_UART_HCI_DOWNLOAD_MINIDRIVER, NULL, 0, NULL, 0, NULL);
    if (NT_SUCCESS(Status))
        KeDelayExecutionThread(KernelMode, FALSE, &(LARGE_INTEGER){ .QuadPart = -500000 });

    while (NT_SUCCESS(Status) && Offset < FirmwareLength)
    {
        USHORT Opcode;
        UCHAR ParameterLength;

        if (FirmwareLength - Offset < 3)
        {
            Status = STATUS_INVALID_IMAGE_FORMAT;
            break;
        }
        Opcode = BrcmGet16(Firmware + Offset);
        ParameterLength = Firmware[Offset + 2];
        Offset += 3;
        if (ParameterLength > FirmwareLength - Offset)
        {
            Status = STATUS_INVALID_IMAGE_FORMAT;
            break;
        }

        Status = BrcmHciCommand(Dev, Opcode, Firmware + Offset, ParameterLength, NULL, 0, NULL);
        Offset += ParameterLength;
    }

    ExFreePoolWithTag(Firmware, BRCMBT_TAG);
    if (NT_SUCCESS(Status))
        KeDelayExecutionThread(KernelMode, FALSE, &(LARGE_INTEGER){ .QuadPart = -2500000 });
    return Status;
}

NTSTATUS
BrcmBtInitializeController(
    _In_ PBRCMBT_DEVICE Dev)
{
    UCHAR Version[16], Baud[6];
    ULONG VersionLength;
    NTSTATUS Status;

    Status = BrcmHciCommand(Dev, BRCM_UART_HCI_RESET, NULL, 0, NULL, 0, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    KeDelayExecutionThread(KernelMode, FALSE, &(LARGE_INTEGER){ .QuadPart = -1000000 });

    Status = BrcmHciCommand(Dev, 0x1001, NULL, 0, Version, sizeof(Version), &VersionLength);
    if (!NT_SUCCESS(Status))
        return Status;
    if (VersionLength < 8)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    Status = BrcmDownloadPatch(Dev);
    if (!NT_SUCCESS(Status))
        return Status;

    Baud[0] = 0;
    Baud[1] = 0;
    BrcmPut32(Baud + 2, BRCMBT_OPER_BAUD);
    Status = BrcmHciCommand(Dev, BRCM_UART_HCI_UPDATE_BAUDRATE, Baud, sizeof(Baud), NULL, 0, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    KeDelayExecutionThread(KernelMode, FALSE, &(LARGE_INTEGER){ .QuadPart = -200000 });
    Status = BrcmBtConfigureUart(Dev, BRCMBT_OPER_BAUD);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Linux's Broadcom setup reinitializes the controller after the host baud change. */
    Status = BrcmHciCommand(Dev, BRCM_UART_HCI_RESET, NULL, 0, NULL, 0, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    KeDelayExecutionThread(KernelMode, FALSE, &(LARGE_INTEGER){ .QuadPart = -1000000 });
    Status = BrcmHciCommand(Dev, 0x1001, NULL, 0, Version, sizeof(Version), &VersionLength);
    if (!NT_SUCCESS(Status))
        return Status;
    if (VersionLength < 8)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    DPRINT1("BRCMBT: Broadcom UART HCI initialized at %lu baud\n", BRCMBT_OPER_BAUD);
    return STATUS_SUCCESS;
}
