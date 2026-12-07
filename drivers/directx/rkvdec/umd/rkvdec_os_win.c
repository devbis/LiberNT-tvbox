/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows implementation of the rkvdec_os boundary: ALLOC / FREE / SYNC / DECODE ioctls of \\.\RkVdec.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>
#include "../rkvdec_abi.h"
#include "rkvdec_os_win.h"

struct rkvdec_win
{
    HANDLE Dev;
    RKVDEC_DECODE_IN DecodeIn;      /* too large for the stack of a small thread; one decode at a time per handle */
};

static int
Ioctl(rkvdec_win *W, DWORD Code, void *In, DWORD InLen, void *Out, DWORD OutLen)
{
    DWORD Got = 0;

    return DeviceIoControl(W->Dev, Code, In, InLen, Out, OutLen, &Got, NULL) ? 0 : (int)GetLastError();
}

static int
OsAlloc(void *Ctx, size_t Size, int Cached, rkvdec_buf *Buf)
{
    RKVDEC_ALLOC_IN In;
    RKVDEC_ALLOC_OUT Out;
    int Err;

    In.Size = (ULONG)Size;
    In.Flags = Cached ? RKVDEC_ALLOC_CACHED : 0;
    memset(&Out, 0, sizeof(Out));
    Err = Ioctl(Ctx, IOCTL_RKVDEC_ALLOC, &In, sizeof(In), &Out, sizeof(Out));
    if (Err)
        return Err;
    Buf->Id = Out.Id;
    Buf->Size = Out.Size;
    Buf->Phys = (uint32_t)Out.PhysicalAddress;
    Buf->Virt = (uint8_t *)(ULONG_PTR)Out.UserAddress;
    Buf->Cached = Cached;
    return 0;
}

static void
OsFree(void *Ctx, rkvdec_buf *Buf)
{
    RKVDEC_FREE_IN In;

    In.Id = Buf->Id;
    Ioctl(Ctx, IOCTL_RKVDEC_FREE, &In, sizeof(In), NULL, 0);
    memset(Buf, 0, sizeof(*Buf));
}

static int
OsSync(void *Ctx, const rkvdec_buf *Buf, size_t Offset, size_t Length, int Direction)
{
    RKVDEC_SYNC_IN In;

    if (!Buf->Cached)
        return 0;
    In.Id = Buf->Id;
    In.Offset = (ULONG)Offset;
    In.Length = (ULONG)Length;
    In.Direction = Direction == RKVDEC_SYNC_TO_DEVICE ? RKVDEC_SYNC_TO_DEVICE : RKVDEC_SYNC_FROM_DEVICE;
    return Ioctl(Ctx, IOCTL_RKVDEC_SYNC, &In, sizeof(In), NULL, 0);
}

static int
OsDecode(void *Ctx, const uint32_t *Regs, unsigned NumRegs, unsigned TimeoutMs, rkvdec_decode_result *Result)
{
    rkvdec_win *W = Ctx;
    RKVDEC_DECODE_IN *In = &W->DecodeIn;
    RKVDEC_DECODE_OUT Out;
    int Err;

    memset(In, 0, sizeof(*In));
    memset(&Out, 0, sizeof(Out));
    In->TimeoutMs = TimeoutMs;
    In->NumRegs = NumRegs;
    memcpy(In->Regs, Regs, NumRegs * 4);
    Err = Ioctl(W, IOCTL_RKVDEC_DECODE, In, sizeof(*In), &Out, sizeof(Out));
    Result->IntStatus = Out.IntStatus;
    Result->ElapsedUs = Out.ElapsedUs;
    Result->TimedOut = Out.TimedOut;
    if (Err)
        return Err;
    return (Out.IntStatus & RKVDEC_INT_RDY_STA) && !Out.TimedOut ? 0 : -1;
}

rkvdec_win *
rkvdec_win_open(rkvdec_os *Os)
{
    rkvdec_win *W = calloc(1, sizeof(*W));
    DWORD Err;

    if (!W)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    W->Dev = CreateFileA(RKVDEC_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (W->Dev == INVALID_HANDLE_VALUE)
    {
        Err = GetLastError();
        free(W);
        SetLastError(Err);
        return NULL;
    }
    Os->Ctx = W;
    Os->Alloc = OsAlloc;
    Os->Free = OsFree;
    Os->Sync = OsSync;
    Os->Decode = OsDecode;
    return W;
}

void
rkvdec_win_close(rkvdec_win *W)
{
    if (!W)
        return;
    CloseHandle(W->Dev);
    free(W);
}

int
rkvdec_win_probe(void)
{
    rkvdec_os Os;
    rkvdec_win *W = rkvdec_win_open(&Os);
    DWORD Err;

    if (!W)
    {
        /* Another opener holding the node exclusively still means the device exists. */
        Err = GetLastError();
        return Err == ERROR_SHARING_VIOLATION || Err == ERROR_ACCESS_DENIED || Err == ERROR_BUSY;
    }
    rkvdec_win_close(W);
    return 1;
}
