/*
 * PROJECT:     LiberNT Amlogic Meson infrared receiver driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NEC remote control protocol decoder, fed with the time between two edges of the signal
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define NEC_LEADER_MARK_US      9000
#define NEC_LEADER_SPACE_US     4500
#define NEC_REPEAT_SPACE_US     2250
#define NEC_BIT_MARK_US         560
#define NEC_ZERO_SPACE_US       560
#define NEC_ONE_SPACE_US        1690
#define NEC_FRAME_BITS          32

typedef enum _NEC_EVENT
{
    NecEventNone,
    NecEventFrame,
    NecEventRepeat
} NEC_EVENT;

typedef enum _NEC_STATE
{
    NecStateIdle,
    NecStateLeaderSpace,
    NecStateBitMark,
    NecStateBitSpace
} NEC_STATE;

typedef struct _NEC_DECODER
{
    NEC_STATE State;
    ULONG BitCount;
    ULONG Frame;
} NEC_DECODER, *PNEC_DECODER;

FORCEINLINE
BOOLEAN
NecIsNear(
    _In_ ULONG Duration,
    _In_ ULONG Nominal,
    _In_ ULONG Tolerance)
{
    return Duration + Tolerance >= Nominal && Duration <= Nominal + Tolerance;
}

/* The bits arrive least significant first: address low, address high, command, inverted command */
FORCEINLINE
NEC_EVENT
NecDecodeEdge(
    _Inout_ PNEC_DECODER Decoder,
    _In_ ULONG Duration)
{
    NEC_STATE State = Decoder->State;

    if (NecIsNear(Duration, NEC_LEADER_MARK_US, 1500))
    {
        Decoder->State = NecStateLeaderSpace;
        return NecEventNone;
    }

    Decoder->State = NecStateIdle;
    switch (State)
    {
        case NecStateLeaderSpace:
            if (NecIsNear(Duration, NEC_REPEAT_SPACE_US, 500))
                return NecEventRepeat;
            if (NecIsNear(Duration, NEC_LEADER_SPACE_US, 900))
            {
                Decoder->BitCount = 0;
                Decoder->Frame = 0;
                Decoder->State = NecStateBitMark;
            }
            break;

        case NecStateBitMark:
            if (NecIsNear(Duration, NEC_BIT_MARK_US, 300))
                Decoder->State = NecStateBitSpace;
            break;

        case NecStateBitSpace:
            if (NecIsNear(Duration, NEC_ONE_SPACE_US, 500))
                Decoder->Frame |= 1UL << Decoder->BitCount;
            else if (!NecIsNear(Duration, NEC_ZERO_SPACE_US, 300))
                break;
            if (++Decoder->BitCount < NEC_FRAME_BITS)
            {
                Decoder->State = NecStateBitMark;
                break;
            }
            if ((((Decoder->Frame >> 16) ^ (Decoder->Frame >> 24)) & 0xFF) == 0xFF)
                return NecEventFrame;
            break;

        case NecStateIdle:
            break;
    }
    return NecEventNone;
}
