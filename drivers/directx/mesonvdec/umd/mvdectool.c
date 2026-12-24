/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Decodes an Annex-B H.264 file and prints the CRC-32 of the NV12 output, its speed and the CPU time
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winioctl.h>
#include "../mesonvdec_abi.h"
#include "mvdec.h"

typedef struct _OUTPUT_STATE
{
    ULONG Table[256];
    ULONG Crc;
    ULONG Frames;
    ULONG Damaged;
    ULONG Width;
    ULONG Height;
    BOOL Check;
    FILE *File;
} OUTPUT_STATE;

static BOOL
WritePicture(
    _In_ PVOID Context,
    _In_ const MVDEC_PICTURE *Picture)
{
    OUTPUT_STATE *State = Context;
    ULONG Length = Picture->Width * Picture->Height + ((Picture->Width + 1) & ~1UL) * ((Picture->Height + 1) / 2);
    ULONG Index, Crc = ~State->Crc;

    if (State->Check)
    {
        for (Index = 0; Index < Length; Index++)
            Crc = (Crc >> 8) ^ State->Table[(Crc ^ Picture->Data[Index]) & 0xff];
        State->Crc = ~Crc;
    }
    if (State->File != NULL)
        fwrite(Picture->Data, 1, Length, State->File);
    State->Frames++;
    State->Damaged += Picture->Damaged != 0;
    State->Width = Picture->Width;
    State->Height = Picture->Height;
    free(Picture->Data);
    return TRUE;
}

static BOOL
IsUnitStart(
    _In_reads_bytes_(5) const BYTE *Data,
    _Inout_ PBOOL HavePicture)
{
    BYTE Type = Data[3] & 0x1f;

    if (Type == 1 || Type == 5)
    {
        if (!(Data[4] & 0x80))
            return FALSE;
        if (*HavePicture)
            return TRUE;
        *HavePicture = TRUE;
        return FALSE;
    }
    return *HavePicture && Type >= 6 && Type <= 9;
}

static ULONG
NextUnit(
    _In_reads_bytes_(Length) const BYTE *Data,
    _In_ ULONG Length)
{
    BOOL HavePicture = FALSE;
    ULONG Index;

    for (Index = 0; Index + 5 <= Length; Index++)
    {
        if (Data[Index] != 0 || Data[Index + 1] != 0 || Data[Index + 2] != 1)
            continue;
        if (IsUnitStart(Data + Index, &HavePicture))
            return Index != 0 && Data[Index - 1] == 0 ? Index - 1 : Index;
        Index += 3;
    }
    return Length;
}

static ULONGLONG
ProcessTime(VOID)
{
    FILETIME Created, Exited;
    ULARGE_INTEGER Kernel = { { 0 } }, User = { { 0 } };

    GetProcessTimes(GetCurrentProcess(), &Created, &Exited, (PFILETIME)&Kernel, (PFILETIME)&User);
    return (Kernel.QuadPart + User.QuadPart) / 10000;
}

typedef struct _HANDOVER
{
    HANDLE Opening;
    PMVDEC_DECODER Decoder;
    DWORD Error;
} HANDOVER;

static DWORD WINAPI
OpenNext(
    _In_ PVOID Parameter)
{
    HANDOVER *Next = Parameter;

    SetEvent(Next->Opening);
    Next->Error = MvdecOpen(&Next->Decoder);
    return 0;
}

/* A player opens the decoder of the next video before it has closed the previous one. */
static int
TestHandover(VOID)
{
    HANDOVER Next = { 0 };
    PMVDEC_DECODER First;
    HANDLE Thread;
    DWORD Error, Waited;

    Error = MvdecOpen(&First);
    if (Error != ERROR_SUCCESS)
    {
        printf("open failed, error %lu\n", Error);
        return 1;
    }
    Next.Opening = CreateEventW(NULL, FALSE, FALSE, NULL);
    Thread = CreateThread(NULL, 0, OpenNext, &Next, 0, NULL);
    if (Next.Opening == NULL || Thread == NULL)
        return 2;
    WaitForSingleObject(Next.Opening, INFINITE);
    Waited = WaitForSingleObject(Thread, 100);
    MvdecClose(First);
    WaitForSingleObject(Thread, INFINITE);
    printf("handover: %s, error %lu\n", Waited == WAIT_TIMEOUT ? "waited" : "did not wait", Next.Error);
    if (Next.Error == ERROR_SUCCESS)
        MvdecClose(Next.Decoder);
    return Next.Error == ERROR_SUCCESS ? 0 : 1;
}

/* A browser decodes in a process with a restricted token at low integrity */
static BOOL
RestrictThread(VOID)
{
    BYTE Sids[3][SECURITY_MAX_SID_SIZE];
    const WELL_KNOWN_SID_TYPE Types[] = { WinWorldSid, WinBuiltinUsersSid, WinRestrictedCodeSid };
    SID_AND_ATTRIBUTES Restricting[ARRAYSIZE(Types)] = { { 0 } };
    TOKEN_MANDATORY_LABEL Label = { { 0 } };
    BYTE LowSid[SECURITY_MAX_SID_SIZE];
    HANDLE Process, Restricted, Thread;
    DWORD Length;
    ULONG Index;

    for (Index = 0; Index < ARRAYSIZE(Types); Index++)
    {
        Length = sizeof(Sids[Index]);
        if (!CreateWellKnownSid(Types[Index], NULL, Sids[Index], &Length))
            return FALSE;
        Restricting[Index].Sid = Sids[Index];
    }
    Length = sizeof(LowSid);
    if (!CreateWellKnownSid(WinLowLabelSid, NULL, LowSid, &Length))
        return FALSE;
    Label.Label.Sid = LowSid;
    Label.Label.Attributes = SE_GROUP_INTEGRITY;

    return OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &Process) &&
           CreateRestrictedToken(Process, DISABLE_MAX_PRIVILEGE, 0, NULL, 0, NULL, ARRAYSIZE(Restricting), Restricting,
                                 &Restricted) &&
           DuplicateTokenEx(Restricted, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenImpersonation, &Thread) &&
           SetTokenInformation(Thread, TokenIntegrityLevel, &Label, sizeof(Label)) &&
           SetThreadToken(NULL, Thread);
}

int
main(
    int argc,
    char **argv)
{
    static OUTPUT_STATE State;
    MVDEC_QUERY_OUT Query;
    PMVDEC_DECODER Decoder;
    ULONG Index, Bit, Length, Position, Units = 0, Passes = 1, Pass;
    ULONGLONG Cpu;
    PBYTE Data;
    DWORD Error, Ticks;
    FILE *File;
    int Argument = 1;
    BOOL Restrict = FALSE;

    State.Check = TRUE;
    if (argc == 2 && !strcmp(argv[1], "-handover"))
        return TestHandover();
    if (argc > 2 && !strcmp(argv[1], "-speed"))
    {
        State.Check = FALSE;
        Argument = 2;
    }
    else if (argc > 3 && !strcmp(argv[1], "-passes"))
    {
        Passes = strtoul(argv[2], NULL, 10);
        Argument = 3;
    }
    else if (argc > 2 && !strcmp(argv[1], "-restricted"))
    {
        Restrict = TRUE;
        Argument = 2;
    }
    if (Argument >= argc)
    {
        printf("usage: mvdectool [-speed | -passes N | -restricted] file.h264 [out.nv12]\n       mvdectool -handover\n");
        return 2;
    }
    for (Index = 0; Index < 256; Index++)
    {
        State.Table[Index] = Index;
        for (Bit = 0; Bit < 8; Bit++)
            State.Table[Index] = (State.Table[Index] >> 1) ^ (0xedb88320 & (0 - (State.Table[Index] & 1)));
    }

    File = fopen(argv[Argument], "rb");
    if (File == NULL)
    {
        printf("cannot open %s\n", argv[Argument]);
        return 2;
    }
    fseek(File, 0, SEEK_END);
    Length = (ULONG)ftell(File);
    fseek(File, 0, SEEK_SET);
    Data = malloc(Length);
    if (Data == NULL || fread(Data, 1, Length, File) != Length)
    {
        printf("cannot read %s\n", argv[Argument]);
        return 2;
    }
    fclose(File);
    if (Argument + 1 < argc)
        State.File = fopen(argv[Argument + 1], "wb");

    if (Restrict && !RestrictThread())
    {
        printf("cannot restrict the thread, error %lu\n", GetLastError());
        return 2;
    }
    Error = MvdecOpen(&Decoder);
    if (Error != ERROR_SUCCESS)
    {
        printf("open failed, error %lu\n", Error);
        return 1;
    }
    Cpu = ProcessTime();
    Ticks = GetTickCount();
    for (Pass = 0; Pass < Passes && Error == ERROR_SUCCESS; Pass++)
    {
        if (Pass != 0)
            printf("pass %lu: crc32 %08lx frames %lu\n", Pass, State.Crc, State.Frames);
        State.Crc = 0;
        State.Frames = 0;
        for (Position = 0, Units = 0; Position < Length && Error == ERROR_SUCCESS; Units++)
        {
            ULONG Size = NextUnit(Data + Position, Length - Position);
            ULONGLONG Cookie = Units;

            Error = MvdecDecode(Decoder, Data + Position, Size, &Cookie, WritePicture, &State);
            Position += Size;
        }
        if (Error == ERROR_SUCCESS)
            Error = MvdecDrain(Decoder, WritePicture, &State);
    }
    Ticks = GetTickCount() - Ticks;
    Cpu = ProcessTime() - Cpu;
    if (MvdecQuery(Decoder, &Query) == ERROR_SUCCESS)
    {
        printf("fw %08lx fifo %lu buffers %lu frames %lu errors %lu irq %lu/%lu parser timeouts %lu, "
               "failure %08lx command %08lx info %08lx\n",
               Query.Firmware, Query.FifoLevel, Query.BufferCount, Query.FramesDecoded, Query.DecodeErrors,
               Query.VdecInterrupts, Query.ParserInterrupts, Query.ParserTimeouts, Query.FailureStatus,
               Query.FailureCommand, Query.FailureSequence);
    }
    MvdecClose(Decoder);
    if (State.File != NULL)
        fclose(State.File);
    printf("crc32 %08lx %lux%lu units %lu frames %lu damaged %lu error %lu, %lu ms, cpu %I64u ms\n", State.Crc,
           State.Width, State.Height, Units, State.Frames, State.Damaged, Error, Ticks, Cpu);
    return Error == ERROR_SUCCESS && State.Frames == Units && State.Damaged == 0 ? 0 : 1;
}
