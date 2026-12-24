/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver-internal declarations
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntifs.h>
#include <libernt/drivers/fdtdrv.h>
#include "mesonvdec_abi.h"
#include "mesonvdec_regs.h"

#define NDEBUG
#include <debug.h>

#define MVDEC_TAG               'cdVM'
#define MVDEC_FIFO_BYTES        (8UL * 1024 * 1024)
#define MVDEC_FIFO_RESERVE      (6UL * 1024)
#define MVDEC_CHUNK_BYTES       (512UL * 1024)
#define MVDEC_MIN_PACKET        4096UL
#define MVDEC_SEARCH_BYTES      512UL
#define MVDEC_MICROCODE_BYTES   (16UL * 1024)
#define MVDEC_EXTENSION_BYTES   (20UL * 1024)
#define MVDEC_WORKSPACE_BYTES   0x1ee000UL
#define MVDEC_SEI_BYTES         (8UL * 1024)
#define MVDEC_MAX_BUFFERS       24
#define MVDEC_MAX_REPORTED      9
#define MVDEC_MAX_WIDTH         4096
#define MVDEC_MAX_HEIGHT        2304
#define MVDEC_DMA_ALIGNMENT      0x10000UL
#define MVDEC_FIRST_CANVAS      0xc0
#define MVDEC_POLL_MS           10
#define MVDEC_PARSER_TIMEOUT_MS 200
#define MVDEC_DRAIN_TIMEOUT_MS  500
#define MVDEC_DRAIN_IDLE_MS     40

typedef struct _MVDEC_REGION
{
    PUCHAR Base;
    ULONG Length;
} MVDEC_REGION, *PMVDEC_REGION;

typedef struct _MVDEC_MEMORY
{
    PVOID Allocation;
    PUCHAR Address;
    ULONG Length;
    ULONG Physical;
} MVDEC_MEMORY, *PMVDEC_MEMORY;

typedef struct _MVDEC_READY
{
    ULONG Buffer;
    ULONG StreamOffset;
    BOOLEAN Damaged;
} MVDEC_READY, *PMVDEC_READY;

typedef struct _MVDEC_SESSION
{
    PFILE_OBJECT Owner;
    BOOLEAN Running;
    BOOLEAN Failed;
    BOOLEAN Draining;
    BOOLEAN Ended;

    MVDEC_MEMORY Fifo;
    MVDEC_MEMORY Staging;
    MVDEC_MEMORY Microcode;
    MVDEC_MEMORY Extension;
    MVDEC_MEMORY Workspace;
    MVDEC_MEMORY Sei;
    MVDEC_MEMORY MotionVectors;
    MVDEC_MEMORY Frames[MVDEC_MAX_BUFFERS];
    ULONG BufferCount;

    ULONG Width;
    ULONG Height;
    ULONG AlignedWidth;
    ULONG AlignedHeight;

    ULONG LastWriteOffset;
    ULONG WrapCount;
    ULONGLONG LastProgress;

    MVDEC_READY Ready[MVDEC_MAX_BUFFERS];
    ULONG ReadyHead;
    ULONG ReadyCount;
    ULONG ReadyMask;
    ULONG RecycleMask;

    ULONG FramesDecoded;
    ULONG DecodeErrors;
    ULONG ParserTimeouts;
    NTSTATUS FailureStatus;
    ULONG FailureCommand;
    ULONG FailureSequence;
} MVDEC_SESSION, *PMVDEC_SESSION;

typedef struct _MVDEC_DEVICE
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Lower;
    PDEVICE_OBJECT Physical;
    PCFDT_DRIVER_IO Io;
    BOOLEAN HardwareReady;
    BOOLEAN LinkCreated;

    MVDEC_REGION Dos;
    MVDEC_REGION Parser;
    MVDEC_REGION Ao;
    MVDEC_REGION Hhi;
    MVDEC_REGION Reset;
    MVDEC_REGION Canvas;
    ULONG ParserResetOffset;
    ULONG ParserResetBit;

    ULONG VdecInterruptIndex;
    ULONG ParserInterruptIndex;
    PKINTERRUPT VdecInterrupt;
    PKINTERRUPT ParserInterrupt;
    KSPIN_LOCK InterruptLock;
    BOOLEAN Powered;
    KDPC Dpc;
    KEVENT Event;
    volatile LONG ParserDone;
    volatile LONG VdecInterrupts;
    volatile LONG ParserInterrupts;

    KMUTEX Mutex;
    MVDEC_SESSION Session;
} MVDEC_DEVICE, *PMVDEC_DEVICE;

FORCEINLINE
ULONG
MvdecRead(
    _In_ const MVDEC_REGION *Region,
    _In_ ULONG Offset)
{
    ASSERT(Offset + sizeof(ULONG) <= Region->Length);
    return READ_REGISTER_ULONG((PULONG)(Region->Base + Offset));
}

FORCEINLINE
VOID
MvdecWrite(
    _In_ const MVDEC_REGION *Region,
    _In_ ULONG Offset,
    _In_ ULONG Value)
{
    ASSERT(Offset + sizeof(ULONG) <= Region->Length);
    WRITE_REGISTER_ULONG((PULONG)(Region->Base + Offset), Value);
}

FORCEINLINE
VOID
MvdecUpdate(
    _In_ const MVDEC_REGION *Region,
    _In_ ULONG Offset,
    _In_ ULONG Clear,
    _In_ ULONG Set)
{
    MvdecWrite(Region, Offset, (MvdecRead(Region, Offset) & ~Clear) | Set);
}

NTSTATUS
MvdecSessionStart(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ PFILE_OBJECT Owner);

VOID
MvdecSessionStop(
    _Inout_ PMVDEC_DEVICE Device);

NTSTATUS
MvdecSessionRestart(
    _Inout_ PMVDEC_DEVICE Device);

NTSTATUS
MvdecSessionQueue(
    _Inout_ PMVDEC_DEVICE Device,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _Out_ PULONG StreamOffset);

NTSTATUS
MvdecSessionDrain(
    _Inout_ PMVDEC_DEVICE Device);

NTSTATUS
MvdecSessionWait(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ ULONG TimeoutMs,
    _Out_ MVDEC_WAIT_OUT *Result);

NTSTATUS
MvdecSessionCopyFrame(
    _Inout_ PMVDEC_DEVICE Device,
    _Out_writes_bytes_(Length) PUCHAR Target,
    _In_ ULONG Length,
    _Out_ PULONG Copied);

VOID
MvdecSessionQuery(
    _In_ PMVDEC_DEVICE Device,
    _Out_ MVDEC_QUERY_OUT *Result);
