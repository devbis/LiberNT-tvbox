/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel/user interface of the \\.\MesonVdec device
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define MVDEC_USER_PATH L"\\\\.\\MesonVdec"

#define FILE_DEVICE_MVDEC       0x8329
#define IOCTL_MVDEC_START       CTL_CODE(FILE_DEVICE_MVDEC, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MVDEC_QUEUE       CTL_CODE(FILE_DEVICE_MVDEC, 0x801, METHOD_IN_DIRECT, FILE_ANY_ACCESS)
#define IOCTL_MVDEC_DRAIN       CTL_CODE(FILE_DEVICE_MVDEC, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MVDEC_WAIT        CTL_CODE(FILE_DEVICE_MVDEC, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MVDEC_COPY_FRAME  CTL_CODE(FILE_DEVICE_MVDEC, 0x804, METHOD_OUT_DIRECT, FILE_ANY_ACCESS)
#define IOCTL_MVDEC_RESTART     CTL_CODE(FILE_DEVICE_MVDEC, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MVDEC_QUERY       CTL_CODE(FILE_DEVICE_MVDEC, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define MVDEC_CODEC_H264        1

#define MVDEC_MAX_UNIT          (4UL * 1024 * 1024)
#define MVDEC_MAX_WAIT_MS       1000

typedef struct _MVDEC_START_IN
{
    ULONG Codec;
} MVDEC_START_IN;

typedef struct _MVDEC_WAIT_IN
{
    ULONG TimeoutMs;
} MVDEC_WAIT_IN;

typedef enum _MVDEC_EVENT
{
    MvdecEventNone,
    MvdecEventFrame,
    MvdecEventEnd,
    MvdecEventFailed
} MVDEC_EVENT;

typedef struct _MVDEC_WAIT_OUT
{
    ULONG Event;
    ULONG Width;
    ULONG Height;
    ULONG StreamOffset;
    ULONG Damaged;
} MVDEC_WAIT_OUT;

typedef struct _MVDEC_QUERY_OUT
{
    ULONG Firmware;
    ULONG FifoLevel;
    ULONG BufferCount;
    ULONG FramesDecoded;
    ULONG DecodeErrors;
    ULONG VdecInterrupts;
    ULONG ParserInterrupts;
    ULONG ParserTimeouts;
    ULONG FailureStatus;
    ULONG FailureCommand;
    ULONG FailureSequence;
} MVDEC_QUERY_OUT;
