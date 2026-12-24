/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     User-mode H.264 decoding through \\.\MesonVdec
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <windows.h>

struct _MVDEC_QUERY_OUT;

typedef struct _MVDEC_DECODER MVDEC_DECODER, *PMVDEC_DECODER;

typedef struct _MVDEC_PICTURE
{
    PBYTE Data;
    ULONG Width;
    ULONG Height;
    ULONGLONG Cookie;
    BOOL HasCookie;
    BOOL Damaged;
} MVDEC_PICTURE;

/* The callback owns Picture->Data, which comes from malloc. */
typedef BOOL (*PMVDEC_OUTPUT)(_In_ PVOID Context, _In_ const MVDEC_PICTURE *Picture);

BOOL
MvdecProbe(VOID);

DWORD
MvdecOpen(
    _Out_ PMVDEC_DECODER *Decoder);

VOID
MvdecClose(
    _In_opt_ PMVDEC_DECODER Decoder);

/* Every picture comes with a cookie; only parameter sets alone have none. */
DWORD
MvdecDecode(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_reads_bytes_(Length) const BYTE *Data,
    _In_ ULONG Length,
    _In_opt_ const ULONGLONG *Cookie,
    _In_ PMVDEC_OUTPUT Output,
    _In_ PVOID Context);

/* Gives a picture buffer back for reuse; free() is allowed too. */
VOID
MvdecRelease(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_opt_ PBYTE Data,
    _In_ ULONG Length);

VOID
MvdecReset(
    _Inout_ PMVDEC_DECODER Decoder);

DWORD
MvdecQuery(
    _In_ PMVDEC_DECODER Decoder,
    _Out_ struct _MVDEC_QUERY_OUT *Result);

DWORD
MvdecDrain(
    _Inout_ PMVDEC_DECODER Decoder,
    _In_ PMVDEC_OUTPUT Output,
    _In_ PVOID Context);
