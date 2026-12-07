/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-2.0-only (derived from the Linux rkvdec H.264 backend and the V4L2 H.264 helpers)
 * PURPOSE:     User-mode H.264 decoder front-end for the RKVDEC block, see rkvdec_h264.h
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *              Based on drivers/media/platform/rockchip/rkvdec/rkvdec-h264*.c and drivers/media/v4l2-core/v4l2-h264.c
 *              Copyright (C) 2019 Collabora, Ltd., Boris Brezillon; Copyright (C) 2016 Rockchip Electronics Co., Ltd.
 */

#include "rkvdec_h264.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------------------------------- */
/* Bit reader and NAL splitting                                                                                  */
/* ------------------------------------------------------------------------------------------------------------- */

void
rkh_bits_init(rkh_bits *B, const uint8_t *Buf, size_t Size)
{
    B->Buf = Buf;
    B->Size = Size;
    B->Pos = 0;
    B->Err = 0;
}

static unsigned
Bit(rkh_bits *B)
{
    unsigned V;

    if (B->Pos >= B->Size * 8)
    {
        B->Err = 1;
        return 0;
    }
    V = (B->Buf[B->Pos >> 3] >> (7 - (B->Pos & 7))) & 1;
    B->Pos++;
    return V;
}

uint32_t
rkh_u(rkh_bits *B, unsigned N)
{
    uint32_t V = 0;

    while (N--)
        V = (V << 1) | Bit(B);
    return V;
}

uint32_t
rkh_ue(rkh_bits *B)
{
    unsigned Zeros = 0;
    uint32_t V;

    while (Bit(B) == 0)
    {
        if (B->Err || ++Zeros > 31)
        {
            B->Err = 1;
            return 0;
        }
    }
    V = Zeros ? rkh_u(B, Zeros) : 0;
    return (uint32_t)((1ULL << Zeros) - 1 + V);
}

int32_t
rkh_se(rkh_bits *B)
{
    uint32_t K = rkh_ue(B);

    return (K & 1) ? (int32_t)((K + 1) >> 1) : -(int32_t)(K >> 1);
}

int
rkh_more_rbsp_data(const rkh_bits *B)
{
    size_t Last = B->Size;
    size_t StopBit;
    unsigned Shift = 0;

    while (Last > 0 && B->Buf[Last - 1] == 0)
        Last--;
    if (Last == 0)
        return 0;
    while (((B->Buf[Last - 1] >> Shift) & 1) == 0)
        Shift++;
    StopBit = (Last - 1) * 8 + (7 - Shift);
    return B->Pos < StopBit;
}

int
rkh_nal_next(const uint8_t *Buf, size_t Size, size_t *Pos, rkh_nal *Nal)
{
    size_t I = *Pos, Start, End;

    while (I + 3 <= Size && !(Buf[I] == 0 && Buf[I + 1] == 0 && Buf[I + 2] == 1))
        I++;
    if (I + 3 >= Size)
    {
        *Pos = Size;
        return 0;
    }
    Start = I + 3;
    End = Start;
    while (End + 3 <= Size && !(Buf[End] == 0 && Buf[End + 1] == 0 && (Buf[End + 2] == 1 || Buf[End + 2] == 0)))
        End++;
    if (End + 3 > Size)
        End = Size;
    *Pos = End;
    while (End > Start && Buf[End - 1] == 0)
        End--;
    if (End <= Start)
        return rkh_nal_next(Buf, Size, Pos, Nal);
    Nal->Data = Buf + Start;
    Nal->Size = End - Start;
    Nal->Type = Buf[Start] & 0x1F;
    Nal->RefIdc = (Buf[Start] >> 5) & 3;
    return 1;
}

size_t
rkh_unescape(const uint8_t *Src, size_t Size, uint8_t *Dst)
{
    size_t I, O = 0;
    unsigned Zeros = 0;

    for (I = 0; I < Size; I++)
    {
        if (Zeros >= 2 && Src[I] == 3)
        {
            Zeros = 0;
            continue;
        }
        Dst[O++] = Src[I];
        Zeros = Src[I] == 0 ? Zeros + 1 : 0;
    }
    return O;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Scaling lists                                                                                                 */
/* ------------------------------------------------------------------------------------------------------------- */

static const uint8_t Zigzag4x4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
static const uint8_t Zigzag8x8[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

/* Default lists, in scan order (Table 7-3 / 7-4). */
static const uint8_t Default4x4Intra[16] = { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 };
static const uint8_t Default4x4Inter[16] = { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 };
static const uint8_t Default8x8Intra[64] = {
    6,  10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25,
    25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31,
    31, 31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42
};
static const uint8_t Default8x8Inter[64] = {
    9,  13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22,
    22, 22, 22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27,
    27, 27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35
};

static void
Unscan(uint8_t *Out, const uint8_t *InScan, const uint8_t *Scan, unsigned Count)
{
    unsigned I;

    for (I = 0; I < Count; I++)
        Out[Scan[I]] = InScan[I];
}

/* Parses one scaling_list(); the result is stored in raster order. *UseDefault is set for useDefaultScalingMatrix. */
static void
ParseScalingList(rkh_bits *B, uint8_t *OutRaster, unsigned Size, int *UseDefault)
{
    uint8_t Tmp[64];
    int Last = 8, Next = 8;
    unsigned J;

    *UseDefault = 0;
    for (J = 0; J < Size; J++)
    {
        if (Next != 0)
        {
            Next = (Last + rkh_se(B) + 256) & 255;
            *UseDefault = (J == 0 && Next == 0);
        }
        Tmp[J] = (uint8_t)(Next == 0 ? Last : Next);
        Last = Tmp[J];
    }
    Unscan(OutRaster, Tmp, Size == 16 ? Zigzag4x4 : Zigzag8x8, Size);
}

static void
Default4(uint8_t *Out, unsigned ListIdx)
{
    Unscan(Out, ListIdx < 3 ? Default4x4Intra : Default4x4Inter, Zigzag4x4, 16);
}

static void
Default8(uint8_t *Out, unsigned ListIdx)
{
    Unscan(Out, (ListIdx & 1) ? Default8x8Inter : Default8x8Intra, Zigzag8x8, 64);
}

/* Fall-back rules A (Fb == NULL, defaults) and B (Fb = sequence level lists), Table 7-2. */
static void
ResolveLists(uint16_t Present, uint16_t UseDefault, const uint8_t L4[6][16], const uint8_t L8[6][64],
             const uint8_t Fb4[6][16], const uint8_t Fb8[6][64], uint8_t Out4[6][16], uint8_t Out8[6][64])
{
    unsigned I;

    for (I = 0; I < 6; I++)
    {
        if (Present & (1u << I))
        {
            if (UseDefault & (1u << I))
                Default4(Out4[I], I);
            else
                memcpy(Out4[I], L4[I], 16);
        }
        else if (I == 0 || I == 3)
        {
            if (Fb4)
                memcpy(Out4[I], Fb4[I], 16);
            else
                Default4(Out4[I], I);
        }
        else
            memcpy(Out4[I], Out4[I - 1], 16);
    }
    for (I = 0; I < 6; I++)
    {
        if (Present & (1u << (6 + I)))
        {
            if (UseDefault & (1u << (6 + I)))
                Default8(Out8[I], I);
            else
                memcpy(Out8[I], L8[I], 64);
        }
        else if (I < 2)
        {
            if (Fb8)
                memcpy(Out8[I], Fb8[I], 64);
            else
                Default8(Out8[I], I);
        }
        else
            memcpy(Out8[I], Out8[I - 2], 64);
    }
}

/* ------------------------------------------------------------------------------------------------------------- */
/* SPS / PPS                                                                                                     */
/* ------------------------------------------------------------------------------------------------------------- */

static void
SkipHrd(rkh_bits *B)
{
    uint32_t Cnt = rkh_ue(B) + 1, I;

    rkh_u(B, 8);
    for (I = 0; I < Cnt && I < 32 && !B->Err; I++)
    {
        rkh_ue(B);
        rkh_ue(B);
        rkh_u(B, 1);
    }
    rkh_u(B, 20);
}

static void
ParseVui(rkh_bits *B, rkh_sps *Sps)
{
    if (rkh_u(B, 1))                        /* aspect_ratio_info_present_flag */
    {
        if (rkh_u(B, 8) == 255)
            rkh_u(B, 32);
    }
    if (rkh_u(B, 1))                        /* overscan_info_present_flag */
        rkh_u(B, 1);
    if (rkh_u(B, 1))                        /* video_signal_type_present_flag */
    {
        rkh_u(B, 4);
        if (rkh_u(B, 1))
            rkh_u(B, 24);
    }
    if (rkh_u(B, 1))                        /* chroma_loc_info_present_flag */
    {
        rkh_ue(B);
        rkh_ue(B);
    }
    if (rkh_u(B, 1))                        /* timing_info_present_flag */
    {
        rkh_u(B, 32);
        rkh_u(B, 32);
        rkh_u(B, 1);
    }
    {
        int Nal = (int)rkh_u(B, 1), Vcl;

        if (Nal)
            SkipHrd(B);
        Vcl = (int)rkh_u(B, 1);
        if (Vcl)
            SkipHrd(B);
        if (Nal || Vcl)
            rkh_u(B, 1);                    /* low_delay_hrd_flag */
    }
    rkh_u(B, 1);                            /* pic_struct_present_flag */
    if (rkh_u(B, 1) && !B->Err)             /* bitstream_restriction_flag */
    {
        uint32_t Reorder, MaxDec;

        rkh_u(B, 1);
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
        Reorder = rkh_ue(B);
        MaxDec = rkh_ue(B);
        if (!B->Err)
        {
            Sps->BitstreamRestriction = 1;
            Sps->NumReorderFrames = (uint8_t)(Reorder > 16 ? 16 : Reorder);
            Sps->MaxDecFrameBuffering = (uint8_t)(MaxDec > 16 ? 16 : MaxDec);
        }
    }
}

static int
IsHighProfile(unsigned P)
{
    return P == 100 || P == 110 || P == 122 || P == 244 || P == 44 || P == 83 || P == 86 || P == 118 || P == 128 ||
           P == 138 || P == 139 || P == 134 || P == 135;
}

int
rkh_parse_sps(const uint8_t *Nal, size_t Size, rkh_sps *Sps)
{
    uint8_t *Rbsp;
    size_t Len;
    rkh_bits B;
    uint32_t V;
    unsigned I;
    uint16_t Present = 0, UseDef = 0;
    uint8_t L4[6][16], L8[6][64];

    memset(Sps, 0, sizeof(*Sps));
    if (Size < 5)
        return RKH_ERR_SYNTAX;
    Rbsp = malloc(Size);
    if (!Rbsp)
        return RKH_ERR_NOMEM;
    Len = rkh_unescape(Nal + 1, Size - 1, Rbsp);
    rkh_bits_init(&B, Rbsp, Len);
    memset(L4, 0, sizeof(L4));
    memset(L8, 0, sizeof(L8));

    Sps->ProfileIdc = (uint8_t)rkh_u(&B, 8);
    Sps->ConstraintSetFlags = (uint8_t)(rkh_u(&B, 8) >> 2);     /* set0..set5 -> bits 5..0 */
    {
        uint8_t Flags = Sps->ConstraintSetFlags, Rev = 0;

        for (I = 0; I < 6; I++)                                  /* make bit n = constraint_setN_flag */
            Rev |= (uint8_t)(((Flags >> (5 - I)) & 1) << I);
        Sps->ConstraintSetFlags = Rev;
    }
    Sps->LevelIdc = (uint8_t)rkh_u(&B, 8);
    V = rkh_ue(&B);
    if (V >= RKH_MAX_SPS)
        goto Bad;
    Sps->SpsId = (uint8_t)V;
    Sps->ChromaFormatIdc = 1;
    if (IsHighProfile(Sps->ProfileIdc))
    {
        V = rkh_ue(&B);
        if (V > 3)
            goto Bad;
        Sps->ChromaFormatIdc = (uint8_t)V;
        if (V == 3)
            Sps->SeparateColourPlane = (uint8_t)rkh_u(&B, 1);
        V = rkh_ue(&B);
        if (V > 6)
            goto Bad;
        Sps->BitDepthLumaMinus8 = (uint8_t)V;
        V = rkh_ue(&B);
        if (V > 6)
            goto Bad;
        Sps->BitDepthChromaMinus8 = (uint8_t)V;
        Sps->QpprimeYZeroTransformBypass = (uint8_t)rkh_u(&B, 1);
        Sps->ScalingMatrixPresent = (uint8_t)rkh_u(&B, 1);
        if (Sps->ScalingMatrixPresent)
        {
            unsigned Count = Sps->ChromaFormatIdc != 3 ? 8 : 12;

            for (I = 0; I < Count; I++)
            {
                int UseDefault;

                if (!rkh_u(&B, 1))
                    continue;
                Present |= (uint16_t)(1u << I);
                if (I < 6)
                    ParseScalingList(&B, L4[I], 16, &UseDefault);
                else
                    ParseScalingList(&B, L8[I - 6], 64, &UseDefault);
                if (UseDefault)
                    UseDef |= (uint16_t)(1u << I);
            }
        }
    }
    if (Sps->ScalingMatrixPresent)
        ResolveLists(Present, UseDef, L4, L8, NULL, NULL, Sps->Scaling4x4, Sps->Scaling8x8);
    else
    {
        memset(Sps->Scaling4x4, 16, sizeof(Sps->Scaling4x4));
        memset(Sps->Scaling8x8, 16, sizeof(Sps->Scaling8x8));
    }

    V = rkh_ue(&B);
    if (V > 12)
        goto Bad;
    Sps->Log2MaxFrameNumMinus4 = (uint8_t)V;
    V = rkh_ue(&B);
    if (V > 2)
        goto Bad;
    Sps->PicOrderCntType = (uint8_t)V;
    if (V == 0)
    {
        V = rkh_ue(&B);
        if (V > 12)
            goto Bad;
        Sps->Log2MaxPicOrderCntLsbMinus4 = (uint8_t)V;
    }
    else if (V == 1)
    {
        Sps->DeltaPicOrderAlwaysZero = (uint8_t)rkh_u(&B, 1);
        Sps->OffsetForNonRefPic = rkh_se(&B);
        Sps->OffsetForTopToBottomField = rkh_se(&B);
        V = rkh_ue(&B);
        if (V > 255)
            goto Bad;
        Sps->NumRefFramesInPocCycle = (uint8_t)V;
        for (I = 0; I < V; I++)
            Sps->OffsetForRefFrame[I] = rkh_se(&B);
    }
    V = rkh_ue(&B);
    if (V > 16)
        goto Bad;
    Sps->MaxNumRefFrames = (uint8_t)V;
    Sps->GapsInFrameNumAllowed = (uint8_t)rkh_u(&B, 1);
    V = rkh_ue(&B);
    if (V > 511)
        goto Bad;
    Sps->PicWidthInMbsMinus1 = (uint16_t)V;
    V = rkh_ue(&B);
    if (V > 511)
        goto Bad;
    Sps->PicHeightInMapUnitsMinus1 = (uint16_t)V;
    Sps->FrameMbsOnly = (uint8_t)rkh_u(&B, 1);
    if (!Sps->FrameMbsOnly)
        Sps->MbAdaptiveFrameField = (uint8_t)rkh_u(&B, 1);
    Sps->Direct8x8Inference = (uint8_t)rkh_u(&B, 1);
    Sps->FrameCropping = (uint8_t)rkh_u(&B, 1);
    if (Sps->FrameCropping)
    {
        Sps->CropLeft = (uint16_t)rkh_ue(&B);
        Sps->CropRight = (uint16_t)rkh_ue(&B);
        Sps->CropTop = (uint16_t)rkh_ue(&B);
        Sps->CropBottom = (uint16_t)rkh_ue(&B);
    }
    Sps->VuiPresent = (uint8_t)rkh_u(&B, 1);
    if (B.Err)
        goto Bad;
    if (Sps->VuiPresent)
    {
        ParseVui(&B, Sps);              /* a damaged VUI only loses the optional restriction values */
    }
    free(Rbsp);
    Sps->Valid = 1;
    return RKH_OK;
Bad:
    free(Rbsp);
    memset(Sps, 0, sizeof(*Sps));
    return RKH_ERR_SYNTAX;
}

int
rkh_parse_pps(const uint8_t *Nal, size_t Size, const rkh_sps *SpsArray, rkh_pps *Pps)
{
    uint8_t *Rbsp;
    size_t Len;
    rkh_bits B;
    uint32_t V;
    unsigned I, Chroma = 1;

    memset(Pps, 0, sizeof(*Pps));
    if (Size < 3)
        return RKH_ERR_SYNTAX;
    Rbsp = malloc(Size);
    if (!Rbsp)
        return RKH_ERR_NOMEM;
    Len = rkh_unescape(Nal + 1, Size - 1, Rbsp);
    rkh_bits_init(&B, Rbsp, Len);

    V = rkh_ue(&B);
    if (V >= RKH_MAX_PPS)
        goto Bad;
    Pps->PpsId = (uint8_t)V;
    V = rkh_ue(&B);
    if (V >= RKH_MAX_SPS)
        goto Bad;
    Pps->SpsId = (uint8_t)V;
    if (SpsArray && SpsArray[V].Valid)
        Chroma = SpsArray[V].ChromaFormatIdc;
    Pps->EntropyCodingMode = (uint8_t)rkh_u(&B, 1);
    Pps->BottomFieldPicOrderInFramePresent = (uint8_t)rkh_u(&B, 1);
    V = rkh_ue(&B);
    if (V > 7)
        goto Bad;
    Pps->NumSliceGroupsMinus1 = (uint8_t)V;
    if (V > 0)
    {
        /* FMO / ASO is a Baseline feature the hardware does not implement; keep the id so slices can be rejected. */
        free(Rbsp);
        Pps->Valid = 1;
        return RKH_OK;
    }
    V = rkh_ue(&B);
    if (V > 31)
        goto Bad;
    Pps->NumRefIdxL0DefaultActiveMinus1 = (uint8_t)V;
    V = rkh_ue(&B);
    if (V > 31)
        goto Bad;
    Pps->NumRefIdxL1DefaultActiveMinus1 = (uint8_t)V;
    Pps->WeightedPred = (uint8_t)rkh_u(&B, 1);
    Pps->WeightedBipredIdc = (uint8_t)rkh_u(&B, 2);
    Pps->PicInitQpMinus26 = (int8_t)rkh_se(&B);
    Pps->PicInitQsMinus26 = (int8_t)rkh_se(&B);
    Pps->ChromaQpIndexOffset = (int8_t)rkh_se(&B);
    Pps->DeblockingFilterControlPresent = (uint8_t)rkh_u(&B, 1);
    Pps->ConstrainedIntraPred = (uint8_t)rkh_u(&B, 1);
    Pps->RedundantPicCntPresent = (uint8_t)rkh_u(&B, 1);
    Pps->SecondChromaQpIndexOffset = Pps->ChromaQpIndexOffset;
    if (!B.Err && rkh_more_rbsp_data(&B))
    {
        Pps->Transform8x8Mode = (uint8_t)rkh_u(&B, 1);
        Pps->ScalingMatrixPresent = (uint8_t)rkh_u(&B, 1);
        if (Pps->ScalingMatrixPresent)
        {
            unsigned Count = 6 + ((Chroma != 3) ? 2 : 6) * Pps->Transform8x8Mode;

            for (I = 0; I < Count; I++)
            {
                int UseDefault;

                if (!rkh_u(&B, 1))
                    continue;
                Pps->ListPresent |= (uint16_t)(1u << I);
                if (I < 6)
                    ParseScalingList(&B, Pps->List4x4[I], 16, &UseDefault);
                else
                    ParseScalingList(&B, Pps->List8x8[I - 6], 64, &UseDefault);
                if (UseDefault)
                    Pps->ListUseDefault |= (uint16_t)(1u << I);
            }
        }
        Pps->SecondChromaQpIndexOffset = (int8_t)rkh_se(&B);
    }
    if (B.Err)
        goto Bad;
    free(Rbsp);
    Pps->Valid = 1;
    return RKH_OK;
Bad:
    free(Rbsp);
    memset(Pps, 0, sizeof(*Pps));
    return RKH_ERR_SYNTAX;
}

int
rkh_resolve_scaling(const rkh_sps *Sps, const rkh_pps *Pps, uint8_t Out4x4[6][16], uint8_t Out8x8[6][64])
{
    if (!Pps->ScalingMatrixPresent)
    {
        memcpy(Out4x4, Sps->Scaling4x4, sizeof(Sps->Scaling4x4));
        memcpy(Out8x8, Sps->Scaling8x8, sizeof(Sps->Scaling8x8));
        return Sps->ScalingMatrixPresent;
    }
    ResolveLists(Pps->ListPresent, Pps->ListUseDefault, Pps->List4x4, Pps->List8x8,
                 Sps->ScalingMatrixPresent ? Sps->Scaling4x4 : NULL,
                 Sps->ScalingMatrixPresent ? Sps->Scaling8x8 : NULL, Out4x4, Out8x8);
    return 1;
}

unsigned
rkh_sps_width_mbs(const rkh_sps *Sps)
{
    return (unsigned)Sps->PicWidthInMbsMinus1 + 1;
}

unsigned
rkh_sps_height_mbs(const rkh_sps *Sps)
{
    return ((unsigned)Sps->PicHeightInMapUnitsMinus1 + 1) * (2 - Sps->FrameMbsOnly);
}

void
rkh_sps_crop_rect(const rkh_sps *Sps, unsigned *X, unsigned *Y, unsigned *W, unsigned *H)
{
    unsigned ChromaArrayType = Sps->SeparateColourPlane ? 0 : Sps->ChromaFormatIdc;
    unsigned UnitX = ChromaArrayType == 0 ? 1 : (ChromaArrayType == 3 ? 1 : 2);
    unsigned UnitY = (ChromaArrayType == 0 ? 1 : (ChromaArrayType == 1 ? 2 : 1)) * (2 - Sps->FrameMbsOnly);
    unsigned FullW = rkh_sps_width_mbs(Sps) * 16, FullH = rkh_sps_height_mbs(Sps) * 16;
    unsigned L = Sps->CropLeft * UnitX, R = Sps->CropRight * UnitX, T = Sps->CropTop * UnitY,
             Bt = Sps->CropBottom * UnitY;

    if (L + R >= FullW || T + Bt >= FullH)
        L = R = T = Bt = 0;
    *X = L;
    *Y = T;
    *W = FullW - L - R;
    *H = FullH - T - Bt;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Slice header                                                                                                  */
/* ------------------------------------------------------------------------------------------------------------- */

int
rkh_parse_slice_header(const uint8_t *Nal, size_t Size, const rkh_sps *SpsArray, const rkh_pps *PpsArray,
                       rkh_slice_header *Sh)
{
    uint8_t *Rbsp;
    size_t Len;
    rkh_bits B;
    uint32_t V;
    const rkh_pps *Pps;
    const rkh_sps *Sps;
    unsigned I, ChromaArrayType;
    int Ret = RKH_ERR_SYNTAX;

    memset(Sh, 0, sizeof(*Sh));
    if (Size < 2)
        return RKH_ERR_SYNTAX;
    Rbsp = malloc(Size);
    if (!Rbsp)
        return RKH_ERR_NOMEM;
    Sh->NalUnitType = Nal[0] & 0x1F;
    Sh->NalRefIdc = (Nal[0] >> 5) & 3;
    Sh->Idr = Sh->NalUnitType == 5;
    Len = rkh_unescape(Nal + 1, Size - 1, Rbsp);
    rkh_bits_init(&B, Rbsp, Len);

    Sh->FirstMbInSlice = rkh_ue(&B);
    V = rkh_ue(&B);
    if (V > 9)
        goto Out;
    Sh->SliceType = (uint8_t)(V % 5);
    V = rkh_ue(&B);
    if (V >= RKH_MAX_PPS || !PpsArray[V].Valid)
    {
        Ret = RKH_ERR_STATE;
        goto Out;
    }
    Sh->PpsId = (uint8_t)V;
    Pps = &PpsArray[V];
    if (!SpsArray[Pps->SpsId].Valid)
    {
        Ret = RKH_ERR_STATE;
        goto Out;
    }
    Sps = &SpsArray[Pps->SpsId];
    ChromaArrayType = Sps->SeparateColourPlane ? 0 : Sps->ChromaFormatIdc;
    if (Pps->NumSliceGroupsMinus1 > 0)
    {
        Ret = RKH_ERR_UNSUPPORTED;
        goto Out;
    }
    if (Sps->SeparateColourPlane)
        Sh->ColourPlaneId = (uint8_t)rkh_u(&B, 2);
    Sh->FrameNum = rkh_u(&B, Sps->Log2MaxFrameNumMinus4 + 4u);
    if (!Sps->FrameMbsOnly)
    {
        Sh->FieldPic = (uint8_t)rkh_u(&B, 1);
        if (Sh->FieldPic)
            Sh->BottomField = (uint8_t)rkh_u(&B, 1);
    }
    if (Sh->Idr)
        Sh->IdrPicId = rkh_ue(&B);
    if (Sps->PicOrderCntType == 0)
    {
        Sh->PicOrderCntLsb = rkh_u(&B, Sps->Log2MaxPicOrderCntLsbMinus4 + 4u);
        if (Pps->BottomFieldPicOrderInFramePresent && !Sh->FieldPic)
            Sh->DeltaPicOrderCntBottom = rkh_se(&B);
    }
    if (Sps->PicOrderCntType == 1 && !Sps->DeltaPicOrderAlwaysZero)
    {
        Sh->DeltaPicOrderCnt[0] = rkh_se(&B);
        if (Pps->BottomFieldPicOrderInFramePresent && !Sh->FieldPic)
            Sh->DeltaPicOrderCnt[1] = rkh_se(&B);
    }
    if (Pps->RedundantPicCntPresent)
        Sh->RedundantPicCnt = rkh_ue(&B);
    if (Sh->SliceType == RKH_SLICE_B)
        Sh->DirectSpatialMvPred = (uint8_t)rkh_u(&B, 1);
    Sh->NumRefIdxL0ActiveMinus1 = Pps->NumRefIdxL0DefaultActiveMinus1;
    Sh->NumRefIdxL1ActiveMinus1 = Pps->NumRefIdxL1DefaultActiveMinus1;
    if (Sh->SliceType == RKH_SLICE_P || Sh->SliceType == RKH_SLICE_SP || Sh->SliceType == RKH_SLICE_B)
    {
        Sh->NumRefIdxActiveOverride = (uint8_t)rkh_u(&B, 1);
        if (Sh->NumRefIdxActiveOverride)
        {
            V = rkh_ue(&B);
            if (V > 31)
                goto Out;
            Sh->NumRefIdxL0ActiveMinus1 = (uint8_t)V;
            if (Sh->SliceType == RKH_SLICE_B)
            {
                V = rkh_ue(&B);
                if (V > 31)
                    goto Out;
                Sh->NumRefIdxL1ActiveMinus1 = (uint8_t)V;
            }
        }
    }
    /* ref_pic_list_modification (nal_unit_type 20 / MVC is not handled here) */
    if (Sh->SliceType != RKH_SLICE_I && Sh->SliceType != RKH_SLICE_SI)
    {
        unsigned Lists = Sh->SliceType == RKH_SLICE_B ? 2 : 1, L;

        for (L = 0; L < Lists; L++)
        {
            Sh->RefPicListModificationFlag[L] = (uint8_t)rkh_u(&B, 1);
            if (!Sh->RefPicListModificationFlag[L])
                continue;
            for (;;)
            {
                V = rkh_ue(&B);
                if (V == 3 || B.Err)
                    break;
                if (V > 2 || Sh->NumRefPicListMods[L] > 66)
                    goto Out;
                rkh_ue(&B);
                Sh->NumRefPicListMods[L]++;
            }
        }
    }
    if ((Pps->WeightedPred && (Sh->SliceType == RKH_SLICE_P || Sh->SliceType == RKH_SLICE_SP)) ||
        (Pps->WeightedBipredIdc == 1 && Sh->SliceType == RKH_SLICE_B))
    {
        unsigned Lists = Sh->SliceType == RKH_SLICE_B ? 2 : 1, L;

        Sh->HasPredWeightTable = 1;
        Sh->LumaLog2WeightDenom = (uint8_t)rkh_ue(&B);
        if (ChromaArrayType != 0)
            Sh->ChromaLog2WeightDenom = (uint8_t)rkh_ue(&B);
        for (L = 0; L < Lists; L++)
        {
            unsigned N = (L == 0 ? Sh->NumRefIdxL0ActiveMinus1 : Sh->NumRefIdxL1ActiveMinus1) + 1u;

            for (I = 0; I < N && !B.Err; I++)
            {
                if (rkh_u(&B, 1))
                {
                    rkh_se(&B);
                    rkh_se(&B);
                }
                if (ChromaArrayType != 0 && rkh_u(&B, 1))
                {
                    rkh_se(&B);
                    rkh_se(&B);
                    rkh_se(&B);
                    rkh_se(&B);
                }
            }
        }
    }
    if (Sh->NalRefIdc != 0)
    {
        if (Sh->Idr)
        {
            Sh->NoOutputOfPriorPics = (uint8_t)rkh_u(&B, 1);
            Sh->LongTermReferenceFlag = (uint8_t)rkh_u(&B, 1);
        }
        else
        {
            Sh->AdaptiveRefPicMarkingMode = (uint8_t)rkh_u(&B, 1);
            if (Sh->AdaptiveRefPicMarkingMode)
            {
                for (;;)
                {
                    uint32_t Op = rkh_ue(&B);

                    if (Op == 0 || B.Err)
                        break;
                    if (Op > 6 || Sh->NumMmco >= RKH_MAX_MMCO)
                        goto Out;
                    Sh->Mmco[Sh->NumMmco].Op = (uint8_t)Op;
                    if (Op == 1 || Op == 3)
                        Sh->Mmco[Sh->NumMmco].A = rkh_ue(&B);
                    if (Op == 2)
                        Sh->Mmco[Sh->NumMmco].A = rkh_ue(&B);
                    if (Op == 3 || Op == 6)
                        Sh->Mmco[Sh->NumMmco].B = rkh_ue(&B);
                    if (Op == 4)
                        Sh->Mmco[Sh->NumMmco].A = rkh_ue(&B);
                    Sh->NumMmco++;
                }
            }
        }
    }
    if (Pps->EntropyCodingMode && Sh->SliceType != RKH_SLICE_I && Sh->SliceType != RKH_SLICE_SI)
        Sh->CabacInitIdc = (uint8_t)rkh_ue(&B);
    Sh->SliceQpDelta = rkh_se(&B);
    if (Sh->SliceType == RKH_SLICE_SP || Sh->SliceType == RKH_SLICE_SI)
    {
        if (Sh->SliceType == RKH_SLICE_SP)
            Sh->SpForSwitch = (uint8_t)rkh_u(&B, 1);
        Sh->SliceQsDelta = rkh_se(&B);
    }
    if (Pps->DeblockingFilterControlPresent)
    {
        Sh->DisableDeblockingFilterIdc = (uint8_t)rkh_ue(&B);
        if (Sh->DisableDeblockingFilterIdc != 1)
        {
            Sh->SliceAlphaC0OffsetDiv2 = (int8_t)rkh_se(&B);
            Sh->SliceBetaOffsetDiv2 = (int8_t)rkh_se(&B);
        }
    }
    if (!B.Err)
        Ret = RKH_OK;
Out:
    free(Rbsp);
    return Ret;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Reference list builder (port of v4l2-h264.c)                                                                  */
/* ------------------------------------------------------------------------------------------------------------- */

void
rkh_init_reflist_builder(rkh_reflist_builder *B, const rkh_decode_params *P, const rkh_sps *Sps)
{
    int CurFrameNum = P->FrameNum, MaxFrameNum = 1 << (Sps->Log2MaxFrameNumMinus4 + 4);
    unsigned I;

    memset(B, 0, sizeof(*B));
    if (!P->FieldPic)
    {
        B->CurPicOrderCount = P->BottomFieldOrderCnt < P->TopFieldOrderCnt ? P->BottomFieldOrderCnt
                                                                           : P->TopFieldOrderCnt;
        B->CurPicFields = RKH_FRAME_REF;
    }
    else if (P->BottomField)
    {
        B->CurPicOrderCount = P->BottomFieldOrderCnt;
        B->CurPicFields = RKH_BOTTOM_FIELD_REF;
    }
    else
    {
        B->CurPicOrderCount = P->TopFieldOrderCnt;
        B->CurPicFields = RKH_TOP_FIELD_REF;
    }

    for (I = 0; I < RKH_NUM_DPB; I++)
    {
        const rkh_dpb_entry *E = &P->Dpb[I];

        if (!(E->Flags & RKH_DPB_FLAG_ACTIVE))
            continue;
        if (E->Flags & RKH_DPB_FLAG_LONG_TERM)
            B->Refs[I].Longterm = 1;
        /* Frame_num wraparound, 8.2.4.1; for long term references frame_num holds long_term_frame_idx. */
        if (!B->Refs[I].Longterm && E->FrameNum > CurFrameNum)
            B->Refs[I].FrameNum = (int)E->FrameNum - MaxFrameNum;
        else
            B->Refs[I].FrameNum = E->FrameNum;
        B->Refs[I].TopFieldOrderCnt = E->TopFieldOrderCnt;
        B->Refs[I].BottomFieldOrderCnt = E->BottomFieldOrderCnt;

        if (B->CurPicFields == RKH_FRAME_REF)
        {
            B->UnorderedReflist[B->NumValid].Index = (uint8_t)I;
            B->UnorderedReflist[B->NumValid].Fields = RKH_FRAME_REF;
            B->NumValid++;
            continue;
        }
        if (E->Fields & RKH_TOP_FIELD_REF)
        {
            B->UnorderedReflist[B->NumValid].Index = (uint8_t)I;
            B->UnorderedReflist[B->NumValid].Fields = RKH_TOP_FIELD_REF;
            B->NumValid++;
        }
        if (E->Fields & RKH_BOTTOM_FIELD_REF)
        {
            B->UnorderedReflist[B->NumValid].Index = (uint8_t)I;
            B->UnorderedReflist[B->NumValid].Fields = RKH_BOTTOM_FIELD_REF;
            B->NumValid++;
        }
    }
    for (I = B->NumValid; I < RKH_REF_LIST_LEN; I++)
        B->UnorderedReflist[I].Index = (uint8_t)I;
}

static int32_t
GetPoc(const rkh_reflist_builder *B, const rkh_reference *Ref)
{
    switch (Ref->Fields)
    {
        case RKH_FRAME_REF:
            return B->Refs[Ref->Index].TopFieldOrderCnt < B->Refs[Ref->Index].BottomFieldOrderCnt
                       ? B->Refs[Ref->Index].TopFieldOrderCnt
                       : B->Refs[Ref->Index].BottomFieldOrderCnt;
        case RKH_TOP_FIELD_REF:
            return B->Refs[Ref->Index].TopFieldOrderCnt;
        case RKH_BOTTOM_FIELD_REF:
            return B->Refs[Ref->Index].BottomFieldOrderCnt;
    }
    return 0;
}

static int
CmpP(const rkh_reflist_builder *B, const rkh_reference *A, const rkh_reference *C)
{
    unsigned Ia = A->Index, Ic = C->Index;

    if (B->Refs[Ia].Longterm != B->Refs[Ic].Longterm)
        return !B->Refs[Ia].Longterm ? -1 : 1;     /* short term first */
    /* Short term: descending (wrapped) frame_num; long term: ascending. */
    if (!B->Refs[Ia].Longterm)
        return B->Refs[Ic].FrameNum < B->Refs[Ia].FrameNum ? -1 : 1;
    return B->Refs[Ia].FrameNum < B->Refs[Ic].FrameNum ? -1 : 1;
}

static int
CmpB0(const rkh_reflist_builder *B, const rkh_reference *A, const rkh_reference *C)
{
    unsigned Ia = A->Index, Ic = C->Index;
    int32_t Pa, Pc;

    if (B->Refs[Ia].Longterm != B->Refs[Ic].Longterm)
        return !B->Refs[Ia].Longterm ? -1 : 1;
    if (B->Refs[Ia].Longterm)
        return B->Refs[Ia].FrameNum < B->Refs[Ic].FrameNum ? -1 : 1;
    Pa = GetPoc(B, A);
    Pc = GetPoc(B, C);
    /* POC < cur in descending order, then POC > cur in ascending order. */
    if ((Pa < B->CurPicOrderCount) != (Pc < B->CurPicOrderCount))
        return Pa < Pc ? -1 : 1;
    if (Pa < B->CurPicOrderCount)
        return Pc < Pa ? -1 : 1;
    return Pa < Pc ? -1 : 1;
}

static int
CmpB1(const rkh_reflist_builder *B, const rkh_reference *A, const rkh_reference *C)
{
    unsigned Ia = A->Index, Ic = C->Index;
    int32_t Pa, Pc;

    if (B->Refs[Ia].Longterm != B->Refs[Ic].Longterm)
        return !B->Refs[Ia].Longterm ? -1 : 1;
    if (B->Refs[Ia].Longterm)
        return B->Refs[Ia].FrameNum < B->Refs[Ic].FrameNum ? -1 : 1;
    Pa = GetPoc(B, A);
    Pc = GetPoc(B, C);
    /* POC > cur in ascending order, then POC < cur in descending order. */
    if ((Pa < B->CurPicOrderCount) != (Pc < B->CurPicOrderCount))
        return Pc < Pa ? -1 : 1;
    if (Pa < B->CurPicOrderCount)
        return Pc < Pa ? -1 : 1;
    return Pa < Pc ? -1 : 1;
}

typedef int (*rkh_cmp)(const rkh_reflist_builder *, const rkh_reference *, const rkh_reference *);

static void
SortList(const rkh_reflist_builder *B, rkh_reference *List, rkh_cmp Cmp)
{
    unsigned I, J;

    for (I = 1; I < B->NumValid; I++)
    {
        rkh_reference X = List[I];

        for (J = I; J > 0 && Cmp(B, &List[J - 1], &X) > 0; J--)
            List[J] = List[J - 1];
        List[J] = X;
    }
}

/* Alternate top/bottom field references starting with the current parity (fields only). */
static void
ReorderFieldReflist(const rkh_reflist_builder *B, rkh_reference *List)
{
    rkh_reference Tmp[RKH_REF_LIST_LEN];
    unsigned Lt, I = 0, J = 0, K = 0;

    memcpy(Tmp, List, sizeof(Tmp[0]) * B->NumValid);
    for (Lt = 0; Lt <= 1; Lt++)
    {
        do
        {
            for (; I < B->NumValid && B->Refs[Tmp[I].Index].Longterm == Lt; I++)
            {
                if (Tmp[I].Fields == B->CurPicFields)
                {
                    List[K++] = Tmp[I++];
                    break;
                }
            }
            for (; J < B->NumValid && B->Refs[Tmp[J].Index].Longterm == Lt; J++)
            {
                if (Tmp[J].Fields != B->CurPicFields)
                {
                    List[K++] = Tmp[J++];
                    break;
                }
            }
        } while ((I < B->NumValid && B->Refs[Tmp[I].Index].Longterm == Lt) ||
                 (J < B->NumValid && B->Refs[Tmp[J].Index].Longterm == Lt));
    }
}

void
rkh_build_p_ref_list(const rkh_reflist_builder *B, rkh_reference *List)
{
    memcpy(List, B->UnorderedReflist, sizeof(B->UnorderedReflist[0]) * B->NumValid);
    SortList(B, List, CmpP);
    if (B->CurPicFields != RKH_FRAME_REF)
        ReorderFieldReflist(B, List);
}

void
rkh_build_b_ref_lists(const rkh_reflist_builder *B, rkh_reference *B0, rkh_reference *B1)
{
    memcpy(B0, B->UnorderedReflist, sizeof(B->UnorderedReflist[0]) * B->NumValid);
    SortList(B, B0, CmpB0);
    memcpy(B1, B->UnorderedReflist, sizeof(B->UnorderedReflist[0]) * B->NumValid);
    SortList(B, B1, CmpB1);
    if (B->CurPicFields != RKH_FRAME_REF)
    {
        ReorderFieldReflist(B, B0);
        ReorderFieldReflist(B, B1);
    }
    /* Lists with more than one entry that come out identical get their first two B1 entries swapped. */
    if (B->NumValid > 1 && !memcmp(B1, B0, sizeof(B1[0]) * B->NumValid))
    {
        rkh_reference T = B1[0];

        B1[0] = B1[1];
        B1[1] = T;
    }
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Hardware tables and registers (port of rkvdec-h264.c / rkvdec-h264-common.c)                                  */
/* ------------------------------------------------------------------------------------------------------------- */

void
rkh_set_bw_field(uint32_t *Buf, unsigned Offset, unsigned Len, uint32_t Value)
{
    unsigned Bit_ = Offset % 32, Word = Offset / 32;
    uint64_t Mask = (((Len >= 64) ? ~0ULL : ((1ULL << Len) - 1))) << Bit_;
    uint64_t Val = ((uint64_t)Value << Bit_) & Mask;

    Buf[Word] &= ~(uint32_t)Mask;
    Buf[Word] |= (uint32_t)Val;
    if (Bit_ + Len > 32)
    {
        Buf[Word + 1] &= ~(uint32_t)(Mask >> 32);
        Buf[Word + 1] |= (uint32_t)(Val >> 32);
    }
}

uint32_t
rkh_get_bw_field(const uint32_t *Buf, unsigned Offset, unsigned Len)
{
    unsigned Bit_ = Offset % 32, Word = Offset / 32;
    uint64_t V = Buf[Word];

    if (Bit_ + Len > 32)
        V |= (uint64_t)Buf[Word + 1] << 32;
    V >>= Bit_;
    return (uint32_t)(V & (Len >= 32 ? 0xFFFFFFFFu : ((1u << Len) - 1)));
}

#define W(Buf, Off, Len, Val)   rkh_set_bw_field((Buf), (Off), (Len), (uint32_t)(Val))

void
rkh_assemble_hw_pps(rkh_priv_tbl *Tbl, uint32_t TblPhys, const rkh_run *Run, const rkh_pps *Pps)
{
    const rkh_sps *Sps = Run->Sps;
    const rkh_dpb_entry *Dpb = Run->Params->Dpb;
    uint32_t *Ps;
    unsigned I;

    /* The hardware indexes the packet array by the PPS id: 32 bytes per entry. */
    Ps = Tbl->ParamSet[Pps->PpsId];
    memset(Ps, 0, 32);

    /* sps */
    W(Ps, 0, 4, Sps->SpsId);
    W(Ps, 4, 8, Sps->ProfileIdc);
    W(Ps, 12, 1, (Sps->ConstraintSetFlags >> 3) & 1);
    W(Ps, 13, 2, Sps->ChromaFormatIdc);
    W(Ps, 15, 3, Sps->BitDepthLumaMinus8);
    W(Ps, 18, 3, Sps->BitDepthChromaMinus8);
    W(Ps, 21, 1, Sps->QpprimeYZeroTransformBypass);
    W(Ps, 22, 4, Sps->Log2MaxFrameNumMinus4);
    W(Ps, 26, 5, Sps->MaxNumRefFrames);
    W(Ps, 31, 2, Sps->PicOrderCntType);
    W(Ps, 33, 4, Sps->Log2MaxPicOrderCntLsbMinus4);
    W(Ps, 37, 1, Sps->DeltaPicOrderAlwaysZero);
    W(Ps, 38, 9, Sps->PicWidthInMbsMinus1 + 1);
    W(Ps, 47, 9, Sps->PicHeightInMapUnitsMinus1 + 1);
    W(Ps, 56, 1, Sps->FrameMbsOnly);
    W(Ps, 57, 1, Sps->MbAdaptiveFrameField);
    W(Ps, 58, 1, Sps->Direct8x8Inference);

    /* pps */
    W(Ps, 128, 8, Pps->PpsId);
    W(Ps, 136, 5, Pps->SpsId);
    W(Ps, 141, 1, Pps->EntropyCodingMode);
    W(Ps, 142, 1, Pps->BottomFieldPicOrderInFramePresent);
    W(Ps, 143, 5, Pps->NumRefIdxL0DefaultActiveMinus1);
    W(Ps, 148, 5, Pps->NumRefIdxL1DefaultActiveMinus1);
    W(Ps, 153, 1, Pps->WeightedPred);
    W(Ps, 154, 2, Pps->WeightedBipredIdc);
    W(Ps, 156, 7, (int32_t)Pps->PicInitQpMinus26);
    W(Ps, 163, 6, (int32_t)Pps->PicInitQsMinus26);
    W(Ps, 169, 5, (int32_t)Pps->ChromaQpIndexOffset);
    W(Ps, 174, 1, Pps->DeblockingFilterControlPresent);
    W(Ps, 175, 1, Pps->ConstrainedIntraPred);
    W(Ps, 176, 1, Pps->RedundantPicCntPresent);
    W(Ps, 177, 1, Pps->Transform8x8Mode);
    W(Ps, 178, 5, (int32_t)Pps->SecondChromaQpIndexOffset);
    W(Ps, 183, 1, Run->ScalingPresent);
    W(Ps, 184, 32, TblPhys + (uint32_t)offsetof(rkh_priv_tbl, ScalingList));
    for (I = 0; I < RKH_NUM_DPB; I++)
        W(Ps, 216 + I, 1, (Dpb[I].Flags & RKH_DPB_FLAG_LONG_TERM) ? 1 : 0);
}

void
rkh_assemble_hw_scaling_list(const rkh_run *Run, rkh_hw_scaling_list *List)
{
    if (!Run->ScalingPresent)
        return;
    memcpy(List->List4x4, Run->Scaling4x4, sizeof(List->List4x4));
    memcpy(List->List8x8, Run->Scaling8x8, sizeof(List->List8x8));
}

void
rkh_assemble_hw_rps(const rkh_reflist_builder *Builder, const rkh_run *Run, const rkh_reflists *Lists, uint32_t *Rps)
{
    const rkh_dpb_entry *Dpb = Run->Params->Dpb;
    unsigned I, J;

    memset(Rps, 0, RKH_RPS_WORDS * sizeof(uint32_t));

    /* An inactive DPB entry keeps frame number 0 ... which the hardware would take for a real picture; Linux
     * leaves it at 0 as well, so the entry must simply never be referenced by a list. */
    for (I = 0; I < RKH_NUM_DPB; I++)
    {
        if (!(Dpb[I].Flags & RKH_DPB_FLAG_ACTIVE))
            continue;
        W(Rps, I * 16, 16, (uint32_t)Builder->Refs[I].FrameNum);
    }

    for (J = 0; J < 3; J++)
    {
        for (I = 0; I < Builder->NumValid; I++)
        {
            const rkh_reference *Ref = J == 0 ? &Lists->P[I] : (J == 1 ? &Lists->B0[I] : &Lists->B1[I]);
            unsigned Valid, Bottom;

            if (Ref->Index >= RKH_NUM_DPB)
                continue;
            Valid = Run->RefBufValid[Ref->Index] ? 1 : 0;
            Bottom = Ref->Fields == RKH_BOTTOM_FIELD_REF;
            W(Rps, 288 + J * 7 * 32 + I * 7, 5, Ref->Index | (Valid << 4));
            W(Rps, 293 + J * 7 * 32 + I * 7, 1, Bottom);
        }
    }
}

void
rkh_frame_geometry(const rkh_sps *Sps, rkh_frame_geom *G)
{
    unsigned Mbs = rkh_sps_width_mbs(Sps) * rkh_sps_height_mbs(Sps);

    /* The V4L2 driver sees a width/height rounded to 16 (frmsize step) and bytesperline == width. */
    G->HorStride = rkh_sps_width_mbs(Sps) * 16;
    G->VerStride = rkh_sps_height_mbs(Sps) * 16;
    G->YVirStride = G->HorStride * G->VerStride;
    G->YuvVirStride = Sps->ChromaFormatIdc == 0 ? G->YVirStride : G->YVirStride + G->YVirStride / 2;
    /* rkvdec_colmv_size(): 128 bytes per macroblock appended after the picture; the block finds it by itself. */
    G->FrameBytes = G->YuvVirStride + 128 * Mbs;
}

static void
SetPocReg(uint32_t *Regs, uint32_t Poc, unsigned Id, int Bottom)
{
    if (!Bottom)
    {
        if (Id <= 7)
            Regs[RKH_REG_REF0_14_POC + Id * 2] = Poc;
        else if (Id <= 14)
            Regs[RKH_REG_REF15_29_POC + (Id - 8) * 2 + 1] = Poc;
        else if (Id == 15)
            Regs[RKH_REG_REF30_POC] = Poc;
    }
    else
    {
        if (Id <= 6)
            Regs[RKH_REG_REF0_14_POC + Id * 2 + 1] = Poc;
        else if (Id <= 14)
            Regs[RKH_REG_REF15_29_POC + (Id - 7) * 2] = Poc;
        else if (Id == 15)
            Regs[RKH_REG_REF31_POC] = Poc;
    }
}

void
rkh_config_registers(uint32_t Regs[RKH_REG_DWORDS], const rkh_run *Run, const rkh_config *Cfg)
{
    const rkh_decode_params *P = Run->Params;
    unsigned I;

    memset(Regs, 0, RKH_REG_DWORDS * sizeof(uint32_t));
    Regs[RKH_REG_SYSCTRL] = 1u << 20;                           /* dec_mode = H264 */
    Regs[RKH_REG_PICPAR] = ((Cfg->Geom.HorStride / 16) & 0x1FF) | (1u << 11) |
                           (((Cfg->Geom.HorStride / 16) & 0x1FF) << 12) | (0x7FFu << 21);
    Regs[RKH_REG_STRM_RLC_BASE] = Cfg->StreamPhys;
    Regs[RKH_REG_RLCWRITE_BASE] = Cfg->StreamPhys;
    Regs[RKH_REG_STREAM_LEN] = Cfg->StreamLen;
    Regs[RKH_REG_CABACTBL_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkh_priv_tbl, CabacTable);
    Regs[RKH_REG_DECOUT_BASE] = Cfg->DstPhys;
    Regs[RKH_REG_Y_VIRSTRIDE] = (Cfg->Geom.YVirStride / 16) & 0xFFFFF;
    Regs[RKH_REG_YUV_VIRSTRIDE] = (Cfg->Geom.YuvVirStride / 16) & 0x1FFFFF;

    for (I = 0; I < RKH_NUM_DPB; I++)
    {
        const rkh_dpb_entry *E = &P->Dpb[I];
        uint32_t Ref = Run->RefBufValid[I] ? Run->RefAddr[I] : Cfg->DstPhys;
        uint32_t Base = (Ref & ~0xFu) | ((E->Flags & RKH_DPB_FLAG_FIELD) ? 1u : 0u) |
                        ((E->Fields & RKH_TOP_FIELD_REF) ? 2u : 0u) | ((E->Fields & RKH_BOTTOM_FIELD_REF) ? 4u : 0u) |
                        ((E->Flags & RKH_DPB_FLAG_ACTIVE) ? 8u : 0u);

        if (I < RKH_NUM_DPB - 1)
            Regs[RKH_REG_REF0_14_BASE + I] = Base;
        else
            Regs[RKH_REG_REF15_BASE] = Base;
        SetPocReg(Regs, (uint32_t)E->TopFieldOrderCnt, I, 0);
        SetPocReg(Regs, (uint32_t)E->BottomFieldOrderCnt, I, 1);
    }
    Regs[RKH_REG_CUR_POC] = (uint32_t)P->TopFieldOrderCnt;
    Regs[RKH_REG_CUR_POC1] = (uint32_t)P->BottomFieldOrderCnt;
    Regs[RKH_REG_PPS_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkh_priv_tbl, ParamSet);
    Regs[RKH_REG_RPS_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkh_priv_tbl, Rps);
    Regs[RKH_REG_ERRORINFO_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkh_priv_tbl, ErrInfo);
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Decoder: POC, DPB, picture decode                                                                             */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkh_frame
{
    int InUse;                  /* the picture still matters (reference or waiting for output) */
    rkvdec_buf Buf;             /* allocated lazily, kept for reuse */
    int Ref;                    /* 0 unused, 1 short term, 2 long term */
    int FrameNum;
    int LongIdx;
    int32_t Top, Bot, Poc;
    int NeededForOutput;
    unsigned DecodeIdx;
    uint32_t HwUs;
    char Type;
} rkh_frame;

struct rkh_dec
{
    rkvdec_os Os;
    int Cached;
    rkh_sps Sps[RKH_MAX_SPS];
    rkh_pps Pps[RKH_MAX_PPS];

    rkh_sps Act;
    int ActValid;
    rkh_frame_geom Geom;
    unsigned DpbSize;
    rkh_frame Fr[RKH_MAX_FRAMES];

    rkvdec_buf Priv;
    rkvdec_buf Stream;
    size_t StreamLen;

    int HavePending;
    rkh_slice_header First, Last;
    uint8_t PpsUsed[RKH_MAX_PPS];

    int Started;
    int PrevPocMsb, PrevPocLsb;
    int PrevFrameNumOffset, PrevFrameNum, PrevRefFrameNum;
    int MaxLongIdx;             /* -1 = no long-term frame indices */

    unsigned DecodeIdx, OutIdx;
    rkh_stats Stats;
    unsigned MaxPictures;
    char Err[256];

    rkh_output_cb Cb;
    void *CbUser;
    void (*Trace)(void *User, const char *Msg);
    void *TraceUser;
    void (*RegHook)(void *User, const uint32_t *Regs, const rkh_priv_tbl *Tbl);
    void *RegHookUser;
};

static void
Trace(rkh_dec *D, const char *Fmt, ...)
{
    char Msg[256];
    va_list Ap;

    if (!D->Trace)
        return;
    va_start(Ap, Fmt);
    vsnprintf(Msg, sizeof(Msg), Fmt, Ap);
    va_end(Ap);
    D->Trace(D->TraceUser, Msg);
}

static int
Fail(rkh_dec *D, int Code, const char *Fmt, ...)
{
    va_list Ap;

    va_start(Ap, Fmt);
    vsnprintf(D->Err, sizeof(D->Err), Fmt, Ap);
    va_end(Ap);
    return Code;
}

const char *
rkh_dec_error(const rkh_dec *Dec)
{
    return Dec->Err;
}

const rkh_stats *
rkh_dec_stats(const rkh_dec *Dec)
{
    return &Dec->Stats;
}

void
rkh_dec_set_max_pictures(rkh_dec *Dec, unsigned Max)
{
    Dec->MaxPictures = Max;
}

void
rkh_dec_set_trace(rkh_dec *Dec, void (*Fn)(void *User, const char *Msg), void *User)
{
    Dec->Trace = Fn;
    Dec->TraceUser = User;
}

void
rkh_dec_set_reg_hook(rkh_dec *Dec, void (*Hook)(void *User, const uint32_t *Regs, const rkh_priv_tbl *Tbl),
                     void *User)
{
    Dec->RegHook = Hook;
    Dec->RegHookUser = User;
}

rkh_dec *
rkh_dec_create(const rkvdec_os *Os, int Cached)
{
    rkh_dec *D = calloc(1, sizeof(*D));

    if (!D)
        return NULL;
    D->Os = *Os;
    D->Cached = Cached;
    D->MaxLongIdx = -1;
    return D;
}

static void
FreeFrames(rkh_dec *D)
{
    unsigned I;

    for (I = 0; I < RKH_MAX_FRAMES; I++)
    {
        if (D->Fr[I].Buf.Virt)
            D->Os.Free(D->Os.Ctx, &D->Fr[I].Buf);
        memset(&D->Fr[I], 0, sizeof(D->Fr[I]));
    }
}

void
rkh_dec_destroy(rkh_dec *Dec)
{
    if (!Dec)
        return;
    FreeFrames(Dec);
    if (Dec->Priv.Virt)
        Dec->Os.Free(Dec->Os.Ctx, &Dec->Priv);
    if (Dec->Stream.Virt)
        Dec->Os.Free(Dec->Os.Ctx, &Dec->Stream);
    free(Dec);
}

static int
Emit(rkh_dec *D, rkh_frame *F)
{
    rkh_out_frame O;
    int Ret = 0;
    unsigned X, Y, Wd, Ht;

    rkh_sps_crop_rect(&D->Act, &X, &Y, &Wd, &Ht);
    memset(&O, 0, sizeof(O));
    O.Data = F->Buf.Virt;
    O.HorStride = D->Geom.HorStride;
    O.VerStride = D->Geom.VerStride;
    O.CropX = X;
    O.CropY = Y;
    O.Width = Wd;
    O.Height = Ht;
    O.Monochrome = D->Act.ChromaFormatIdc == 0;
    O.Poc = F->Poc;
    O.DecodeIndex = F->DecodeIdx;
    O.OutputIndex = D->OutIdx++;
    O.SliceType = F->Type;
    O.IsRef = F->Ref != 0;
    O.HwUs = F->HwUs;
    D->Stats.Output++;
    F->NeededForOutput = 0;
    if (D->Cb)
        Ret = D->Cb(D->CbUser, &O);
    if (!F->Ref)
        F->InUse = 0;
    return Ret;
}

/* Outputs the waiting picture with the lowest POC; returns 1 if one was output, 0 if none was waiting, <0 on a
 * callback error. */
static int
Bump(rkh_dec *D)
{
    rkh_frame *Best = NULL;
    unsigned I;
    int Ret;

    for (I = 0; I < RKH_MAX_FRAMES; I++)
    {
        rkh_frame *F = &D->Fr[I];

        if (F->InUse && F->NeededForOutput && (!Best || F->Poc < Best->Poc))
            Best = F;
    }
    if (!Best)
        return 0;
    Ret = Emit(D, Best);
    return Ret < 0 ? Ret : (Ret ? -1 : 1);
}

static int
FlushOutput(rkh_dec *D)
{
    int R;

    while ((R = Bump(D)) > 0)
        ;
    return R;
}

static unsigned
Fullness(const rkh_dec *D)
{
    unsigned I, N = 0;

    for (I = 0; I < RKH_MAX_FRAMES; I++)
        if (D->Fr[I].InUse)
            N++;
    return N;
}

static void
Cleanup(rkh_dec *D)
{
    unsigned I;

    for (I = 0; I < RKH_MAX_FRAMES; I++)
        if (D->Fr[I].InUse && !D->Fr[I].Ref && !D->Fr[I].NeededForOutput)
            D->Fr[I].InUse = 0;
}

static unsigned
LevelMaxDpbMbs(const rkh_sps *S)
{
    switch (S->LevelIdc)
    {
        case 9: return 396;
        case 10: return 396;
        case 11: return (S->ConstraintSetFlags & 8) && (S->ProfileIdc == 66 || S->ProfileIdc == 77 || S->ProfileIdc == 88)
                            ? 396 : 900;
        case 12: case 13: case 20: return 2376;
        case 21: return 4752;
        case 22: case 30: return 8100;
        case 31: return 18000;
        case 32: return 20480;
        case 40: case 41: return 32768;
        case 42: return 34816;
        case 50: return 110400;
        case 51: case 52: return 184320;
        default: return 696320;
    }
}

static unsigned
ComputeDpbSize(const rkh_sps *S)
{
    unsigned Mbs = rkh_sps_width_mbs(S) * rkh_sps_height_mbs(S), N = LevelMaxDpbMbs(S) / Mbs;

    if (N > 16)
        N = 16;
    if (S->BitstreamRestriction)
        N = S->MaxDecFrameBuffering;
    if (N < S->MaxNumRefFrames)
        N = S->MaxNumRefFrames;
    if (N < 1)
        N = 1;
    return N;
}

static int
EnsureBuf(rkh_dec *D, rkvdec_buf *B, size_t Size)
{
    if (D->Os.Alloc(D->Os.Ctx, Size, D->Cached, B) != 0)
        return Fail(D, RKH_ERR_NOMEM, "buffer allocation of %lu bytes failed", (unsigned long)Size);
    return RKH_OK;
}

/* Makes Sps the active sequence: flushes and reallocates when the picture geometry or DPB size changes. */
static int
Activate(rkh_dec *D, const rkh_sps *S)
{
    rkh_frame_geom G;
    unsigned Size = ComputeDpbSize(S);
    int R;

    rkh_frame_geometry(S, &G);
    if (D->ActValid && D->Geom.FrameBytes == G.FrameBytes && D->Geom.HorStride == G.HorStride && D->DpbSize == Size)
    {
        D->Act = *S;
        return RKH_OK;
    }
    if (D->ActValid)
    {
        R = FlushOutput(D);
        if (R < 0)
            return Fail(D, RKH_ERR_STATE, "output callback failed");
        FreeFrames(D);
    }
    if (!D->Priv.Virt)
    {
        rkh_priv_tbl *T;

        R = EnsureBuf(D, &D->Priv, sizeof(rkh_priv_tbl));
        if (R)
            return R;
        T = (rkh_priv_tbl *)D->Priv.Virt;
        memcpy(T->CabacTable, rkvdec_h264_cabac_table, sizeof(T->CabacTable));
        D->Os.Sync(D->Os.Ctx, &D->Priv, 0, sizeof(T->CabacTable), RKVDEC_SYNC_TO_DEVICE);
    }
    if (!D->Stream.Virt)
    {
        R = EnsureBuf(D, &D->Stream, 512 * 1024);
        if (R)
            return R;
    }
    D->Act = *S;
    D->ActValid = 1;
    D->Geom = G;
    D->DpbSize = Size;
    Trace(D, "sequence %ux%u mbs, dpb size %u, frame buffer %u bytes", rkh_sps_width_mbs(S), rkh_sps_height_mbs(S),
          Size, G.FrameBytes);
    return RKH_OK;
}

static rkh_frame *
GetFrame(rkh_dec *D)
{
    unsigned I, Allocated = 0;

    for (I = 0; I < RKH_MAX_FRAMES; I++)
        if (!D->Fr[I].InUse && D->Fr[I].Buf.Virt)
            return &D->Fr[I];
    for (I = 0; I < RKH_MAX_FRAMES; I++)
        if (D->Fr[I].Buf.Virt)
            Allocated++;
    if (Allocated >= D->DpbSize + 2)
        return NULL;
    for (I = 0; I < RKH_MAX_FRAMES; I++)
    {
        if (!D->Fr[I].Buf.Virt)
        {
            if (EnsureBuf(D, &D->Fr[I].Buf, D->Geom.FrameBytes))
                return NULL;
            return &D->Fr[I];
        }
    }
    return NULL;
}

static int
AppendSlice(rkh_dec *D, const rkh_nal *Nal)
{
    size_t Need = D->StreamLen + Nal->Size + 3 + 64;

    if (Need > D->Stream.Size)
    {
        rkvdec_buf New;
        size_t Size = D->Stream.Size * 2;

        while (Size < Need)
            Size *= 2;
        if (EnsureBuf(D, &New, Size))
            return RKH_ERR_NOMEM;
        memcpy(New.Virt, D->Stream.Virt, D->StreamLen);
        D->Os.Free(D->Os.Ctx, &D->Stream);
        D->Stream = New;
    }
    D->Stream.Virt[D->StreamLen++] = 0;
    D->Stream.Virt[D->StreamLen++] = 0;
    D->Stream.Virt[D->StreamLen++] = 1;
    memcpy(D->Stream.Virt + D->StreamLen, Nal->Data, Nal->Size);
    D->StreamLen += Nal->Size;
    return RKH_OK;
}

/* 8.2.1 picture order count for frames. */
static void
ComputePoc(rkh_dec *D, const rkh_sps *S, const rkh_slice_header *H, int *FrameNumOffset, int *PocMsb, int32_t *Top,
           int32_t *Bot)
{
    int MaxFrameNum = 1 << (S->Log2MaxFrameNumMinus4 + 4);

    *PocMsb = 0;
    *FrameNumOffset = 0;
    if (S->PicOrderCntType == 0)
    {
        int MaxLsb = 1 << (S->Log2MaxPicOrderCntLsbMinus4 + 4);
        int PrevMsb = H->Idr ? 0 : D->PrevPocMsb, PrevLsb = H->Idr ? 0 : D->PrevPocLsb;
        int Lsb = (int)H->PicOrderCntLsb;

        if (Lsb < PrevLsb && PrevLsb - Lsb >= MaxLsb / 2)
            *PocMsb = PrevMsb + MaxLsb;
        else if (Lsb > PrevLsb && Lsb - PrevLsb > MaxLsb / 2)
            *PocMsb = PrevMsb - MaxLsb;
        else
            *PocMsb = PrevMsb;
        *Top = *PocMsb + Lsb;
        *Bot = *Top + H->DeltaPicOrderCntBottom;
        return;
    }
    if (H->Idr)
        *FrameNumOffset = 0;
    else if (D->PrevFrameNum > (int)H->FrameNum)
        *FrameNumOffset = D->PrevFrameNumOffset + MaxFrameNum;
    else
        *FrameNumOffset = D->PrevFrameNumOffset;

    if (S->PicOrderCntType == 1)
    {
        int Abs = S->NumRefFramesInPocCycle ? *FrameNumOffset + (int)H->FrameNum : 0;
        int32_t Expected = 0;

        if (H->NalRefIdc == 0 && Abs > 0)
            Abs--;
        if (Abs > 0)
        {
            int Cycle = (Abs - 1) / S->NumRefFramesInPocCycle, InCycle = (Abs - 1) % S->NumRefFramesInPocCycle, I;
            int32_t DeltaPerCycle = 0;

            for (I = 0; I < S->NumRefFramesInPocCycle; I++)
                DeltaPerCycle += S->OffsetForRefFrame[I];
            Expected = Cycle * DeltaPerCycle;
            for (I = 0; I <= InCycle; I++)
                Expected += S->OffsetForRefFrame[I];
        }
        if (H->NalRefIdc == 0)
            Expected += S->OffsetForNonRefPic;
        *Top = Expected + H->DeltaPicOrderCnt[0];
        *Bot = *Top + S->OffsetForTopToBottomField + H->DeltaPicOrderCnt[1];
        return;
    }
    {
        int Temp = 0;

        if (!H->Idr)
            Temp = H->NalRefIdc == 0 ? 2 * (*FrameNumOffset + (int)H->FrameNum) - 1
                                     : 2 * (*FrameNumOffset + (int)H->FrameNum);
        *Top = *Bot = Temp;
    }
}

static int
FrameNumWrap(const rkh_dec *D, const rkh_frame *F, int CurFrameNum)
{
    return F->FrameNum > CurFrameNum ? F->FrameNum - (1 << (D->Act.Log2MaxFrameNumMinus4 + 4)) : F->FrameNum;
}

/* 8.2.5 reference picture marking for a just decoded frame. Returns 1 if the picture carried MMCO 5. */
static int
MarkReference(rkh_dec *D, rkh_frame *Cur, const rkh_slice_header *H)
{
    unsigned I, K;
    int Mmco5 = 0, CurIsLong = 0;

    if (H->Idr)
    {
        for (I = 0; I < RKH_MAX_FRAMES; I++)
            if (&D->Fr[I] != Cur)
                D->Fr[I].Ref = 0;
        if (H->LongTermReferenceFlag)
        {
            CurIsLong = 1;
            Cur->LongIdx = 0;
            D->MaxLongIdx = 0;
        }
        else
            D->MaxLongIdx = -1;
    }
    else if (H->AdaptiveRefPicMarkingMode)
    {
        for (K = 0; K < H->NumMmco; K++)
        {
            const rkh_mmco *M = &H->Mmco[K];
            int PicNumX = (int)H->FrameNum - ((int)M->A + 1);

            switch (M->Op)
            {
                case 1:
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].Ref == 1 &&
                            FrameNumWrap(D, &D->Fr[I], (int)H->FrameNum) == PicNumX)
                            D->Fr[I].Ref = 0;
                    break;
                case 2:
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].Ref == 2 &&
                            D->Fr[I].LongIdx == (int)M->A)
                            D->Fr[I].Ref = 0;
                    break;
                case 3:
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].Ref == 2 &&
                            D->Fr[I].LongIdx == (int)M->B)
                            D->Fr[I].Ref = 0;
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].Ref == 1 &&
                            FrameNumWrap(D, &D->Fr[I], (int)H->FrameNum) == PicNumX)
                        {
                            D->Fr[I].Ref = 2;
                            D->Fr[I].LongIdx = (int)M->B;
                        }
                    break;
                case 4:
                    D->MaxLongIdx = (int)M->A - 1;
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].Ref == 2 &&
                            D->Fr[I].LongIdx > D->MaxLongIdx)
                            D->Fr[I].Ref = 0;
                    break;
                case 5:
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur)
                            D->Fr[I].Ref = 0;
                    D->MaxLongIdx = -1;
                    Mmco5 = 1;
                    break;
                case 6:
                    for (I = 0; I < RKH_MAX_FRAMES; I++)
                        if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].Ref == 2 &&
                            D->Fr[I].LongIdx == (int)M->B)
                            D->Fr[I].Ref = 0;
                    CurIsLong = 1;
                    Cur->LongIdx = (int)M->B;
                    break;
            }
        }
    }
    else
    {
        unsigned Short = 0, Long = 0;
        int MaxRef = D->Act.MaxNumRefFrames > 0 ? D->Act.MaxNumRefFrames : 1;
        rkh_frame *Oldest = NULL;

        for (I = 0; I < RKH_MAX_FRAMES; I++)
        {
            rkh_frame *F = &D->Fr[I];

            if (F == Cur || !F->InUse || !F->Ref)
                continue;
            if (F->Ref == 1)
            {
                Short++;
                if (!Oldest || FrameNumWrap(D, F, (int)H->FrameNum) < FrameNumWrap(D, Oldest, (int)H->FrameNum))
                    Oldest = F;
            }
            else
                Long++;
        }
        if (Short + Long >= (unsigned)MaxRef && Oldest)
            Oldest->Ref = 0;
    }
    Cur->Ref = CurIsLong ? 2 : 1;
    return Mmco5;
}

static int
DecodePicture(rkh_dec *D)
{
    const rkh_slice_header *H = &D->First;
    const rkh_pps *Pps = &D->Pps[H->PpsId];
    const rkh_sps *S = &D->Sps[Pps->SpsId];
    rkh_frame *Cur;
    rkh_decode_params *Params;
    rkh_run Run;
    rkh_reflist_builder Builder;
    rkh_reflists Lists;
    rkh_config Cfg;
    rkh_priv_tbl *Tbl;
    uint32_t Regs[RKH_REG_DWORDS];
    rkvdec_decode_result Res;
    int32_t Top, Bot;
    int FrameNumOffset, PocMsb, R, Mmco5, N = 0;
    unsigned I;
    int MaxFrameNum = 1 << (S->Log2MaxFrameNumMinus4 + 4);

    if (!S->FrameMbsOnly || H->FieldPic)
        return Fail(D, RKH_ERR_UNSUPPORTED, "interlaced H.264 (frame_mbs_only_flag=0 / PAFF / MBAFF) is not supported");
    if (S->BitDepthLumaMinus8 != 0 || S->BitDepthChromaMinus8 != 0)
        return Fail(D, RKH_ERR_UNSUPPORTED, "%u-bit H.264 is not supported (8-bit only)", S->BitDepthLumaMinus8 + 8u);
    if (S->ChromaFormatIdc > 1 || S->SeparateColourPlane)
        return Fail(D, RKH_ERR_UNSUPPORTED, "chroma_format_idc %u%s is not supported (4:2:0 and 4:0:0 only)",
                    S->ChromaFormatIdc, S->SeparateColourPlane ? " with separate planes" : "");
    if (H->SliceType == RKH_SLICE_SP || H->SliceType == RKH_SLICE_SI)
        return Fail(D, RKH_ERR_UNSUPPORTED, "SP/SI slices are not supported");
    if (S->PicWidthInMbsMinus1 + 1 > 511 || rkh_sps_height_mbs(S) > 511)
        return Fail(D, RKH_ERR_UNSUPPORTED, "picture too large");

    R = Activate(D, S);
    if (R)
        return R;

    /* frame_num gap detection (8.2.5.2): not handled. */
    if (D->Started && !H->Idr && (int)H->FrameNum != D->PrevRefFrameNum &&
        (int)H->FrameNum != (D->PrevRefFrameNum + 1) % MaxFrameNum)
        return Fail(D, RKH_ERR_UNSUPPORTED, "gap in frame_num (%u after %d) is not supported", H->FrameNum,
                    D->PrevRefFrameNum);

    ComputePoc(D, S, H, &FrameNumOffset, &PocMsb, &Top, &Bot);

    Cleanup(D);
    Cur = GetFrame(D);
    if (!Cur)
        return Fail(D, RKH_ERR_STATE, "no free frame buffer (DPB overflow)");
    memset(&Cur->Ref, 0, sizeof(*Cur) - offsetof(rkh_frame, Ref));
    Cur->FrameNum = (int)H->FrameNum;
    Cur->Top = Top;
    Cur->Bot = Bot;
    Cur->Poc = Top < Bot ? Top : Bot;
    Cur->DecodeIdx = D->DecodeIdx;
    Cur->Type = H->SliceType == RKH_SLICE_I ? 'I' : (H->SliceType == RKH_SLICE_B ? 'B' : 'P');

    /* DPB entries: every picture currently marked as a reference. An IDR picture references nothing. */
    Params = calloc(1, sizeof(*Params));
    if (!Params)
        return RKH_ERR_NOMEM;
    memset(&Run, 0, sizeof(Run));
    if (!H->Idr)
    {
        for (I = 0; I < RKH_MAX_FRAMES && N < RKH_NUM_DPB; I++)
        {
            rkh_frame *F = &D->Fr[I];
            rkh_dpb_entry *E = &Params->Dpb[N];

            if (F == Cur || !F->InUse || !F->Ref)
                continue;
            E->FrameNum = (uint16_t)(F->Ref == 2 ? F->LongIdx : F->FrameNum);
            E->PicNum = E->FrameNum;
            E->Fields = RKH_FRAME_REF;
            E->TopFieldOrderCnt = F->Top;
            E->BottomFieldOrderCnt = F->Bot;
            E->Flags = RKH_DPB_FLAG_VALID | RKH_DPB_FLAG_ACTIVE | (F->Ref == 2 ? RKH_DPB_FLAG_LONG_TERM : 0);
            Run.RefBufValid[N] = 1;
            Run.RefAddr[N] = F->Buf.Phys;
            N++;
        }
    }
    Params->FrameNum = (uint16_t)H->FrameNum;
    Params->TopFieldOrderCnt = Top;
    Params->BottomFieldOrderCnt = Bot;

    Run.Params = Params;
    Run.Sps = S;
    Run.Pps = Pps;
    Run.ScalingPresent = rkh_resolve_scaling(S, Pps, Run.Scaling4x4, Run.Scaling8x8);

    rkh_init_reflist_builder(&Builder, Params, S);
    memset(&Lists, 0, sizeof(Lists));
    rkh_build_p_ref_list(&Builder, Lists.P);
    rkh_build_b_ref_lists(&Builder, Lists.B0, Lists.B1);

    Tbl = (rkh_priv_tbl *)D->Priv.Virt;
    rkh_assemble_hw_scaling_list(&Run, &Tbl->ScalingList);
    for (I = 0; I < RKH_MAX_PPS; I++)
        if (D->PpsUsed[I])
            rkh_assemble_hw_pps(Tbl, D->Priv.Phys, &Run, &D->Pps[I]);
    rkh_assemble_hw_rps(&Builder, &Run, &Lists, Tbl->Rps);

    memset(&Cfg, 0, sizeof(Cfg));
    Cfg.StreamPhys = D->Stream.Phys;
    Cfg.StreamLen = (uint32_t)D->StreamLen;
    Cfg.TblPhys = D->Priv.Phys;
    Cfg.DstPhys = Cur->Buf.Phys;
    Cfg.Geom = D->Geom;
    rkh_config_registers(Regs, &Run, &Cfg);
    if (D->RegHook)
        D->RegHook(D->RegHookUser, Regs, Tbl);

    memset(D->Stream.Virt + D->StreamLen, 0, 64);
    D->Os.Sync(D->Os.Ctx, &D->Stream, 0, D->StreamLen + 64, RKVDEC_SYNC_TO_DEVICE);
    D->Os.Sync(D->Os.Ctx, &D->Priv, offsetof(rkh_priv_tbl, ScalingList),
               offsetof(rkh_priv_tbl, ErrInfo) - offsetof(rkh_priv_tbl, ScalingList), RKVDEC_SYNC_TO_DEVICE);

    memset(&Res, 0, sizeof(Res));
    R = D->Os.Decode(D->Os.Ctx, Regs, RKH_REG_DWORDS, 2000, &Res);
    free(Params);
    if (R != 0)
        return Fail(D, RKH_ERR_HW, "hardware decode of picture %u failed (code %d, status 0x%08x, %s)",
                    D->DecodeIdx, R, (unsigned)Res.IntStatus, Res.TimedOut ? "timeout" : "error/not ready");
    D->Os.Sync(D->Os.Ctx, &Cur->Buf, 0, D->Geom.YuvVirStride, RKVDEC_SYNC_FROM_DEVICE);
    Cur->HwUs = Res.ElapsedUs;
    D->Stats.HwUsTotal += Res.ElapsedUs;
    D->Stats.Pictures++;
    D->DecodeIdx++;
    Trace(D, "pic %u type %c frame_num %u poc %d/%d refs %d hw %u us", Cur->DecodeIdx, Cur->Type, H->FrameNum,
          (int)Top, (int)Bot, N, (unsigned)Res.ElapsedUs);

    /* Post-decode: marking, DPB output ("bumping", C.4.5). */
    Cur->InUse = 1;
    Mmco5 = 0;
    if (H->NalRefIdc != 0)
        Mmco5 = MarkReference(D, Cur, H);
    if (H->Idr || Mmco5)
    {
        /* All earlier pictures leave the DPB; no_output_of_prior_pics is deliberately not honoured. */
        Cur->InUse = 0;
        R = FlushOutput(D);
        Cur->InUse = 1;
        if (R < 0)
            return Fail(D, RKH_ERR_STATE, "output callback failed");
        for (I = 0; I < RKH_MAX_FRAMES; I++)
            if (&D->Fr[I] != Cur)
                D->Fr[I].Ref = 0;
        Cleanup(D);
    }
    if (Mmco5)
    {
        int32_t T = Top < Bot ? Top : Bot;

        Cur->Top -= T;
        Cur->Bot -= T;
        Cur->Poc = Cur->Top < Cur->Bot ? Cur->Top : Cur->Bot;
        Cur->FrameNum = 0;
    }
    Cur->NeededForOutput = 1;
    Cleanup(D);

    if (H->NalRefIdc == 0)
    {
        /* C.4.5.2: a non-reference picture with the lowest POC goes straight out when the DPB is full. */
        if (Fullness(D) - 1 >= D->DpbSize)
        {
            int Lowest = 1;

            for (I = 0; I < RKH_MAX_FRAMES; I++)
                if (&D->Fr[I] != Cur && D->Fr[I].InUse && D->Fr[I].NeededForOutput && D->Fr[I].Poc < Cur->Poc)
                    Lowest = 0;
            if (Lowest)
            {
                if (Emit(D, Cur) != 0)
                    return Fail(D, RKH_ERR_STATE, "output callback failed");
                goto UpdateState;
            }
        }
    }
    while (Fullness(D) > D->DpbSize)
    {
        R = Bump(D);
        if (R < 0)
            return Fail(D, RKH_ERR_STATE, "output callback failed");
        if (R == 0)
            break;
        Cleanup(D);
    }

UpdateState:
    D->Started = 1;
    if (Mmco5)
    {
        D->PrevFrameNumOffset = 0;
        D->PrevFrameNum = 0;
        D->PrevPocMsb = 0;
        D->PrevPocLsb = Cur->Top;
        D->PrevRefFrameNum = 0;
    }
    else
    {
        D->PrevFrameNumOffset = FrameNumOffset;
        D->PrevFrameNum = (int)H->FrameNum;
        if (H->NalRefIdc != 0)
        {
            D->PrevPocMsb = PocMsb;
            D->PrevPocLsb = (int)H->PicOrderCntLsb;
            D->PrevRefFrameNum = (int)H->FrameNum;
        }
    }
    return RKH_OK;
}

static int
FinishPicture(rkh_dec *D)
{
    int R;

    if (!D->HavePending)
        return RKH_OK;
    D->HavePending = 0;
    if (D->MaxPictures && D->Stats.Pictures >= D->MaxPictures)
    {
        D->StreamLen = 0;
        memset(D->PpsUsed, 0, sizeof(D->PpsUsed));
        return RKH_OK;
    }
    R = DecodePicture(D);
    D->StreamLen = 0;
    memset(D->PpsUsed, 0, sizeof(D->PpsUsed));
    return R;
}

/* 7.4.1.2.4: does Cur start a new primary coded picture? */
static int
IsNewPicture(const rkh_dec *D, const rkh_slice_header *P, const rkh_slice_header *C)
{
    const rkh_sps *S = &D->Sps[D->Pps[C->PpsId].SpsId];

    if (P->FrameNum != C->FrameNum || P->PpsId != C->PpsId || P->FieldPic != C->FieldPic ||
        P->BottomField != C->BottomField)
        return 1;
    if ((P->NalRefIdc == 0) != (C->NalRefIdc == 0))
        return 1;
    if (S->PicOrderCntType == 0 &&
        (P->PicOrderCntLsb != C->PicOrderCntLsb || P->DeltaPicOrderCntBottom != C->DeltaPicOrderCntBottom))
        return 1;
    if (S->PicOrderCntType == 1 &&
        (P->DeltaPicOrderCnt[0] != C->DeltaPicOrderCnt[0] || P->DeltaPicOrderCnt[1] != C->DeltaPicOrderCnt[1]))
        return 1;
    if (P->Idr != C->Idr || (P->Idr && P->IdrPicId != C->IdrPicId))
        return 1;
    return 0;
}

int
rkh_dec_decode(rkh_dec *D, const uint8_t *Data, size_t Size, rkh_output_cb Cb, void *User)
{
    size_t Pos = 0;
    rkh_nal Nal;
    int R;

    D->Cb = Cb;
    D->CbUser = User;
    while (rkh_nal_next(Data, Size, &Pos, &Nal))
    {
        switch (Nal.Type)
        {
            case 1:
            case 5:
            {
                rkh_slice_header H;

                if (D->MaxPictures && D->Stats.Pictures >= D->MaxPictures)
                    break;
                R = rkh_parse_slice_header(Nal.Data, Nal.Size, D->Sps, D->Pps, &H);
                if (R == RKH_ERR_STATE)
                    return Fail(D, R, "slice refers to a missing SPS/PPS");
                if (R == RKH_ERR_UNSUPPORTED)
                    return Fail(D, R, "slice groups (FMO) are not supported");
                if (R)
                    return Fail(D, R, "malformed slice header");
                if (H.RedundantPicCnt > 0)
                    break;                  /* redundant slices are ignored */
                if (D->HavePending && IsNewPicture(D, &D->Last, &H))
                {
                    R = FinishPicture(D);
                    if (R)
                        return R;
                }
                if (!D->HavePending)
                {
                    D->First = H;
                    D->HavePending = 1;
                    D->StreamLen = 0;
                    memset(D->PpsUsed, 0, sizeof(D->PpsUsed));
                    if (!D->Stream.Virt)
                    {
                        R = EnsureBuf(D, &D->Stream, 512 * 1024);
                        if (R)
                            return R;
                    }
                }
                D->Last = H;
                D->PpsUsed[H.PpsId] = 1;
                R = AppendSlice(D, &Nal);
                if (R)
                    return Fail(D, R, "out of memory for the stream buffer");
                break;
            }
            case 7:
            {
                rkh_sps S;

                R = FinishPicture(D);
                if (R)
                    return R;
                R = rkh_parse_sps(Nal.Data, Nal.Size, &S);
                if (R)
                    return Fail(D, R, "malformed SPS");
                D->Sps[S.SpsId] = S;
                break;
            }
            case 8:
            {
                rkh_pps P;

                R = FinishPicture(D);
                if (R)
                    return R;
                R = rkh_parse_pps(Nal.Data, Nal.Size, D->Sps, &P);
                if (R)
                    return Fail(D, R, "malformed PPS");
                D->Pps[P.PpsId] = P;
                break;
            }
            case 6:
            case 9:
            case 10:
            case 11:
                R = FinishPicture(D);
                if (R)
                    return R;
                break;
            default:
                break;
        }
    }
    return RKH_OK;
}

int
rkh_dec_flush(rkh_dec *D, rkh_output_cb Cb, void *User)
{
    int R;

    D->Cb = Cb;
    D->CbUser = User;
    R = FinishPicture(D);
    if (R)
        return R;
    if (FlushOutput(D) < 0)
        return Fail(D, RKH_ERR_STATE, "output callback failed");
    return RKH_OK;
}
