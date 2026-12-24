/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     User-mode H.264 decoding through \\.\MesonVdec
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windows.h>
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>

#include "../mesonvdec_abi.h"
#include "mvdec.h"

#define MVDEC_MAX_UNITS     64
#define MVDEC_MAX_PENDING   24
#define MVDEC_BUSY_WAIT_MS  50
#define MVDEC_BUSY_RETRIES  40
#define MVDEC_OPEN_WAIT_MS  1000
#define MVDEC_OPEN_POLL_MS  10

typedef struct _MVDEC_UNIT
{
    ULONG Offset;
    ULONGLONG Cookie;
} MVDEC_UNIT;

#define MVDEC_SPARE_PICTURES 4

struct _MVDEC_DECODER
{
    HANDLE Device;
    BOOL NeedRestart;
    MVDEC_UNIT Units[MVDEC_MAX_UNITS];
    ULONG UnitCount;
    PBYTE Spare[MVDEC_SPARE_PICTURES];
    ULONG SpareCount;
    ULONG SpareBytes;
};

static DWORD
MvdecCall(
    _In_ PMVDEC_DECODER Decoder,
    _In_ DWORD Code,
    _In_reads_bytes_opt_(InputLength) const VOID *Input,
    _In_ DWORD InputLength,
    _Out_writes_bytes_opt_(OutputLength) PVOID Output,
    _In_ DWORD OutputLength,
    _Out_opt_ PDWORD Information)
{
    DWORD Returned = 0;

    if (!DeviceIoControl(Decoder->Device, Code, (PVOID)Input, InputLength, Output, OutputLength, &Returned, NULL))
        return GetLastError();
    if (Information != NULL)
        *Information = Returned;
    return ERROR_SUCCESS;
}

static VOID
MvdecRemoveUnits(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ ULONG Index,
    _In_ ULONG Count)
{
    memmove(&Decoder->Units[Index], &Decoder->Units[Index + Count],
            (Decoder->UnitCount - Index - Count) * sizeof(Decoder->Units[0]));
    Decoder->UnitCount -= Count;
}

static VOID
MvdecMatchUnit(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ ULONG Offset,
    _Inout_ MVDEC_PICTURE *Picture)
{
    ULONG Index;

    for (Index = Decoder->UnitCount; Index != 0; Index--)
    {
        const MVDEC_UNIT *Unit = &Decoder->Units[Index - 1];

        if ((LONG)(Offset - Unit->Offset) < 0)
            continue;
        Picture->Cookie = Unit->Cookie;
        Picture->HasCookie = TRUE;
        MvdecRemoveUnits(Decoder, Index - 1, 1);
        return;
    }
}

static VOID
MvdecFreeSpares(
    _Inout_ PMVDEC_DECODER Decoder)
{
    while (Decoder->SpareCount != 0)
        free(Decoder->Spare[--Decoder->SpareCount]);
}

/* A new block costs a page fault for every page of the picture, so released ones are used again. */
static PBYTE
MvdecTakeBuffer(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ ULONG Length)
{
    if (Decoder->SpareBytes != Length)
    {
        MvdecFreeSpares(Decoder);
        Decoder->SpareBytes = Length;
    }
    if (Decoder->SpareCount != 0)
        return Decoder->Spare[--Decoder->SpareCount];
    return malloc(Length);
}

VOID
MvdecRelease(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_opt_ PBYTE Data,
    _In_ ULONG Length)
{
    if (Length == Decoder->SpareBytes && Data != NULL && Decoder->SpareCount < MVDEC_SPARE_PICTURES)
        Decoder->Spare[Decoder->SpareCount++] = Data;
    else
        free(Data);
}

static DWORD
MvdecReceive(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ ULONG TimeoutMs,
    _In_ PMVDEC_OUTPUT Output,
    _In_ PVOID Context,
    _Out_ PULONG Event)
{
    MVDEC_WAIT_IN Wait = { TimeoutMs };
    MVDEC_WAIT_OUT Result = { 0 };
    MVDEC_PICTURE Picture = { 0 };
    ULONG Length;
    DWORD Error;

    *Event = MvdecEventFailed;
    Error = MvdecCall(Decoder, IOCTL_MVDEC_WAIT, &Wait, sizeof(Wait), &Result, sizeof(Result), NULL);
    if (Error != ERROR_SUCCESS)
        return Error;
    *Event = Result.Event;
    if (Result.Event == MvdecEventFailed)
        return ERROR_INVALID_DATA;
    if (Result.Event != MvdecEventFrame)
        return ERROR_SUCCESS;

    Length = Result.Width * Result.Height + ((Result.Width + 1) & ~1UL) * ((Result.Height + 1) / 2);
    Picture.Data = MvdecTakeBuffer(Decoder, Length);
    if (Picture.Data == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;
    Error = MvdecCall(Decoder, IOCTL_MVDEC_COPY_FRAME, NULL, 0, Picture.Data, Length, NULL);
    if (Error != ERROR_SUCCESS)
    {
        MvdecRelease(Decoder, Picture.Data, Length);
        return Error;
    }
    Picture.Width = Result.Width;
    Picture.Height = Result.Height;
    Picture.Damaged = Result.Damaged != 0;
    MvdecMatchUnit(Decoder, Result.StreamOffset, &Picture);
    return Output(Context, &Picture) ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

static DWORD
MvdecReceiveReady(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ ULONG TimeoutMs,
    _In_ PMVDEC_OUTPUT Output,
    _In_ PVOID Context)
{
    ULONG Event;
    DWORD Error;

    do
    {
        Error = MvdecReceive(Decoder, TimeoutMs, Output, Context, &Event);
        TimeoutMs = 0;
    } while (Error == ERROR_SUCCESS && Event == MvdecEventFrame);
    return Error;
}

static HANDLE
MvdecOpenDevice(VOID)
{
    return CreateFileW(MVDEC_USER_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, 0, NULL);
}

BOOL
MvdecProbe(VOID)
{
    HANDLE Device = MvdecOpenDevice();

    if (Device == INVALID_HANDLE_VALUE)
        return FALSE;
    CloseHandle(Device);
    return TRUE;
}

DWORD
MvdecOpen(
    _Out_ PMVDEC_DECODER *Decoder)
{
    MVDEC_START_IN Start = { MVDEC_CODEC_H264 };
    PMVDEC_DECODER New;
    ULONGLONG Deadline;
    DWORD Error;

    *Decoder = NULL;
    New = calloc(1, sizeof(*New));
    if (New == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;
    New->Device = MvdecOpenDevice();
    if (New->Device == INVALID_HANDLE_VALUE)
    {
        Error = GetLastError();
        free(New);
        return Error;
    }

    /* Players open the next decoder while they still close the previous one, which holds the only session. */
    Deadline = GetTickCount64() + MVDEC_OPEN_WAIT_MS;
    for (;;)
    {
        Error = MvdecCall(New, IOCTL_MVDEC_START, &Start, sizeof(Start), NULL, 0, NULL);
        if (Error != ERROR_BUSY || GetTickCount64() >= Deadline)
            break;
        Sleep(MVDEC_OPEN_POLL_MS);
    }
    if (Error != ERROR_SUCCESS)
    {
        MvdecClose(New);
        return Error;
    }
    *Decoder = New;
    return ERROR_SUCCESS;
}

VOID
MvdecClose(
    _In_opt_ PMVDEC_DECODER Decoder)
{
    if (Decoder == NULL)
        return;
    CloseHandle(Decoder->Device);
    MvdecFreeSpares(Decoder);
    free(Decoder);
}

DWORD
MvdecDecode(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_reads_bytes_(Length) const BYTE *Data,
    _In_ ULONG Length,
    _In_opt_ const ULONGLONG *Cookie,
    _In_ PMVDEC_OUTPUT Output,
    _In_ PVOID Context)
{
    ULONG Retry;
    DWORD Error, Offset = 0;

    if (Decoder->NeedRestart)
    {
        Decoder->UnitCount = 0;
        Error = MvdecCall(Decoder, IOCTL_MVDEC_RESTART, NULL, 0, NULL, 0, NULL);
        if (Error != ERROR_SUCCESS)
            return Error;
        Decoder->NeedRestart = FALSE;
    }

    for (Retry = 0;; Retry++)
    {
        Error = MvdecCall(Decoder, IOCTL_MVDEC_QUEUE, NULL, 0, (PVOID)Data, Length, &Offset);
        if (Error != ERROR_BUSY || Retry == MVDEC_BUSY_RETRIES)
            break;
        Error = MvdecReceiveReady(Decoder, MVDEC_BUSY_WAIT_MS, Output, Context);
        if (Error != ERROR_SUCCESS)
            break;
    }
    if (Error != ERROR_SUCCESS)
    {
        Decoder->NeedRestart = TRUE;
        return Error;
    }

    if (Cookie != NULL)
    {
        if (Decoder->UnitCount == MVDEC_MAX_UNITS)
            MvdecRemoveUnits(Decoder, 0, 1);
        Decoder->Units[Decoder->UnitCount].Offset = Offset;
        Decoder->Units[Decoder->UnitCount++].Cookie = *Cookie;
    }

    Error = MvdecReceiveReady(Decoder, Decoder->UnitCount > MVDEC_MAX_PENDING ? MVDEC_BUSY_WAIT_MS : 0, Output,
                              Context);
    if (Error != ERROR_SUCCESS)
        Decoder->NeedRestart = TRUE;
    return Error;
}

VOID
MvdecReset(
    _Inout_ PMVDEC_DECODER Decoder)
{
    Decoder->NeedRestart = TRUE;
}

DWORD
MvdecQuery(
    _In_ PMVDEC_DECODER Decoder,
    _Out_ MVDEC_QUERY_OUT *Result)
{
    return MvdecCall(Decoder, IOCTL_MVDEC_QUERY, NULL, 0, Result, sizeof(*Result), NULL);
}

DWORD
MvdecDrain(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ PMVDEC_OUTPUT Output,
    _In_ PVOID Context)
{
    ULONG Event = MvdecEventNone, Retry;
    DWORD Error;

    if (Decoder->NeedRestart || Decoder->UnitCount == 0)
        return ERROR_SUCCESS;
    for (Retry = 0;; Retry++)
    {
        Error = MvdecCall(Decoder, IOCTL_MVDEC_DRAIN, NULL, 0, NULL, 0, NULL);
        if (Error != ERROR_BUSY || Retry == MVDEC_BUSY_RETRIES)
            break;
        Error = MvdecReceiveReady(Decoder, MVDEC_BUSY_WAIT_MS, Output, Context);
        if (Error != ERROR_SUCCESS)
            break;
    }
    while (Error == ERROR_SUCCESS && Event != MvdecEventEnd && Decoder->UnitCount != 0)
        Error = MvdecReceive(Decoder, MVDEC_BUSY_WAIT_MS, Output, Context, &Event);
    Decoder->NeedRestart = TRUE;
    return Error;
}
