/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-2.0-only (derived from the Linux rkvdec HEVC backend)
 * PURPOSE:     User-mode HEVC decoder front-end for the RKVDEC block, see rkvdec_hevc.h
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *              Based on drivers/media/platform/rockchip/rkvdec/rkvdec-hevc.c and rkvdec-hevc-common.c
 *              Copyright (C) 2023 Collabora, Ltd., Sebastian Fricke; Copyright (C) 2019 Collabora, Ltd., Boris
 *              Brezillon; Copyright (C) 2016 Rockchip Electronics Co., Ltd., Jeffy Chen
 */

#include "rkvdec_hevc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W(Buf, Off, Len, Val)   rkh_set_bw_field((Buf), (Off), (Len), (uint32_t)(Val))

/* ------------------------------------------------------------------------------------------------------------- */
/* NAL splitting                                                                                                 */
/* ------------------------------------------------------------------------------------------------------------- */

int
rkhv_nal_next(const uint8_t *Buf, size_t Size, size_t *Pos, rkhv_nal *Nal)
{
    rkh_nal N;

    while (rkh_nal_next(Buf, Size, Pos, &N))
    {
        if (N.Size < 3 || (N.Data[0] & 0x80))
            continue;                       /* too short / forbidden_zero_bit set */
        Nal->Data = N.Data;
        Nal->Size = N.Size;
        Nal->Type = (N.Data[0] >> 1) & 0x3F;
        Nal->LayerId = ((N.Data[0] & 1) << 5) | (N.Data[1] >> 3);
        Nal->TemporalId = (N.Data[1] & 7) - 1;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Helpers                                                                                                       */
/* ------------------------------------------------------------------------------------------------------------- */

static unsigned
CeilLog2(unsigned V)
{
    unsigned N = 0;

    while ((1u << N) < V)
        N++;
    return N;
}

static void
SetUnsupported(char *Dst, const char *Msg)
{
    if (!Dst[0])
        snprintf(Dst, RKHV_UNSUPPORTED_LEN, "%s", Msg);
}

/* Unescapes the NAL payload (after the 2 byte header) into a fresh buffer; the caller frees it. At most Max bytes of
 * the NAL are processed (slice headers are short). */
static uint8_t *
Rbsp(const uint8_t *Nal, size_t Size, size_t Max, size_t *OutSize)
{
    uint8_t *Buf;

    if (Size < 2)
        return NULL;
    if (Size > Max)
        Size = Max;
    Buf = malloc(Size + 1);
    if (!Buf)
        return NULL;
    *OutSize = rkh_unescape(Nal + 2, Size - 2, Buf);
    return Buf;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Scaling lists                                                                                                 */
/* ------------------------------------------------------------------------------------------------------------- */

/* Default 8x8 matrices (HM g_quantIntraDefault8x8 / g_quantInterDefault8x8), raster order. */
static const uint8_t g_DefIntra8[64] = {
    16, 16, 16, 16, 17, 18, 21, 24, 16, 16, 16, 16, 17, 19, 22, 25, 16, 16, 17, 18, 20, 22, 25, 29, 16, 16, 18, 21, 24, 27, 31, 36,
    17, 17, 20, 24, 30, 35, 41, 47, 18, 19, 22, 27, 35, 44, 54, 65, 21, 22, 25, 31, 41, 54, 70, 88, 24, 25, 29, 36, 47, 65, 88, 115
};
static const uint8_t g_DefInter8[64] = {
    16, 16, 16, 16, 17, 18, 20, 24, 16, 16, 16, 17, 18, 20, 24, 25, 16, 16, 17, 18, 20, 24, 25, 28, 16, 17, 18, 20, 24, 25, 28, 33,
    17, 18, 20, 24, 25, 28, 33, 41, 18, 20, 24, 25, 28, 33, 41, 54, 20, 24, 25, 28, 33, 41, 54, 71, 24, 25, 28, 33, 41, 54, 71, 91
};

unsigned
rkhv_diag_scan_pos(unsigned Size, unsigned I)
{
    unsigned Pos[64], N = 0;
    int X = 0, Y = 0;

    /* 6.5.3 up-right diagonal scan; Pos holds the raster index y * Size + x. */
    while (N < Size * Size)
    {
        while (Y >= 0)
        {
            if (X < (int)Size && Y < (int)Size)
                Pos[N++] = (unsigned)Y * Size + (unsigned)X;
            Y--;
            X++;
        }
        Y = X;
        X = 0;
    }
    return Pos[I];
}

void
rkhv_default_scaling(rkhv_scaling *S)
{
    unsigned M;

    for (M = 0; M < 6; M++)
    {
        memset(S->L4[M], 16, 16);
        memcpy(S->L8[M], M < 3 ? g_DefIntra8 : g_DefInter8, 64);
        memcpy(S->L16[M], M < 3 ? g_DefIntra8 : g_DefInter8, 64);
        S->Dc16[M] = 16;
    }
    memcpy(S->L32[0], g_DefIntra8, 64);
    memcpy(S->L32[1], g_DefInter8, 64);
    S->Dc32[0] = S->Dc32[1] = 16;
}

/* scaling_list_data(): coded lists are kept in coded (scan) order while parsing, then converted to raster. */
static int
ParseScalingListData(rkh_bits *B, rkhv_scaling *Out)
{
    uint8_t List[4][6][64], Dc[4][6];
    unsigned SizeId, MatrixId, I;
    rkhv_scaling Def;

    rkhv_default_scaling(&Def);
    memset(List, 0, sizeof(List));
    for (SizeId = 0; SizeId < 4; SizeId++)
    {
        unsigned Num = SizeId == 0 ? 16 : 64, Step = SizeId == 3 ? 3 : 1;

        for (MatrixId = 0; MatrixId < 6; MatrixId += Step)
        {
            if (!rkh_u(B, 1))
            {
                unsigned Delta = rkh_ue(B) * Step;

                if (Delta > MatrixId)
                    return RKH_ERR_SYNTAX;
                if (Delta == 0)
                {
                    /* default list in coded order */
                    for (I = 0; I < Num; I++)
                    {
                        unsigned P = SizeId == 0 ? 0 : rkhv_diag_scan_pos(8, I);

                        List[SizeId][MatrixId][I] = SizeId == 0 ? 16 : (MatrixId < 3 ? g_DefIntra8[P] : g_DefInter8[P]);
                    }
                    Dc[SizeId][MatrixId] = 16;
                }
                else
                {
                    memcpy(List[SizeId][MatrixId], List[SizeId][MatrixId - Delta], 64);
                    Dc[SizeId][MatrixId] = Dc[SizeId][MatrixId - Delta];
                }
            }
            else
            {
                int Next = 8;

                if (SizeId > 1)
                {
                    int32_t D = rkh_se(B);

                    if (D < -7 || D > 247)
                        return RKH_ERR_SYNTAX;
                    Next = D + 8;
                    Dc[SizeId][MatrixId] = (uint8_t)Next;
                }
                else
                    Dc[SizeId][MatrixId] = 16;
                for (I = 0; I < Num; I++)
                {
                    int32_t D = rkh_se(B);

                    if (D < -128 || D > 127)
                        return RKH_ERR_SYNTAX;
                    Next = (Next + D + 256) & 255;
                    List[SizeId][MatrixId][I] = (uint8_t)Next;
                }
            }
            if (B->Err)
                return RKH_ERR_SYNTAX;
        }
    }
    for (MatrixId = 0; MatrixId < 6; MatrixId++)
    {
        for (I = 0; I < 16; I++)
            Out->L4[MatrixId][rkhv_diag_scan_pos(4, I)] = List[0][MatrixId][I];
        for (I = 0; I < 64; I++)
        {
            unsigned P = rkhv_diag_scan_pos(8, I);

            Out->L8[MatrixId][P] = List[1][MatrixId][I];
            Out->L16[MatrixId][P] = List[2][MatrixId][I];
            if (MatrixId == 0)
                Out->L32[0][P] = List[3][0][I];
            if (MatrixId == 3)
                Out->L32[1][P] = List[3][3][I];
        }
        Out->Dc16[MatrixId] = Dc[2][MatrixId];
    }
    Out->Dc32[0] = Dc[3][0];
    Out->Dc32[1] = Dc[3][3];
    return RKH_OK;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Short-term reference picture sets                                                                             */
/* ------------------------------------------------------------------------------------------------------------- */

/* st_ref_pic_set(Idx); Sets holds the already parsed sets 0..Idx-1; NumSets is num_short_term_ref_pic_sets (Idx ==
 * NumSets when called from a slice header). */
static int
ParseStRps(rkh_bits *B, unsigned Idx, unsigned NumSets, const rkhv_st_rps *Sets, rkhv_st_rps *Out)
{
    unsigned I, J;

    memset(Out, 0, sizeof(*Out));
    if (Idx != 0 && rkh_u(B, 1))
    {
        unsigned DeltaIdx = 1, RefIdx;
        const rkhv_st_rps *Ref;
        int Sign, DeltaRps;
        uint8_t Used[17], UseDelta[17];
        int32_t DPoc;

        if (Idx == NumSets)
            DeltaIdx = rkh_ue(B) + 1;
        if (DeltaIdx > Idx)
            return RKH_ERR_SYNTAX;
        RefIdx = Idx - DeltaIdx;
        Ref = &Sets[RefIdx];
        Sign = (int)rkh_u(B, 1);
        DeltaRps = (1 - 2 * Sign) * ((int)rkh_ue(B) + 1);
        for (J = 0; J <= Ref->NumDeltaPocs; J++)
        {
            Used[J] = (uint8_t)rkh_u(B, 1);
            UseDelta[J] = 1;
            if (!Used[J])
                UseDelta[J] = (uint8_t)rkh_u(B, 1);
        }
        if (B->Err)
            return RKH_ERR_SYNTAX;
        I = 0;
        for (J = Ref->NumPositive; J-- > 0;)
        {
            DPoc = Ref->DeltaPocS1[J] + DeltaRps;
            if (DPoc < 0 && UseDelta[Ref->NumNegative + J] && I < 16)
            {
                Out->DeltaPocS0[I] = DPoc;
                Out->UsedS0[I++] = Used[Ref->NumNegative + J];
            }
        }
        if (DeltaRps < 0 && UseDelta[Ref->NumDeltaPocs] && I < 16)
        {
            Out->DeltaPocS0[I] = DeltaRps;
            Out->UsedS0[I++] = Used[Ref->NumDeltaPocs];
        }
        for (J = 0; J < Ref->NumNegative; J++)
        {
            DPoc = Ref->DeltaPocS0[J] + DeltaRps;
            if (DPoc < 0 && UseDelta[J] && I < 16)
            {
                Out->DeltaPocS0[I] = DPoc;
                Out->UsedS0[I++] = Used[J];
            }
        }
        Out->NumNegative = (uint8_t)I;

        I = 0;
        for (J = Ref->NumNegative; J-- > 0;)
        {
            DPoc = Ref->DeltaPocS0[J] + DeltaRps;
            if (DPoc > 0 && UseDelta[J] && I < 16)
            {
                Out->DeltaPocS1[I] = DPoc;
                Out->UsedS1[I++] = Used[J];
            }
        }
        if (DeltaRps > 0 && UseDelta[Ref->NumDeltaPocs] && I < 16)
        {
            Out->DeltaPocS1[I] = DeltaRps;
            Out->UsedS1[I++] = Used[Ref->NumDeltaPocs];
        }
        for (J = 0; J < Ref->NumPositive; J++)
        {
            DPoc = Ref->DeltaPocS1[J] + DeltaRps;
            if (DPoc > 0 && UseDelta[Ref->NumNegative + J] && I < 16)
            {
                Out->DeltaPocS1[I] = DPoc;
                Out->UsedS1[I++] = Used[Ref->NumNegative + J];
            }
        }
        Out->NumPositive = (uint8_t)I;
    }
    else
    {
        unsigned Neg = rkh_ue(B), Pos = rkh_ue(B);
        int32_t Poc = 0;

        if (Neg > 16 || Pos > 16 || Neg + Pos > 16)
            return RKH_ERR_SYNTAX;
        for (I = 0; I < Neg; I++)
        {
            Poc -= (int32_t)rkh_ue(B) + 1;
            Out->DeltaPocS0[I] = Poc;
            Out->UsedS0[I] = (uint8_t)rkh_u(B, 1);
        }
        Poc = 0;
        for (I = 0; I < Pos; I++)
        {
            Poc += (int32_t)rkh_ue(B) + 1;
            Out->DeltaPocS1[I] = Poc;
            Out->UsedS1[I] = (uint8_t)rkh_u(B, 1);
        }
        Out->NumNegative = (uint8_t)Neg;
        Out->NumPositive = (uint8_t)Pos;
    }
    Out->NumDeltaPocs = Out->NumNegative + Out->NumPositive;
    return B->Err ? RKH_ERR_SYNTAX : RKH_OK;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* SPS                                                                                                           */
/* ------------------------------------------------------------------------------------------------------------- */

static void
SkipProfileTierLevel(rkh_bits *B, unsigned MaxSubLayersMinus1, uint8_t *ProfileIdc, uint8_t *LevelIdc)
{
    uint8_t SubProfile[8], SubLevel[8];
    unsigned I;

    rkh_u(B, 3);                            /* general_profile_space, general_tier_flag */
    *ProfileIdc = (uint8_t)rkh_u(B, 5);
    rkh_u(B, 32);                           /* compatibility flags */
    rkh_u(B, 4);                            /* progressive, interlaced, non_packed, frame_only */
    rkh_u(B, 32);                           /* 43 bits of constraint flags / reserved ... */
    rkh_u(B, 11);
    rkh_u(B, 1);                            /* general_inbld / reserved */
    *LevelIdc = (uint8_t)rkh_u(B, 8);
    for (I = 0; I < MaxSubLayersMinus1; I++)
    {
        SubProfile[I] = (uint8_t)rkh_u(B, 1);
        SubLevel[I] = (uint8_t)rkh_u(B, 1);
    }
    if (MaxSubLayersMinus1 > 0)
        for (I = MaxSubLayersMinus1; I < 8; I++)
            rkh_u(B, 2);
    for (I = 0; I < MaxSubLayersMinus1; I++)
    {
        if (SubProfile[I])
        {
            rkh_u(B, 32);
            rkh_u(B, 32);
            rkh_u(B, 24);
        }
        if (SubLevel[I])
            rkh_u(B, 8);
    }
}

static void
SkipSubLayerHrd(rkh_bits *B, unsigned CpbCnt, int SubPic)
{
    unsigned I;

    for (I = 0; I < CpbCnt && !B->Err; I++)
    {
        rkh_ue(B);
        rkh_ue(B);
        if (SubPic)
        {
            rkh_ue(B);
            rkh_ue(B);
        }
        rkh_u(B, 1);
    }
}

static void
SkipHrd(rkh_bits *B, int CommonInf, unsigned MaxSubLayersMinus1)
{
    int Nal = 0, Vcl = 0, SubPic = 0;
    unsigned I;

    if (CommonInf)
    {
        Nal = (int)rkh_u(B, 1);
        Vcl = (int)rkh_u(B, 1);
        if (Nal || Vcl)
        {
            SubPic = (int)rkh_u(B, 1);
            if (SubPic)
                rkh_u(B, 19);
            rkh_u(B, 8);
            if (SubPic)
                rkh_u(B, 4);
            rkh_u(B, 15);
        }
    }
    for (I = 0; I <= MaxSubLayersMinus1 && !B->Err; I++)
    {
        int FixedGeneral = (int)rkh_u(B, 1), FixedCvs = 1, LowDelay = 0;
        unsigned CpbCnt = 1;

        if (!FixedGeneral)
            FixedCvs = (int)rkh_u(B, 1);
        if (FixedCvs)
            rkh_ue(B);
        else
            LowDelay = (int)rkh_u(B, 1);
        if (!LowDelay)
            CpbCnt = rkh_ue(B) + 1;
        if (CpbCnt > 32)
        {
            B->Err = 1;
            return;
        }
        if (Nal)
            SkipSubLayerHrd(B, CpbCnt, SubPic);
        if (Vcl)
            SkipSubLayerHrd(B, CpbCnt, SubPic);
    }
}

/* Returns the field_seq_flag. */
static int
ParseVui(rkh_bits *B, unsigned MaxSubLayersMinus1)
{
    int FieldSeq;

    if (rkh_u(B, 1))                        /* aspect_ratio_info_present_flag */
        if (rkh_u(B, 8) == 255)
            rkh_u(B, 32);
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
    rkh_u(B, 1);                            /* neutral_chroma_indication_flag */
    FieldSeq = (int)rkh_u(B, 1);
    rkh_u(B, 1);                            /* frame_field_info_present_flag */
    if (rkh_u(B, 1))                        /* default_display_window_flag */
    {
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
    }
    if (rkh_u(B, 1))                        /* vui_timing_info_present_flag */
    {
        rkh_u(B, 32);
        rkh_u(B, 32);
        if (rkh_u(B, 1))
            rkh_ue(B);
        if (rkh_u(B, 1))
            SkipHrd(B, 1, MaxSubLayersMinus1);
    }
    if (rkh_u(B, 1))                        /* bitstream_restriction_flag */
    {
        rkh_u(B, 3);
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
        rkh_ue(B);
    }
    return FieldSeq;
}

int
rkhv_parse_sps(const uint8_t *Nal, size_t Size, rkhv_sps *Sps)
{
    rkh_bits B;
    size_t Len;
    uint8_t *Buf = Rbsp(Nal, Size, Size, &Len);
    unsigned I, MaxSub, SubInfo;
    int Ret = RKH_ERR_SYNTAX, FieldSeq = 0;

    memset(Sps, 0, sizeof(*Sps));
    if (!Buf)
        return RKH_ERR_NOMEM;
    rkh_bits_init(&B, Buf, Len);
    Sps->VpsId = (uint8_t)rkh_u(&B, 4);
    MaxSub = rkh_u(&B, 3);
    rkh_u(&B, 1);                           /* sps_temporal_id_nesting_flag */
    if (MaxSub > 6)
        goto Done;
    Sps->MaxSubLayersMinus1 = (uint8_t)MaxSub;
    SkipProfileTierLevel(&B, MaxSub, &Sps->ProfileIdc, &Sps->LevelIdc);
    I = rkh_ue(&B);
    if (I > 15)
        goto Done;
    Sps->SpsId = (uint8_t)I;
    I = rkh_ue(&B);
    if (I > 3)
        goto Done;
    Sps->ChromaFormatIdc = (uint8_t)I;
    if (I == 3)
        Sps->SeparateColourPlane = (uint8_t)rkh_u(&B, 1);
    Sps->Width = rkh_ue(&B);
    Sps->Height = rkh_ue(&B);
    if (Sps->Width == 0 || Sps->Height == 0 || Sps->Width > 16384 || Sps->Height > 16384)
        goto Done;
    if (rkh_u(&B, 1))                       /* conformance_window_flag */
    {
        unsigned Sx = (Sps->ChromaFormatIdc == 1 || Sps->ChromaFormatIdc == 2) ? 2 : 1;
        unsigned Sy = Sps->ChromaFormatIdc == 1 ? 2 : 1;

        Sps->CropLeft = rkh_ue(&B) * Sx;
        Sps->CropRight = rkh_ue(&B) * Sx;
        Sps->CropTop = rkh_ue(&B) * Sy;
        Sps->CropBottom = rkh_ue(&B) * Sy;
        if (Sps->CropLeft + Sps->CropRight >= Sps->Width || Sps->CropTop + Sps->CropBottom >= Sps->Height)
            goto Done;
    }
    Sps->BitDepthLumaMinus8 = (uint8_t)rkh_ue(&B);
    Sps->BitDepthChromaMinus8 = (uint8_t)rkh_ue(&B);
    I = rkh_ue(&B);
    if (I > 12)
        goto Done;
    Sps->Log2MaxPocLsb = (uint8_t)(I + 4);
    SubInfo = rkh_u(&B, 1);
    for (I = SubInfo ? 0 : MaxSub; I <= MaxSub; I++)
    {
        unsigned Dpb = rkh_ue(&B), Reorder = rkh_ue(&B), Latency = rkh_ue(&B);

        if (Dpb > 15 || Reorder > Dpb)
            goto Done;
        Sps->MaxDecPicBufferingMinus1 = (uint8_t)Dpb;     /* the last one parsed is the highest sub-layer */
        Sps->MaxNumReorderPics = (uint8_t)Reorder;
        Sps->MaxLatencyIncreasePlus1 = Latency;
    }
    I = rkh_ue(&B);
    if (I > 3)
        goto Done;
    Sps->Log2MinCbSize = (uint8_t)(I + 3);
    Sps->Log2DiffMaxMinCbSize = (uint8_t)rkh_ue(&B);
    I = rkh_ue(&B);
    if (I > 3)
        goto Done;
    Sps->Log2MinTbSize = (uint8_t)(I + 2);
    Sps->Log2DiffMaxMinTbSize = (uint8_t)rkh_ue(&B);
    Sps->MaxTransformHierarchyDepthInter = (uint8_t)rkh_ue(&B);
    Sps->MaxTransformHierarchyDepthIntra = (uint8_t)rkh_ue(&B);
    if (Sps->Log2MinCbSize + Sps->Log2DiffMaxMinCbSize > 6 || Sps->Log2DiffMaxMinTbSize > 3)
        goto Done;
    Sps->CtbLog2 = (uint32_t)Sps->Log2MinCbSize + Sps->Log2DiffMaxMinCbSize;
    Sps->CtbSize = 1u << Sps->CtbLog2;
    Sps->PicWidthInCtbs = (Sps->Width + Sps->CtbSize - 1) >> Sps->CtbLog2;
    Sps->PicHeightInCtbs = (Sps->Height + Sps->CtbSize - 1) >> Sps->CtbLog2;
    Sps->ScalingListEnabled = (uint8_t)rkh_u(&B, 1);
    if (Sps->ScalingListEnabled)
    {
        rkhv_default_scaling(&Sps->Scaling);
        Sps->ScalingListDataPresent = (uint8_t)rkh_u(&B, 1);
        if (Sps->ScalingListDataPresent && ParseScalingListData(&B, &Sps->Scaling))
            goto Done;
    }
    Sps->AmpEnabled = (uint8_t)rkh_u(&B, 1);
    Sps->SampleAdaptiveOffset = (uint8_t)rkh_u(&B, 1);
    Sps->PcmEnabled = (uint8_t)rkh_u(&B, 1);
    if (Sps->PcmEnabled)
    {
        Sps->PcmBitDepthLumaMinus1 = (uint8_t)rkh_u(&B, 4);
        Sps->PcmBitDepthChromaMinus1 = (uint8_t)rkh_u(&B, 4);
        Sps->Log2MinPcmCbSizeMinus3 = (uint8_t)rkh_ue(&B);
        Sps->Log2DiffMaxMinPcmCbSize = (uint8_t)rkh_ue(&B);
        Sps->PcmLoopFilterDisabled = (uint8_t)rkh_u(&B, 1);
    }
    I = rkh_ue(&B);
    if (I > 64)
        goto Done;
    Sps->NumShortTermRefPicSets = (uint8_t)I;
    for (I = 0; I < Sps->NumShortTermRefPicSets; I++)
        if (ParseStRps(&B, I, Sps->NumShortTermRefPicSets, Sps->StRps, &Sps->StRps[I]))
            goto Done;
    Sps->LongTermRefPicsPresent = (uint8_t)rkh_u(&B, 1);
    if (Sps->LongTermRefPicsPresent)
    {
        I = rkh_ue(&B);
        if (I > RKHV_MAX_LT_SPS)
            goto Done;
        Sps->NumLongTermRefPicsSps = (uint8_t)I;
        for (I = 0; I < Sps->NumLongTermRefPicsSps; I++)
        {
            Sps->LtRefPicPocLsbSps[I] = (uint16_t)rkh_u(&B, Sps->Log2MaxPocLsb);
            Sps->UsedByCurrPicLtSps[I] = (uint8_t)rkh_u(&B, 1);
        }
    }
    Sps->TemporalMvpEnabled = (uint8_t)rkh_u(&B, 1);
    Sps->StrongIntraSmoothing = (uint8_t)rkh_u(&B, 1);
    Sps->VuiPresent = (uint8_t)rkh_u(&B, 1);
    if (B.Err)
        goto Done;
    if (Sps->VuiPresent)
    {
        FieldSeq = ParseVui(&B, MaxSub);
        if (B.Err)
        {
            /* A VUI that does not parse: ignore the rest (only the extension flags follow). */
            B.Err = 0;
            goto Extensions;
        }
        if (FieldSeq)
            SetUnsupported(Sps->Unsupported, "interlaced (field_seq_flag) HEVC is not supported");
    }
    if (rkh_u(&B, 1))                       /* sps_extension_present_flag */
    {
        int Range = (int)rkh_u(&B, 1), Multi = (int)rkh_u(&B, 1), Ext3d = (int)rkh_u(&B, 1), Scc = (int)rkh_u(&B, 1);

        (void)Multi;
        (void)Ext3d;
        rkh_u(&B, 4);
        if (Range)
        {
            unsigned Tools = 0, K;

            for (K = 0; K < 9; K++)
                Tools |= rkh_u(&B, 1) << K;
            if (Tools && !B.Err)
                SetUnsupported(Sps->Unsupported, "HEVC range extension tools (RExt) are not supported");
        }
        if (Scc && !B.Err)
            SetUnsupported(Sps->Unsupported, "HEVC screen content coding (SCC) tools are not supported");
        if (B.Err)
            B.Err = 0;
    }
Extensions:
    Ret = RKH_OK;
    Sps->Valid = 1;
Done:
    free(Buf);
    if (Ret == RKH_OK)
        return RKH_OK;
    memset(Sps, 0, sizeof(*Sps));
    return RKH_ERR_SYNTAX;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* PPS                                                                                                           */
/* ------------------------------------------------------------------------------------------------------------- */

int
rkhv_parse_pps(const uint8_t *Nal, size_t Size, rkhv_pps *Pps)
{
    rkh_bits B;
    size_t Len;
    uint8_t *Buf = Rbsp(Nal, Size, Size, &Len);
    unsigned I;
    int Ret = RKH_ERR_SYNTAX;

    memset(Pps, 0, sizeof(*Pps));
    if (!Buf)
        return RKH_ERR_NOMEM;
    rkh_bits_init(&B, Buf, Len);
    I = rkh_ue(&B);
    if (I >= RKHV_MAX_PPS)
        goto Done;
    Pps->PpsId = (uint8_t)I;
    I = rkh_ue(&B);
    if (I > 15)
        goto Done;
    Pps->SpsId = (uint8_t)I;
    Pps->DependentSliceSegmentsEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->OutputFlagPresent = (uint8_t)rkh_u(&B, 1);
    Pps->NumExtraSliceHeaderBits = (uint8_t)rkh_u(&B, 3);
    Pps->SignDataHidingEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->CabacInitPresent = (uint8_t)rkh_u(&B, 1);
    I = rkh_ue(&B);
    if (I > 14)
        goto Done;
    Pps->NumRefIdxL0DefaultActiveMinus1 = (uint8_t)I;
    I = rkh_ue(&B);
    if (I > 14)
        goto Done;
    Pps->NumRefIdxL1DefaultActiveMinus1 = (uint8_t)I;
    Pps->InitQpMinus26 = (int8_t)rkh_se(&B);
    Pps->ConstrainedIntraPred = (uint8_t)rkh_u(&B, 1);
    Pps->TransformSkipEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->CuQpDeltaEnabled = (uint8_t)rkh_u(&B, 1);
    if (Pps->CuQpDeltaEnabled)
        Pps->DiffCuQpDeltaDepth = (uint8_t)rkh_ue(&B);
    Pps->CbQpOffset = (int8_t)rkh_se(&B);
    Pps->CrQpOffset = (int8_t)rkh_se(&B);
    Pps->SliceChromaQpOffsetsPresent = (uint8_t)rkh_u(&B, 1);
    Pps->WeightedPred = (uint8_t)rkh_u(&B, 1);
    Pps->WeightedBipred = (uint8_t)rkh_u(&B, 1);
    Pps->TransquantBypassEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->TilesEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->EntropyCodingSyncEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->NumTileColumnsMinus1 = Pps->NumTileRowsMinus1 = 0;
    Pps->UniformSpacing = 1;
    if (Pps->TilesEnabled)
    {
        unsigned Cols = rkh_ue(&B), Rows = rkh_ue(&B);

        if (Cols >= RKHV_MAX_TILE_COLS || Rows >= RKHV_MAX_TILE_ROWS)
            goto Done;
        Pps->NumTileColumnsMinus1 = (uint8_t)Cols;
        Pps->NumTileRowsMinus1 = (uint8_t)Rows;
        Pps->UniformSpacing = (uint8_t)rkh_u(&B, 1);
        if (!Pps->UniformSpacing)
        {
            for (I = 0; I < Cols; I++)
                Pps->ColumnWidthMinus1[I] = (uint16_t)rkh_ue(&B);
            for (I = 0; I < Rows; I++)
                Pps->RowHeightMinus1[I] = (uint16_t)rkh_ue(&B);
        }
        Pps->LoopFilterAcrossTilesEnabled = (uint8_t)rkh_u(&B, 1);
    }
    else
        Pps->LoopFilterAcrossTilesEnabled = 1;
    Pps->LoopFilterAcrossSlicesEnabled = (uint8_t)rkh_u(&B, 1);
    Pps->DeblockingFilterControlPresent = (uint8_t)rkh_u(&B, 1);
    if (Pps->DeblockingFilterControlPresent)
    {
        Pps->DeblockingFilterOverrideEnabled = (uint8_t)rkh_u(&B, 1);
        Pps->DeblockingFilterDisabled = (uint8_t)rkh_u(&B, 1);
        if (!Pps->DeblockingFilterDisabled)
        {
            Pps->BetaOffsetDiv2 = (int8_t)rkh_se(&B);
            Pps->TcOffsetDiv2 = (int8_t)rkh_se(&B);
        }
    }
    Pps->ScalingListDataPresent = (uint8_t)rkh_u(&B, 1);
    if (Pps->ScalingListDataPresent)
    {
        rkhv_default_scaling(&Pps->Scaling);
        if (ParseScalingListData(&B, &Pps->Scaling))
            goto Done;
    }
    Pps->ListsModificationPresent = (uint8_t)rkh_u(&B, 1);
    I = rkh_ue(&B);
    if (I > 4)
        goto Done;
    Pps->Log2ParallelMergeLevelMinus2 = (uint8_t)I;
    Pps->SliceSegmentHeaderExtensionPresent = (uint8_t)rkh_u(&B, 1);
    if (B.Err)
        goto Done;
    if (rkh_u(&B, 1))                       /* pps_extension_present_flag */
    {
        int Range = (int)rkh_u(&B, 1), Multi = (int)rkh_u(&B, 1), Ext3d = (int)rkh_u(&B, 1), Scc = (int)rkh_u(&B, 1);

        (void)Multi;
        (void)Ext3d;
        rkh_u(&B, 4);
        if (Range && !B.Err)
        {
            unsigned Log2MaxTs = 0, CrossComp, ChromaList, SaoL, SaoC;

            if (Pps->TransformSkipEnabled)
                Log2MaxTs = rkh_ue(&B);
            CrossComp = rkh_u(&B, 1);
            ChromaList = rkh_u(&B, 1);
            if (ChromaList)
            {
                rkh_ue(&B);
                I = rkh_ue(&B);
                if (I > 5)
                    goto Done;
                for (; I != 0xFFFFFFFFu; I--)
                {
                    rkh_se(&B);
                    rkh_se(&B);
                }
            }
            SaoL = rkh_ue(&B);
            SaoC = rkh_ue(&B);
            if (!B.Err && (Log2MaxTs || CrossComp || ChromaList || SaoL || SaoC))
                SetUnsupported(Pps->Unsupported, "HEVC range extension tools (RExt PPS) are not supported");
        }
        if (Scc && !B.Err)
            SetUnsupported(Pps->Unsupported, "HEVC screen content coding (SCC PPS) tools are not supported");
        B.Err = 0;
    }
    Ret = RKH_OK;
    Pps->Valid = 1;
Done:
    free(Buf);
    if (Ret == RKH_OK)
        return RKH_OK;
    memset(Pps, 0, sizeof(*Pps));
    return RKH_ERR_SYNTAX;
}

void
rkhv_tile_layout(const rkhv_sps *Sps, const rkhv_pps *Pps, uint16_t ColWidth[RKHV_MAX_TILE_COLS],
                 uint16_t RowHeight[RKHV_MAX_TILE_ROWS])
{
    unsigned Cols = Pps->NumTileColumnsMinus1 + 1u, Rows = Pps->NumTileRowsMinus1 + 1u, I, Sum;

    if (!Pps->TilesEnabled)
    {
        ColWidth[0] = (uint16_t)Sps->PicWidthInCtbs;
        RowHeight[0] = (uint16_t)Sps->PicHeightInCtbs;
        return;
    }
    if (Pps->UniformSpacing)
    {
        for (I = 0; I < Cols; I++)
            ColWidth[I] = (uint16_t)(((I + 1) * Sps->PicWidthInCtbs) / Cols - (I * Sps->PicWidthInCtbs) / Cols);
        for (I = 0; I < Rows; I++)
            RowHeight[I] = (uint16_t)(((I + 1) * Sps->PicHeightInCtbs) / Rows - (I * Sps->PicHeightInCtbs) / Rows);
        return;
    }
    for (I = 0, Sum = 0; I + 1 < Cols; I++)
    {
        ColWidth[I] = (uint16_t)(Pps->ColumnWidthMinus1[I] + 1);
        Sum += ColWidth[I];
    }
    ColWidth[I] = (uint16_t)(Sps->PicWidthInCtbs - Sum);
    for (I = 0, Sum = 0; I + 1 < Rows; I++)
    {
        RowHeight[I] = (uint16_t)(Pps->RowHeightMinus1[I] + 1);
        Sum += RowHeight[I];
    }
    RowHeight[I] = (uint16_t)(Sps->PicHeightInCtbs - Sum);
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Slice segment header                                                                                          */
/* ------------------------------------------------------------------------------------------------------------- */

static int
SkipPredWeightTable(rkh_bits *B, const rkhv_sps *Sps, rkhv_slice_header *Sh)
{
    unsigned List, I, J, Lists = Sh->SliceType == RKHV_SLICE_B ? 2 : 1, Chroma = Sps->ChromaFormatIdc != 0;

    Sh->LumaLog2WeightDenom = (uint8_t)rkh_ue(B);
    if (Chroma)
        Sh->ChromaLog2WeightDenom = (int8_t)(Sh->LumaLog2WeightDenom + rkh_se(B));
    for (List = 0; List < Lists; List++)
    {
        uint8_t LumaFlag[16], ChromaFlag[16];
        unsigned N = Sh->NumRefIdxActive[List];

        for (I = 0; I < N; I++)
            LumaFlag[I] = (uint8_t)rkh_u(B, 1);
        for (I = 0; I < N; I++)
            ChromaFlag[I] = Chroma ? (uint8_t)rkh_u(B, 1) : 0;
        for (I = 0; I < N; I++)
        {
            if (LumaFlag[I])
            {
                rkh_se(B);
                rkh_se(B);
            }
            if (ChromaFlag[I])
                for (J = 0; J < 2; J++)
                {
                    rkh_se(B);
                    rkh_se(B);
                }
        }
        if (B->Err)
            return RKH_ERR_SYNTAX;
    }
    return RKH_OK;
}

int
rkhv_parse_slice_header(const uint8_t *Nal, size_t Size, const rkhv_sps *SpsArray, const rkhv_pps *PpsArray,
                        const rkhv_slice_header *Prev, rkhv_slice_header *Sh)
{
    rkh_bits B;
    size_t Len;
    uint8_t *Buf;
    const rkhv_sps *Sps;
    const rkhv_pps *Pps;
    rkhv_slice_header Cur;
    unsigned I, Type, PpsId, Dependent = 0, First;
    int Ret = RKH_ERR_SYNTAX;
    int Idr;

    if (Size < 3)
        return RKH_ERR_SYNTAX;
    Buf = Rbsp(Nal, Size, 65536, &Len);
    if (!Buf)
        return RKH_ERR_NOMEM;
    rkh_bits_init(&B, Buf, Len);
    memset(&Cur, 0, sizeof(Cur));
    Cur.NalType = (uint8_t)((Nal[0] >> 1) & 0x3F);
    Cur.TemporalId = (uint8_t)((Nal[1] & 7) - 1);
    Idr = Cur.NalType == RKHV_NAL_IDR_W_RADL || Cur.NalType == RKHV_NAL_IDR_N_LP;
    First = rkh_u(&B, 1);
    Cur.FirstSliceSegmentInPic = (uint8_t)First;
    if (Cur.NalType >= RKHV_NAL_BLA_W_LP && Cur.NalType <= 23)
        Cur.NoOutputOfPriorPics = (uint8_t)rkh_u(&B, 1);
    PpsId = rkh_ue(&B);
    if (PpsId >= RKHV_MAX_PPS || !PpsArray[PpsId].Valid)
    {
        Ret = RKH_ERR_STATE;
        goto Done;
    }
    Pps = &PpsArray[PpsId];
    if (!SpsArray[Pps->SpsId].Valid)
    {
        Ret = RKH_ERR_STATE;
        goto Done;
    }
    Sps = &SpsArray[Pps->SpsId];
    Cur.PpsId = (uint8_t)PpsId;
    if (!First)
    {
        if (Pps->DependentSliceSegmentsEnabled)
            Dependent = rkh_u(&B, 1);
        Cur.SliceSegmentAddress = rkh_u(&B, CeilLog2(Sps->PicWidthInCtbs * Sps->PicHeightInCtbs));
        if (Cur.SliceSegmentAddress >= Sps->PicWidthInCtbs * Sps->PicHeightInCtbs)
            goto Done;
    }
    Cur.DependentSliceSegment = (uint8_t)Dependent;
    if (Dependent)
    {
        rkhv_slice_header Seg = Cur;

        if (!Prev)
            goto Done;
        Cur = *Prev;
        Cur.NalType = Seg.NalType;
        Cur.TemporalId = Seg.TemporalId;
        Cur.FirstSliceSegmentInPic = 0;
        Cur.NoOutputOfPriorPics = Seg.NoOutputOfPriorPics;
        Cur.PpsId = Seg.PpsId;
        Cur.DependentSliceSegment = 1;
        Cur.SliceSegmentAddress = Seg.SliceSegmentAddress;
    }
    else
    {
        unsigned NumPicTotalCurr = 0;

        for (I = 0; I < Pps->NumExtraSliceHeaderBits; I++)
            rkh_u(&B, 1);
        Type = rkh_ue(&B);
        if (Type > 2)
            goto Done;
        Cur.SliceType = (uint8_t)Type;
        Cur.PicOutputFlag = 1;
        if (Pps->OutputFlagPresent)
            Cur.PicOutputFlag = (uint8_t)rkh_u(&B, 1);
        if (Sps->SeparateColourPlane)
            Cur.ColourPlaneId = (uint8_t)rkh_u(&B, 2);
        if (!Idr)
        {
            size_t Pos;

            Cur.PicOrderCntLsb = rkh_u(&B, Sps->Log2MaxPocLsb);
            Cur.ShortTermRefPicSetSpsFlag = (uint8_t)rkh_u(&B, 1);
            Pos = B.Pos;
            if (!Cur.ShortTermRefPicSetSpsFlag)
            {
                if (ParseStRps(&B, Sps->NumShortTermRefPicSets, Sps->NumShortTermRefPicSets, Sps->StRps, &Cur.StRps))
                    goto Done;
            }
            else
            {
                unsigned Idx = 0;

                if (Sps->NumShortTermRefPicSets == 0)
                    goto Done;
                if (Sps->NumShortTermRefPicSets > 1)
                    Idx = rkh_u(&B, CeilLog2(Sps->NumShortTermRefPicSets));
                if (Idx >= Sps->NumShortTermRefPicSets)
                    goto Done;
                Cur.ShortTermRefPicSetIdx = (uint8_t)Idx;
                Cur.StRps = Sps->StRps[Idx];
            }
            Cur.ShortTermRefPicSetSize = (uint16_t)(B.Pos - Pos);
            Pos = B.Pos;
            if (Sps->LongTermRefPicsPresent)
            {
                unsigned NumSps = 0, NumPics, Total;
                uint32_t Prev_ = 0;

                if (Sps->NumLongTermRefPicsSps > 0)
                    NumSps = rkh_ue(&B);
                NumPics = rkh_ue(&B);
                if (NumSps > Sps->NumLongTermRefPicsSps || NumSps + NumPics > 32)
                    goto Done;
                Total = NumSps + NumPics;
                for (I = 0; I < Total && !B.Err; I++)
                {
                    uint32_t Cycle = 0;

                    if (I < NumSps)
                    {
                        unsigned Idx = 0;

                        if (Sps->NumLongTermRefPicsSps > 1)
                            Idx = rkh_u(&B, CeilLog2(Sps->NumLongTermRefPicsSps));
                        if (Idx >= Sps->NumLongTermRefPicsSps)
                            goto Done;
                        Cur.LtPocLsb[I] = Sps->LtRefPicPocLsbSps[Idx];
                        Cur.LtUsedByCurr[I] = Sps->UsedByCurrPicLtSps[Idx];
                    }
                    else
                    {
                        Cur.LtPocLsb[I] = (int32_t)rkh_u(&B, Sps->Log2MaxPocLsb);
                        Cur.LtUsedByCurr[I] = (uint8_t)rkh_u(&B, 1);
                    }
                    Cur.LtDeltaPocMsbPresent[I] = (uint8_t)rkh_u(&B, 1);
                    if (Cur.LtDeltaPocMsbPresent[I])
                        Cycle = rkh_ue(&B);
                    if (I != 0 && I != NumSps)
                        Cycle += Prev_;         /* (7-52) */
                    Cur.LtDeltaPocMsbCycle[I] = Cycle;
                    Prev_ = Cycle;
                }
                Cur.NumLongTerm = (uint8_t)Total;
            }
            Cur.LongTermRefPicSetSize = (uint16_t)(B.Pos - Pos);
            if (Sps->TemporalMvpEnabled)
                Cur.SliceTemporalMvpEnabled = (uint8_t)rkh_u(&B, 1);
        }
        if (Sps->SampleAdaptiveOffset)
        {
            Cur.SaoLuma = (uint8_t)rkh_u(&B, 1);
            if (Sps->ChromaFormatIdc != 0)
                Cur.SaoChroma = (uint8_t)rkh_u(&B, 1);
        }
        for (I = 0; I < Cur.StRps.NumNegative; I++)
            NumPicTotalCurr += Cur.StRps.UsedS0[I];
        for (I = 0; I < Cur.StRps.NumPositive; I++)
            NumPicTotalCurr += Cur.StRps.UsedS1[I];
        for (I = 0; I < Cur.NumLongTerm; I++)
            NumPicTotalCurr += Cur.LtUsedByCurr[I];
        if (Idr)
            NumPicTotalCurr = 0;
        Cur.NumPicTotalCurr = (uint8_t)NumPicTotalCurr;
        Cur.CollocatedFromL0 = 1;
        if (Cur.SliceType != RKHV_SLICE_I)
        {
            Cur.NumRefIdxActive[0] = (uint8_t)(Pps->NumRefIdxL0DefaultActiveMinus1 + 1);
            Cur.NumRefIdxActive[1] = Cur.SliceType == RKHV_SLICE_B ? (uint8_t)(Pps->NumRefIdxL1DefaultActiveMinus1 + 1) : 0;
            if (rkh_u(&B, 1))               /* num_ref_idx_active_override_flag */
            {
                I = rkh_ue(&B);
                if (I > 14)
                    goto Done;
                Cur.NumRefIdxActive[0] = (uint8_t)(I + 1);
                if (Cur.SliceType == RKHV_SLICE_B)
                {
                    I = rkh_ue(&B);
                    if (I > 14)
                        goto Done;
                    Cur.NumRefIdxActive[1] = (uint8_t)(I + 1);
                }
            }
            if (Pps->ListsModificationPresent && NumPicTotalCurr > 1)
            {
                unsigned List, Bits = CeilLog2(NumPicTotalCurr);

                for (List = 0; List < (Cur.SliceType == RKHV_SLICE_B ? 2u : 1u); List++)
                {
                    Cur.RefPicListModificationFlag[List] = (uint8_t)rkh_u(&B, 1);
                    if (Cur.RefPicListModificationFlag[List])
                        for (I = 0; I < Cur.NumRefIdxActive[List]; I++)
                            Cur.ListEntry[List][I] = (uint8_t)rkh_u(&B, Bits);
                }
            }
            if (Cur.SliceType == RKHV_SLICE_B)
                Cur.MvdL1Zero = (uint8_t)rkh_u(&B, 1);
            if (Pps->CabacInitPresent)
                Cur.CabacInit = (uint8_t)rkh_u(&B, 1);
            if (Cur.SliceTemporalMvpEnabled)
            {
                if (Cur.SliceType == RKHV_SLICE_B)
                    Cur.CollocatedFromL0 = (uint8_t)rkh_u(&B, 1);
                if (Cur.NumRefIdxActive[Cur.CollocatedFromL0 ? 0 : 1] > 1)
                {
                    I = rkh_ue(&B);
                    if (I > 14)
                        goto Done;
                    Cur.CollocatedRefIdx = (uint8_t)I;
                }
            }
            if ((Pps->WeightedPred && Cur.SliceType == RKHV_SLICE_P) ||
                (Pps->WeightedBipred && Cur.SliceType == RKHV_SLICE_B))
                if (SkipPredWeightTable(&B, Sps, &Cur))
                    goto Done;
            I = rkh_ue(&B);
            if (I > 4)
                goto Done;
            Cur.FiveMinusMaxNumMergeCand = (uint8_t)I;
        }
        Cur.SliceQpDelta = (int8_t)rkh_se(&B);
        if (Pps->SliceChromaQpOffsetsPresent)
        {
            Cur.CbQpOffset = (int8_t)rkh_se(&B);
            Cur.CrQpOffset = (int8_t)rkh_se(&B);
        }
        if (Pps->DeblockingFilterOverrideEnabled)
            Cur.DeblockingFilterOverride = (uint8_t)rkh_u(&B, 1);
        Cur.DeblockingFilterDisabled = Pps->DeblockingFilterDisabled;
        Cur.BetaOffsetDiv2 = Pps->BetaOffsetDiv2;
        Cur.TcOffsetDiv2 = Pps->TcOffsetDiv2;
        if (Cur.DeblockingFilterOverride)
        {
            Cur.DeblockingFilterDisabled = (uint8_t)rkh_u(&B, 1);
            if (!Cur.DeblockingFilterDisabled)
            {
                Cur.BetaOffsetDiv2 = (int8_t)rkh_se(&B);
                Cur.TcOffsetDiv2 = (int8_t)rkh_se(&B);
            }
        }
        Cur.LoopFilterAcrossSlicesEnabled = Pps->LoopFilterAcrossSlicesEnabled;
        if (Pps->LoopFilterAcrossSlicesEnabled && (Cur.SaoLuma || Cur.SaoChroma || !Cur.DeblockingFilterDisabled))
            Cur.LoopFilterAcrossSlicesEnabled = (uint8_t)rkh_u(&B, 1);
    }
    Cur.NumEntryPoints = 0;
    if (Pps->TilesEnabled || Pps->EntropyCodingSyncEnabled)
    {
        Cur.NumEntryPoints = rkh_ue(&B);
        if (Cur.NumEntryPoints > 4096)
            goto Done;
        if (Cur.NumEntryPoints > 0)
        {
            unsigned OffsetLen = rkh_ue(&B) + 1;

            if (OffsetLen > 32)
                goto Done;
            for (I = 0; I < Cur.NumEntryPoints && !B.Err; I++)
                rkh_u(&B, OffsetLen);
        }
    }
    if (Pps->SliceSegmentHeaderExtensionPresent)
    {
        unsigned ExtLen = rkh_ue(&B);

        for (I = 0; I < ExtLen && !B.Err; I++)
            rkh_u(&B, 8);
    }
    if (B.Err || !rkh_u(&B, 1))             /* byte_alignment(): one bit equal to 1, then zero bits */
        goto Done;
    Cur.DataOffset = 2 + (B.Pos + 7) / 8;
    if (B.Err)
        goto Done;
    *Sh = Cur;
    Ret = RKH_OK;
Done:
    free(Buf);
    return Ret;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Hardware tables and registers (port of rkvdec-hevc.c / rkvdec-hevc-common.c)                                  */
/* ------------------------------------------------------------------------------------------------------------- */

static void
Transpose(uint8_t *Out, const uint8_t *In, unsigned Matrices, unsigned Row)
{
    unsigned M, X, Y;

    /* transpose_and_flatten_matrices(): Out[x * Row + y] = In[y * Row + x] */
    for (M = 0; M < Matrices; M++)
        for (Y = 0; Y < Row; Y++)
            for (X = 0; X < Row; X++)
                Out[M * Row * Row + X * Row + Y] = In[M * Row * Row + Y * Row + X];
}

void
rkhv_assemble_hw_scaling_list(const rkhv_scaling *In, rkhv_hw_scaling *Out)
{
    uint8_t *P = Out->Factor0;
    uint8_t List32[6] = { 0 };

    memset(Out, 0, sizeof(*Out));
    Transpose(P, &In->L4[0][0], 6, 4);
    P += 6 * 16;
    Transpose(P, &In->L8[0][0], 6, 8);
    P += 6 * 64;
    Transpose(P, &In->L16[0][0], 6, 8);
    P += 6 * 64;
    Transpose(P, &In->L32[0][0], 1, 8);
    P += 64;
    memset(P, 0, 128);
    P += 128;
    Transpose(P, &In->L32[1][0], 1, 8);
    P += 64;
    memset(P, 0, 128);
    memcpy(Out->Factor1, &In->L4[0][0], 96);
    memcpy(Out->Dc, In->Dc16, 6);
    List32[0] = In->Dc32[0];
    List32[3] = In->Dc32[1];
    memcpy(Out->Dc + 6, List32, 6);
}

void
rkhv_assemble_hw_pps(rkhv_priv_tbl *Tbl, uint32_t TblPhys, const rkhv_sps *Sps, const rkhv_pps *Pps)
{
    uint32_t *P;
    uint16_t Cols[RKHV_MAX_TILE_COLS], Rows[RKHV_MAX_TILE_ROWS];
    unsigned I, NumCols = Pps->NumTileColumnsMinus1 + 1u, NumRows = Pps->NumTileRowsMinus1 + 1u;

    if (Pps->PpsId >= RKHV_MAX_PPS)
        return;
    P = Tbl->ParamSet[Pps->PpsId];
    memset(P, 0, sizeof(Tbl->ParamSet[0]));

    /* sps */
    W(P, 0, 4, Sps->VpsId);
    W(P, 4, 4, Sps->SpsId);
    W(P, 8, 2, Sps->ChromaFormatIdc);
    W(P, 10, 13, Sps->Width);
    W(P, 23, 13, Sps->Height);
    W(P, 36, 4, Sps->BitDepthLumaMinus8 + 8);
    W(P, 40, 4, Sps->BitDepthChromaMinus8 + 8);
    W(P, 44, 5, Sps->Log2MaxPocLsb);
    W(P, 49, 2, Sps->Log2DiffMaxMinCbSize);
    W(P, 51, 3, Sps->Log2MinCbSize);
    W(P, 54, 3, Sps->Log2MinTbSize);
    W(P, 57, 2, Sps->Log2DiffMaxMinTbSize);
    W(P, 59, 3, Sps->MaxTransformHierarchyDepthInter);
    W(P, 62, 3, Sps->MaxTransformHierarchyDepthIntra);
    W(P, 65, 1, Sps->ScalingListEnabled);
    W(P, 66, 1, Sps->AmpEnabled);
    W(P, 67, 1, Sps->SampleAdaptiveOffset);
    if (Sps->PcmEnabled)
    {
        W(P, 68, 1, 1);
        W(P, 69, 4, Sps->PcmBitDepthLumaMinus1 + 1);
        W(P, 73, 4, Sps->PcmBitDepthChromaMinus1 + 1);
        W(P, 77, 1, Sps->PcmLoopFilterDisabled);
        W(P, 78, 3, Sps->Log2DiffMaxMinPcmCbSize);
        W(P, 81, 3, Sps->Log2MinPcmCbSizeMinus3 + 3);
    }
    W(P, 84, 7, Sps->NumShortTermRefPicSets);
    W(P, 91, 1, Sps->LongTermRefPicsPresent);
    W(P, 92, 6, Sps->NumLongTermRefPicsSps);
    W(P, 98, 1, Sps->TemporalMvpEnabled);
    W(P, 99, 1, Sps->StrongIntraSmoothing);

    /* pps */
    W(P, 128, 6, Pps->PpsId);
    W(P, 134, 4, Sps->SpsId);
    W(P, 138, 1, Pps->DependentSliceSegmentsEnabled);
    W(P, 139, 1, Pps->OutputFlagPresent);
    W(P, 140, 13, Pps->NumExtraSliceHeaderBits);
    W(P, 153, 1, Pps->SignDataHidingEnabled);
    W(P, 154, 1, Pps->CabacInitPresent);
    W(P, 155, 4, Pps->NumRefIdxL0DefaultActiveMinus1 + 1);
    W(P, 159, 4, Pps->NumRefIdxL1DefaultActiveMinus1 + 1);
    W(P, 163, 7, (int)Pps->InitQpMinus26);
    W(P, 170, 1, Pps->ConstrainedIntraPred);
    W(P, 171, 1, Pps->TransformSkipEnabled);
    W(P, 172, 1, Pps->CuQpDeltaEnabled);
    W(P, 173, 3, Sps->CtbLog2 - Pps->DiffCuQpDeltaDepth);
    W(P, 176, 5, (int)Pps->CbQpOffset);
    W(P, 181, 5, (int)Pps->CrQpOffset);
    W(P, 186, 1, Pps->SliceChromaQpOffsetsPresent);
    W(P, 187, 1, Pps->WeightedPred);
    W(P, 188, 1, Pps->WeightedBipred);
    W(P, 189, 1, Pps->TransquantBypassEnabled);
    W(P, 190, 1, Pps->TilesEnabled);
    W(P, 191, 1, Pps->EntropyCodingSyncEnabled);
    W(P, 192, 1, Pps->LoopFilterAcrossSlicesEnabled);
    W(P, 193, 1, Pps->LoopFilterAcrossTilesEnabled);
    W(P, 194, 1, Pps->DeblockingFilterOverrideEnabled);
    W(P, 195, 1, Pps->DeblockingFilterDisabled);
    W(P, 196, 4, (int)Pps->BetaOffsetDiv2);
    W(P, 200, 4, (int)Pps->TcOffsetDiv2);
    W(P, 204, 1, Pps->ListsModificationPresent);
    W(P, 205, 3, Pps->Log2ParallelMergeLevelMinus2 + 2);
    W(P, 208, 1, Pps->SliceSegmentHeaderExtensionPresent);
    W(P, 212, 5, NumCols);
    W(P, 217, 5, NumRows);

    rkhv_tile_layout(Sps, Pps, Cols, Rows);
    if (Pps->TilesEnabled)
    {
        /* the userspace also provides the widths for uniform spacing */
        for (I = 0; I < NumCols; I++)
            W(P, 256 + I * 8, 8, Cols[I] - 1);
        for (I = 0; I < NumRows; I++)
            W(P, 416 + I * 8, 8, Rows[I] - 1);
    }
    else
    {
        W(P, 256, 8, Sps->PicWidthInCtbs - 1);
        W(P, 416, 8, Sps->PicHeightInCtbs - 1);
    }
    W(P, 592, 32, TblPhys + (uint32_t)offsetof(rkhv_priv_tbl, ScalingList));
}

/* Bit positions of the per-slice rps record. The Linux (master) macros place the L1 entries from index 4 on at
 * 128 + n * 5, which overlaps lowdelay for n >= 10; the layout documented in the same file (and used by the older
 * bitfield version of the driver) restarts the stride at the padding word, which is what is used here. */
static unsigned
RpsLtL0(unsigned N)
{
    return N * 5;
}

static unsigned
RpsIdxL0(unsigned N)
{
    return 1 + N * 5;
}

static unsigned
RpsLtL1(unsigned N)
{
    return N < 5 ? 75 + N * 5 : 132 + (N - 5) * 5;
}

static unsigned
RpsIdxL1(unsigned N)
{
    return N < 4 ? 76 + N * 5 : 128 + (N - 4) * 5;
}

void
rkhv_assemble_hw_rps(rkhv_priv_tbl *Tbl, const rkhv_sps *Sps, const rkhv_decode_params *Dp,
                     const rkhv_slice_params *Slices, unsigned NumSlices)
{
    unsigned J, I;

    for (J = 0; J < NumSlices && J < RKHV_MAX_SLICES; J++)
    {
        const rkhv_slice_params *Sl = &Slices[J];
        uint32_t *R = Tbl->Rps[J];
        unsigned NumL0 = 0, NumL1 = 0, LowDelay = 0, StBits = 0;

        if (Sl->SliceType != RKHV_SLICE_I)
        {
            NumL0 = Sl->NumRefIdxL0Active;
            if (Sl->SliceType == RKHV_SLICE_B)
                NumL1 = Sl->NumRefIdxL1Active;
            LowDelay = 1;
        }
        memset(R, 0, sizeof(Tbl->Rps[0]));
        for (I = 0; I < NumL0; I++)
        {
            const rkhv_dpb_entry *E = &Dp->Dpb[Sl->RefIdxL0[I]];

            W(R, RpsLtL0(I), 1, E->LongTerm);
            W(R, RpsIdxL0(I), 4, Sl->RefIdxL0[I]);
            if (E->Poc > Sl->SlicePicOrderCnt)
                LowDelay = 0;
        }
        for (I = 0; I < NumL1; I++)
        {
            const rkhv_dpb_entry *E = &Dp->Dpb[Sl->RefIdxL1[I]];

            W(R, RpsLtL1(I), 1, E->LongTerm);
            W(R, RpsIdxL1(I), 4, Sl->RefIdxL1[I]);
            if (E->Poc > Sl->SlicePicOrderCnt)
                LowDelay = 0;
        }
        W(R, 182, 1, LowDelay);
        if (!Dp->Idr)
        {
            if (Sl->ShortTermRefPicSetSize)
                StBits = Sl->ShortTermRefPicSetSize;
            else if (Sps->NumShortTermRefPicSets > 1)
                StBits = CeilLog2(Sps->NumShortTermRefPicSets);
        }
        W(R, 183, 10, StBits + Sl->LongTermRefPicSetSize);
        W(R, 193, 9, Sl->ShortTermRefPicSetSize);
        W(R, 202, 4, Dp->NumPocStCurrBefore + Dp->NumPocStCurrAfter + Dp->NumPocLtCurr);
    }
}

void
rkhv_frame_geometry(const rkhv_sps *Sps, rkhv_frame_geom *G)
{
    /* The V4L2 driver sees a width rounded to 64 (frmsize step) and bytesperline == width; the height is rounded to 64
     * here (Linux: 16) so that a partial last CTB row can never be written past the picture. */
    G->HorStride = (Sps->Width + 63) & ~63u;
    G->VerStride = (Sps->Height + 63) & ~63u;
    G->YVirStride = G->HorStride * G->VerStride;
    G->YuvVirStride = G->YVirStride + G->YVirStride / 2;
    /* The block finds the colmv area by itself right behind the picture: 128 bytes per 16x16 as rkvdec_colmv_size(). */
    G->FrameBytes = G->YuvVirStride + 128 * (G->HorStride / 16) * (G->VerStride / 16);
}

void
rkhv_config_registers(uint32_t Regs[RKH_REG_DWORDS], const rkhv_decode_params *Dp, const rkhv_config *Cfg)
{
    unsigned I, N = Dp->NumActiveDpbEntries;

    memset(Regs, 0, RKH_REG_DWORDS * sizeof(uint32_t));
    Regs[RKH_REG_SYSCTRL] = 0u;
    Regs[RKH_REG_PICPAR] = ((Cfg->Geom.HorStride / 16) & 0x1FF) | (((Cfg->Geom.HorStride / 16) & 0x1FF) << 12) |
                           ((Cfg->NumSlices & 0x7FF) << 21);
    Regs[RKH_REG_STRM_RLC_BASE] = Cfg->StreamPhys;
    Regs[RKH_REG_RLCWRITE_BASE] = Cfg->StreamPhys;          /* unused in this mode, but must be a valid address */
    Regs[RKH_REG_STREAM_LEN] = ((Cfg->StreamLen + 15) & ~15u) + 64;
    Regs[RKH_REG_CABACTBL_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkhv_priv_tbl, CabacTable);
    Regs[RKH_REG_DECOUT_BASE] = Cfg->DstPhys;
    Regs[RKH_REG_Y_VIRSTRIDE] = (Cfg->Geom.YVirStride / 16) & 0xFFFFF;
    Regs[RKH_REG_YUV_VIRSTRIDE] = (Cfg->Geom.YuvVirStride / 16) & 0x1FFFFF;
    for (I = 0; I < RKHV_MAX_REFS; I++)
    {
        uint32_t Flags = 0, Ref = Cfg->DstPhys;

        if (I < 4 && N)
        {
            Flags = (((1u << N) - 1) >> (I * 4)) & 0xF;
        }
        if (I < N && Dp->Dpb[I].HasBuffer)
            Ref = Dp->Dpb[I].Phys;
        Regs[RKH_REG_REF0_14_BASE + I] = (Ref & ~0xFu) | Flags;
        Regs[RKH_REG_REF0_14_POC + I] = I < N ? (uint32_t)Dp->Dpb[I].Poc : 0;
    }
    Regs[RKH_REG_REF15_BASE] = Cfg->DstPhys & ~0xFu;        /* not used by HEVC, kept valid for the driver check */
    Regs[RKH_REG_CUR_POC] = (uint32_t)Cfg->CurPoc;
    Regs[RKH_REG_PPS_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkhv_priv_tbl, ParamSet);
    Regs[RKH_REG_RPS_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkhv_priv_tbl, Rps);
    Regs[RKH_REG_ERRORINFO_BASE] = Cfg->TblPhys + (uint32_t)offsetof(rkhv_priv_tbl, ErrInfo);
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Decoder                                                                                                       */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkhv_frame
{
    rkvdec_buf Buf;             /* allocated lazily, kept for reuse */
    int Ref;                    /* 0 unused, 1 short term, 2 long term */
    int32_t Poc;
    int NeededForOutput;
    unsigned LatencyCount;
    unsigned DecodeIdx;
    uint32_t HwUs;
    char Type;
    unsigned CropX, CropY, Width, Height, HorStride, VerStride;
} rkhv_frame;

struct rkhv_dec
{
    rkvdec_os Os;
    int Cached;
    rkhv_sps Sps[RKHV_MAX_SPS];
    rkhv_pps Pps[RKHV_MAX_PPS];

    rkhv_sps Act;
    int ActValid;
    rkhv_frame_geom Geom;
    unsigned DpbSize;
    rkhv_frame Fr[RKHV_MAX_FRAMES];

    rkvdec_buf Priv;
    rkvdec_buf Stream;
    size_t StreamLen;

    int HavePending;
    int Skipping;               /* ignoring the slices of a picture that is not decoded (RASL, no IRAP yet) */
    rkhv_slice_header *Slices;  /* RKHV_MAX_SLICES entries */
    unsigned NumSlices;
    rkhv_slice_header LastIndep;
    int CurNoRasl;              /* NoRaslOutputFlag of the pending picture when it is an IRAP */
    int IrapNoRasl;             /* NoRaslOutputFlag of the last IRAP picture */
    int Started;
    int AfterEos;
    int PicsDecoded;
    int32_t PrevPocLsb, PrevPocMsb;

    unsigned DecodeIdx, OutIdx;
    rkh_stats Stats;
    unsigned MaxPictures;
    char Err[256];

    rkh_output_cb Cb;
    void *CbUser;
    void (*Trace)(void *User, const char *Msg);
    void *TraceUser;
    void (*RegHook)(void *User, const uint32_t *Regs, const rkhv_priv_tbl *Tbl);
    void *RegHookUser;
};

static void
Trace(rkhv_dec *D, const char *Fmt, ...)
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
Fail(rkhv_dec *D, int Code, const char *Fmt, ...)
{
    va_list Ap;

    va_start(Ap, Fmt);
    vsnprintf(D->Err, sizeof(D->Err), Fmt, Ap);
    va_end(Ap);
    return Code;
}

const char *
rkhv_dec_error(const rkhv_dec *Dec)
{
    return Dec->Err;
}

const rkh_stats *
rkhv_dec_stats(const rkhv_dec *Dec)
{
    return &Dec->Stats;
}

void
rkhv_dec_set_max_pictures(rkhv_dec *Dec, unsigned Max)
{
    Dec->MaxPictures = Max;
}

void
rkhv_dec_set_trace(rkhv_dec *Dec, void (*Fn)(void *User, const char *Msg), void *User)
{
    Dec->Trace = Fn;
    Dec->TraceUser = User;
}

void
rkhv_dec_set_reg_hook(rkhv_dec *Dec, void (*Hook)(void *User, const uint32_t *Regs, const rkhv_priv_tbl *Tbl),
                      void *User)
{
    Dec->RegHook = Hook;
    Dec->RegHookUser = User;
}

rkhv_dec *
rkhv_dec_create(const rkvdec_os *Os, int Cached)
{
    rkhv_dec *D = calloc(1, sizeof(*D));

    if (!D)
        return NULL;
    D->Slices = calloc(RKHV_MAX_SLICES, sizeof(*D->Slices));
    if (!D->Slices)
    {
        free(D);
        return NULL;
    }
    D->Os = *Os;
    D->Cached = Cached;
    return D;
}

static void
FreeFrames(rkhv_dec *D)
{
    unsigned I;

    for (I = 0; I < RKHV_MAX_FRAMES; I++)
    {
        if (D->Fr[I].Buf.Virt)
            D->Os.Free(D->Os.Ctx, &D->Fr[I].Buf);
        memset(&D->Fr[I], 0, sizeof(D->Fr[I]));
    }
}

void
rkhv_dec_destroy(rkhv_dec *Dec)
{
    if (!Dec)
        return;
    FreeFrames(Dec);
    if (Dec->Priv.Virt)
        Dec->Os.Free(Dec->Os.Ctx, &Dec->Priv);
    if (Dec->Stream.Virt)
        Dec->Os.Free(Dec->Os.Ctx, &Dec->Stream);
    free(Dec->Slices);
    free(Dec);
}

static int
Emit(rkhv_dec *D, rkhv_frame *F)
{
    rkh_out_frame O;
    int Ret = 0;

    memset(&O, 0, sizeof(O));
    O.Data = F->Buf.Virt;
    O.HorStride = F->HorStride;
    O.VerStride = F->VerStride;
    O.CropX = F->CropX;
    O.CropY = F->CropY;
    O.Width = F->Width;
    O.Height = F->Height;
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
    return Ret;
}

/* Outputs the waiting picture with the lowest POC: 1 if one was output, 0 if none was waiting, <0 on callback error. */
static int
Bump(rkhv_dec *D)
{
    rkhv_frame *Best = NULL;
    unsigned I;
    int Ret;

    for (I = 0; I < RKHV_MAX_FRAMES; I++)
    {
        rkhv_frame *F = &D->Fr[I];

        if (F->NeededForOutput && (!Best || F->Poc < Best->Poc))
            Best = F;
    }
    if (!Best)
        return 0;
    Ret = Emit(D, Best);
    return Ret ? -1 : 1;
}

static int
FlushOutput(rkhv_dec *D)
{
    int R;

    while ((R = Bump(D)) > 0)
        ;
    return R;
}

static unsigned
Fullness(const rkhv_dec *D)
{
    unsigned I, N = 0;

    for (I = 0; I < RKHV_MAX_FRAMES; I++)
        if (D->Fr[I].Ref || D->Fr[I].NeededForOutput)
            N++;
    return N;
}

static unsigned
NumNeeded(const rkhv_dec *D)
{
    unsigned I, N = 0;

    for (I = 0; I < RKHV_MAX_FRAMES; I++)
        if (D->Fr[I].NeededForOutput)
            N++;
    return N;
}

static int
LatencyExceeded(const rkhv_dec *D)
{
    unsigned I, Max;

    if (!D->Act.MaxLatencyIncreasePlus1)
        return 0;
    Max = D->Act.MaxNumReorderPics + D->Act.MaxLatencyIncreasePlus1 - 1;
    for (I = 0; I < RKHV_MAX_FRAMES; I++)
        if (D->Fr[I].NeededForOutput && D->Fr[I].LatencyCount >= Max)
            return 1;
    return 0;
}

static int
EnsureBuf(rkhv_dec *D, rkvdec_buf *B, size_t Size)
{
    if (D->Os.Alloc(D->Os.Ctx, Size, D->Cached, B) != 0)
        return Fail(D, RKH_ERR_NOMEM, "buffer allocation of %lu bytes failed", (unsigned long)Size);
    return RKH_OK;
}

/* Makes Sps the active sequence: flushes and reallocates when the picture geometry or DPB size changes. */
static int
Activate(rkhv_dec *D, const rkhv_sps *S)
{
    rkhv_frame_geom G;
    unsigned Size = S->MaxDecPicBufferingMinus1 + 1u;
    int R;

    rkhv_frame_geometry(S, &G);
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
        rkhv_priv_tbl *T;

        R = EnsureBuf(D, &D->Priv, sizeof(rkhv_priv_tbl));
        if (R)
            return R;
        T = (rkhv_priv_tbl *)D->Priv.Virt;
        memcpy(T->CabacTable, rkvdec_hevc_cabac_table, sizeof(T->CabacTable));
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
    Trace(D, "sequence %ux%u, ctb %u, dpb size %u, frame buffer %u bytes", S->Width, S->Height, S->CtbSize, Size,
          G.FrameBytes);
    return RKH_OK;
}

static rkhv_frame *
GetFrame(rkhv_dec *D)
{
    unsigned I, Allocated = 0;

    for (I = 0; I < RKHV_MAX_FRAMES; I++)
        if (!D->Fr[I].Ref && !D->Fr[I].NeededForOutput && D->Fr[I].Buf.Virt)
            return &D->Fr[I];
    for (I = 0; I < RKHV_MAX_FRAMES; I++)
        if (D->Fr[I].Buf.Virt)
            Allocated++;
    if (Allocated >= D->DpbSize + 2 || Allocated >= RKHV_MAX_FRAMES)
        return NULL;
    for (I = 0; I < RKHV_MAX_FRAMES; I++)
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
AppendSlice(rkhv_dec *D, const rkhv_nal *Nal)
{
    size_t Need = D->StreamLen + Nal->Size + 3 + 96;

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

/* One reference picture set member found (or not) in the DPB. */
typedef struct rkhv_rps_pic
{
    int32_t Poc;
    int LongTerm;
    rkhv_frame *Frame;          /* NULL: missing */
} rkhv_rps_pic;

static int
DecodePicture(rkhv_dec *D)
{
    const rkhv_slice_header *H = &D->Slices[0];
    const rkhv_pps *Pps = &D->Pps[H->PpsId];
    const rkhv_sps *S = &D->Sps[Pps->SpsId];
    rkhv_frame *Cur;
    rkhv_decode_params *Dp;
    rkhv_slice_params *Sl;
    rkhv_priv_tbl *Tbl;
    rkhv_config Cfg;
    rkvdec_decode_result Res;
    rkhv_rps_pic Before[32], After[32], LtCurr[32], FollSt[32], FollLt[32];
    unsigned NumBefore = 0, NumAfter = 0, NumLtCurr = 0, NumFollSt = 0, NumFollLt = 0;
    uint8_t InRps[RKHV_MAX_FRAMES];
    uint32_t Regs[RKH_REG_DWORDS];
    int32_t Poc, MaxLsb, Msb;
    int IsIrap, IsIdr, NoRasl, R, N = 0, OutputFlag;
    unsigned I, J, NalType = H->NalType;

    if (Pps->Unsupported[0])
        return Fail(D, RKH_ERR_UNSUPPORTED, "%s", Pps->Unsupported);
    if (S->Unsupported[0])
        return Fail(D, RKH_ERR_UNSUPPORTED, "%s", S->Unsupported);
    if (S->BitDepthLumaMinus8 != 0 || S->BitDepthChromaMinus8 != 0)
        return Fail(D, RKH_ERR_UNSUPPORTED, "%u-bit HEVC is not supported (8-bit only)", S->BitDepthLumaMinus8 + 8u);
    if (S->ChromaFormatIdc != 1 || S->SeparateColourPlane)
        return Fail(D, RKH_ERR_UNSUPPORTED, "chroma_format_idc %u%s is not supported (4:2:0 only)",
                    S->ChromaFormatIdc, S->SeparateColourPlane ? " with separate planes" : "");
    if (S->Width > 4096 || S->Height > 2304)
        return Fail(D, RKH_ERR_UNSUPPORTED, "picture %ux%u exceeds the hardware limit of 4096x2304", S->Width, S->Height);
    if (Pps->TilesEnabled)
    {
        uint16_t Cols[RKHV_MAX_TILE_COLS], Rows[RKHV_MAX_TILE_ROWS];
        unsigned SumC = 0, SumR = 0;

        if (Pps->NumTileColumnsMinus1 + 1u > S->PicWidthInCtbs || Pps->NumTileRowsMinus1 + 1u > S->PicHeightInCtbs)
            return Fail(D, RKH_ERR_SYNTAX, "more tiles than CTBs");
        rkhv_tile_layout(S, Pps, Cols, Rows);
        for (I = 0; I <= Pps->NumTileColumnsMinus1; I++)
            SumC += Cols[I];
        for (I = 0; I <= Pps->NumTileRowsMinus1; I++)
            SumR += Rows[I];
        if (SumC != S->PicWidthInCtbs || SumR != S->PicHeightInCtbs)
            return Fail(D, RKH_ERR_SYNTAX, "tile layout does not cover the picture");
    }
    R = Activate(D, S);
    if (R)
        return R;

    IsIrap = NalType >= RKHV_NAL_BLA_W_LP && NalType <= 23;
    IsIdr = NalType == RKHV_NAL_IDR_W_RADL || NalType == RKHV_NAL_IDR_N_LP;
    NoRasl = IsIrap && D->CurNoRasl;

    /* 8.3.1 picture order count */
    MaxLsb = 1 << S->Log2MaxPocLsb;
    if (NoRasl)
        Msb = 0;
    else
    {
        int32_t Lsb = (int32_t)H->PicOrderCntLsb;

        if (Lsb < D->PrevPocLsb && D->PrevPocLsb - Lsb >= MaxLsb / 2)
            Msb = D->PrevPocMsb + MaxLsb;
        else if (Lsb > D->PrevPocLsb && Lsb - D->PrevPocLsb > MaxLsb / 2)
            Msb = D->PrevPocMsb - MaxLsb;
        else
            Msb = D->PrevPocMsb;
    }
    Poc = Msb + (int32_t)H->PicOrderCntLsb;

    /* 8.3.2 reference picture set. An IRAP with NoRaslOutputFlag references nothing. */
    memset(InRps, 0, sizeof(InRps));
    if (NoRasl)
    {
        for (I = 0; I < RKHV_MAX_FRAMES; I++)
            D->Fr[I].Ref = 0;
    }
    else if (!IsIdr)
    {
        const rkhv_st_rps *St = &H->StRps;

        for (I = 0; I < St->NumNegative; I++)
        {
            rkhv_rps_pic *P = St->UsedS0[I] ? &Before[NumBefore++] : &FollSt[NumFollSt++];

            P->Poc = Poc + St->DeltaPocS0[I];
            P->LongTerm = 0;
            P->Frame = NULL;
        }
        for (I = 0; I < St->NumPositive; I++)
        {
            rkhv_rps_pic *P = St->UsedS1[I] ? &After[NumAfter++] : &FollSt[NumFollSt++];

            P->Poc = Poc + St->DeltaPocS1[I];
            P->LongTerm = 0;
            P->Frame = NULL;
        }
        for (I = 0; I < H->NumLongTerm; I++)
        {
            int32_t PocLt = H->LtPocLsb[I];
            int Msb_ = H->LtDeltaPocMsbPresent[I];
            rkhv_rps_pic *P = H->LtUsedByCurr[I] ? &LtCurr[NumLtCurr++] : &FollLt[NumFollLt++];

            if (Msb_)
                PocLt += Poc - (int32_t)H->LtDeltaPocMsbCycle[I] * MaxLsb - (Poc & (MaxLsb - 1));
            P->Poc = PocLt;
            P->LongTerm = 1;
            P->Frame = NULL;
            /* candidates: any reference picture; matched by LSBs only unless the MSB is present */
            for (J = 0; J < RKHV_MAX_FRAMES; J++)
            {
                rkhv_frame *F = &D->Fr[J];

                if (!F->Ref || InRps[J])
                    continue;
                if (Msb_ ? F->Poc == PocLt : (F->Poc & (MaxLsb - 1)) == PocLt)
                {
                    P->Frame = F;
                    P->Poc = F->Poc;
                    InRps[J] = 2;
                    break;
                }
            }
        }
        for (I = 0; I < NumBefore + NumAfter + NumFollSt; I++)
        {
            rkhv_rps_pic *P = I < NumBefore ? &Before[I] : (I < NumBefore + NumAfter ? &After[I - NumBefore]
                                                             : &FollSt[I - NumBefore - NumAfter]);

            for (J = 0; J < RKHV_MAX_FRAMES; J++)
            {
                rkhv_frame *F = &D->Fr[J];

                if (F->Ref == 1 && !InRps[J] && F->Poc == P->Poc)
                {
                    P->Frame = F;
                    InRps[J] = 1;
                    break;
                }
            }
        }
        /* everything not in the RPS is no longer a reference */
        for (J = 0; J < RKHV_MAX_FRAMES; J++)
        {
            if (D->Fr[J].Ref && !InRps[J])
                D->Fr[J].Ref = 0;
            else if (InRps[J] == 2)
                D->Fr[J].Ref = 2;
        }
    }
    else
    {
        for (I = 0; I < RKHV_MAX_FRAMES; I++)
            D->Fr[I].Ref = 0;
    }

    /* C.5.2.2: output and removal of pictures before the current one is decoded. */
    if (NoRasl && D->PicsDecoded > 0)
    {
        if (FlushOutput(D) < 0)
            return Fail(D, RKH_ERR_STATE, "output callback failed");
    }
    else
    {
        while (NumNeeded(D) > S->MaxNumReorderPics || LatencyExceeded(D) || Fullness(D) >= D->DpbSize)
        {
            R = Bump(D);
            if (R < 0)
                return Fail(D, RKH_ERR_STATE, "output callback failed");
            if (R == 0)
                break;
        }
    }
    Cur = GetFrame(D);
    while (!Cur)
    {
        R = Bump(D);
        if (R < 0)
            return Fail(D, RKH_ERR_STATE, "output callback failed");
        if (R == 0)
            break;
        Cur = GetFrame(D);
    }
    if (!Cur)
        return Fail(D, RKH_ERR_STATE, "no free frame buffer (DPB overflow)");
    Cur->Ref = 0;
    Cur->NeededForOutput = 0;
    Cur->Poc = Poc;
    Cur->DecodeIdx = D->DecodeIdx;
    Cur->HwUs = 0;
    Cur->Type = H->SliceType == RKHV_SLICE_I ? 'I' : (H->SliceType == RKHV_SLICE_B ? 'B' : 'P');
    Cur->CropX = S->CropLeft;
    Cur->CropY = S->CropTop;
    Cur->Width = S->Width - S->CropLeft - S->CropRight;
    Cur->Height = S->Height - S->CropTop - S->CropBottom;
    Cur->HorStride = D->Geom.HorStride;
    Cur->VerStride = D->Geom.VerStride;
    Cur->LatencyCount = 0;

    /* DPB array: StCurrBefore, StCurrAfter, LtCurr, then the "foll" pictures that are still available. */
    Dp = calloc(1, sizeof(*Dp));
    Sl = calloc(D->NumSlices, sizeof(*Sl));
    if (!Dp || !Sl)
    {
        free(Dp);
        free(Sl);
        return RKH_ERR_NOMEM;
    }
    Dp->Idr = IsIdr;
    Dp->NumPocStCurrBefore = (uint8_t)NumBefore;
    Dp->NumPocStCurrAfter = (uint8_t)NumAfter;
    Dp->NumPocLtCurr = (uint8_t)NumLtCurr;
    {
        const rkhv_rps_pic *Sets[5] = { Before, After, LtCurr, FollSt, FollLt };
        const unsigned Counts[5] = { NumBefore, NumAfter, NumLtCurr, NumFollSt, NumFollLt };
        unsigned K;

        for (K = 0; K < 5; K++)
            for (I = 0; I < Counts[K]; I++)
            {
                const rkhv_rps_pic *P = &Sets[K][I];

                if (N >= RKHV_MAX_REFS)
                    break;
                if (K >= 3 && !P->Frame)
                    continue;           /* a missing "foll" picture is of no interest */
                Dp->Dpb[N].Poc = P->Poc;
                Dp->Dpb[N].LongTerm = P->LongTerm;
                Dp->Dpb[N].HasBuffer = P->Frame != NULL;
                Dp->Dpb[N].Phys = P->Frame ? P->Frame->Buf.Phys : 0;
                N++;
            }
        Dp->NumActiveDpbEntries = (uint8_t)N;
    }

    /* 8.3.4 reference picture lists per slice segment. */
    for (J = 0; J < D->NumSlices; J++)
    {
        const rkhv_slice_header *Sh = &D->Slices[J];
        rkhv_slice_params *P = &Sl[J];
        unsigned Total = NumBefore + NumAfter + NumLtCurr, List, K;

        P->SliceType = Sh->SliceType;
        P->SlicePicOrderCnt = Poc;
        P->ShortTermRefPicSetSize = Sh->ShortTermRefPicSetSize;
        P->LongTermRefPicSetSize = Sh->LongTermRefPicSetSize;
        P->NumRefIdxL0Active = Sh->NumRefIdxActive[0];
        P->NumRefIdxL1Active = Sh->NumRefIdxActive[1];
        if (Sh->SliceType == RKHV_SLICE_I)
            continue;
        if (Total == 0 || Total > RKHV_MAX_REFS)
        {
            free(Dp);
            free(Sl);
            return Fail(D, RKH_ERR_STATE, "P/B slice without reference pictures");
        }
        for (List = 0; List < (Sh->SliceType == RKHV_SLICE_B ? 2u : 1u); List++)
        {
            uint8_t Temp[48];
            unsigned TempLen = Sh->NumRefIdxActive[List] > Total ? Sh->NumRefIdxActive[List] : Total, Pos = 0;
            uint8_t *Out = List ? P->RefIdxL1 : P->RefIdxL0;

            for (; Pos < TempLen; )
            {
                /* list 0 order: before, after, lt; list 1: after, before, lt */
                for (K = 0; K < (List ? NumAfter : NumBefore) && Pos < TempLen; K++)
                    Temp[Pos++] = (uint8_t)((List ? NumBefore : 0) + K);
                for (K = 0; K < (List ? NumBefore : NumAfter) && Pos < TempLen; K++)
                    Temp[Pos++] = (uint8_t)((List ? 0 : NumBefore) + K);
                for (K = 0; K < NumLtCurr && Pos < TempLen; K++)
                    Temp[Pos++] = (uint8_t)(NumBefore + NumAfter + K);
            }
            for (K = 0; K < Sh->NumRefIdxActive[List]; K++)
            {
                unsigned E = Sh->RefPicListModificationFlag[List] ? Sh->ListEntry[List][K] : K;

                if (E >= TempLen)
                {
                    free(Dp);
                    free(Sl);
                    return Fail(D, RKH_ERR_SYNTAX, "list_entry %u out of range", E);
                }
                Out[K] = Temp[E];
            }
        }
    }

    Tbl = (rkhv_priv_tbl *)D->Priv.Virt;
    if (S->ScalingListEnabled)
        rkhv_assemble_hw_scaling_list(Pps->ScalingListDataPresent ? &Pps->Scaling : &S->Scaling, &Tbl->ScalingList);
    else
        memset(&Tbl->ScalingList, 0, sizeof(Tbl->ScalingList));
    rkhv_assemble_hw_pps(Tbl, D->Priv.Phys, S, Pps);
    rkhv_assemble_hw_rps(Tbl, S, Dp, Sl, D->NumSlices);

    memset(&Cfg, 0, sizeof(Cfg));
    Cfg.StreamPhys = D->Stream.Phys;
    Cfg.StreamLen = (uint32_t)D->StreamLen;
    Cfg.TblPhys = D->Priv.Phys;
    Cfg.DstPhys = Cur->Buf.Phys;
    Cfg.NumSlices = D->NumSlices;
    Cfg.CurPoc = Poc;
    Cfg.Geom = D->Geom;
    rkhv_config_registers(Regs, Dp, &Cfg);
    if (D->RegHook)
        D->RegHook(D->RegHookUser, Regs, Tbl);

    memset(D->Stream.Virt + D->StreamLen, 0, 80);
    D->Os.Sync(D->Os.Ctx, &D->Stream, 0, D->StreamLen + 80, RKVDEC_SYNC_TO_DEVICE);
    D->Os.Sync(D->Os.Ctx, &D->Priv, offsetof(rkhv_priv_tbl, ScalingList),
               offsetof(rkhv_priv_tbl, Pad) - offsetof(rkhv_priv_tbl, ScalingList), RKVDEC_SYNC_TO_DEVICE);

    memset(&Res, 0, sizeof(Res));
    R = D->Os.Decode(D->Os.Ctx, Regs, RKH_REG_DWORDS, 2000, &Res);
    free(Dp);
    free(Sl);
    if (R != 0)
        return Fail(D, RKH_ERR_HW, "hardware decode of picture %u failed (code %d, status 0x%08x, %s)",
                    D->DecodeIdx, R, (unsigned)Res.IntStatus, Res.TimedOut ? "timeout" : "error/not ready");
    D->Os.Sync(D->Os.Ctx, &Cur->Buf, 0, D->Geom.YuvVirStride, RKVDEC_SYNC_FROM_DEVICE);
    Cur->HwUs = Res.ElapsedUs;
    D->Stats.HwUsTotal += Res.ElapsedUs;
    D->Stats.Pictures++;
    D->DecodeIdx++;
    D->PicsDecoded++;
    Trace(D, "pic %u type %c nal %u poc %d refs %d slices %u hw %u us", Cur->DecodeIdx, Cur->Type, NalType, (int)Poc, N,
          D->NumSlices, (unsigned)Res.ElapsedUs);

    /* C.5.2.3: the current picture is a short-term reference; output marking and "additional bumping". */
    Cur->Ref = 1;
    OutputFlag = H->PicOutputFlag;
    if ((NalType == RKHV_NAL_RASL_N || NalType == RKHV_NAL_RASL_R) && D->IrapNoRasl)
        OutputFlag = 0;
    if (OutputFlag)
    {
        for (I = 0; I < RKHV_MAX_FRAMES; I++)
            if (&D->Fr[I] != Cur && D->Fr[I].NeededForOutput && D->Fr[I].Poc > Poc)
                D->Fr[I].LatencyCount++;
        Cur->NeededForOutput = 1;
    }
    while (NumNeeded(D) > S->MaxNumReorderPics || LatencyExceeded(D))
    {
        R = Bump(D);
        if (R < 0)
            return Fail(D, RKH_ERR_STATE, "output callback failed");
        if (R == 0)
            break;
    }

    /* prevTid0Pic: TemporalId 0 and not RASL, RADL or a sub-layer non-reference picture */
    if (H->TemporalId == 0 && !(NalType >= RKHV_NAL_RADL_N && NalType <= RKHV_NAL_RASL_R) &&
        !(NalType < 16 && (NalType & 1) == 0))
    {
        D->PrevPocLsb = Poc & (MaxLsb - 1);
        D->PrevPocMsb = Poc - D->PrevPocLsb;
    }
    return RKH_OK;
}

static int
FinishPicture(rkhv_dec *D)
{
    int R;

    if (!D->HavePending)
        return RKH_OK;
    D->HavePending = 0;
    if (D->MaxPictures && D->Stats.Pictures >= D->MaxPictures)
        R = RKH_OK;
    else
        R = DecodePicture(D);
    D->StreamLen = 0;
    D->NumSlices = 0;
    return R;
}

int
rkhv_dec_decode(rkhv_dec *D, const uint8_t *Data, size_t Size, rkh_output_cb Cb, void *User)
{
    size_t Pos = 0;
    rkhv_nal Nal;
    int R;

    D->Cb = Cb;
    D->CbUser = User;
    while (rkhv_nal_next(Data, Size, &Pos, &Nal))
    {
        if (Nal.LayerId != 0 || Nal.TemporalId < 0)
            continue;
        switch (Nal.Type)
        {
            case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9:
            case 16: case 17: case 18: case 19: case 20: case 21:
            {
                rkhv_slice_header H;
                int IsIrap = Nal.Type >= 16;
                int First = (Nal.Size > 2) && (Nal.Data[2] & 0x80);

                if (D->MaxPictures && D->Stats.Pictures >= D->MaxPictures)
                    break;
                if (First)
                {
                    R = FinishPicture(D);
                    if (R)
                        return R;
                    D->Skipping = 0;
                    if (IsIrap)
                    {
                        D->CurNoRasl = Nal.Type != RKHV_NAL_CRA || !D->Started || D->AfterEos;
                        D->IrapNoRasl = D->CurNoRasl;
                        D->AfterEos = 0;
                        D->Started = 1;
                    }
                    else if (!D->Started || ((Nal.Type == RKHV_NAL_RASL_N || Nal.Type == RKHV_NAL_RASL_R) &&
                                             D->IrapNoRasl))
                        D->Skipping = 1;        /* before the first IRAP, or a RASL picture of a CRA/BLA start */
                }
                if (D->Skipping || (!First && !D->HavePending))
                    break;
                R = rkhv_parse_slice_header(Nal.Data, Nal.Size, D->Sps, D->Pps, D->NumSlices ? &D->LastIndep : NULL, &H);
                if (R == RKH_ERR_STATE)
                    return Fail(D, R, "slice refers to a missing SPS/PPS");
                if (R)
                    return Fail(D, R, "malformed slice header");
                if (D->NumSlices >= RKHV_MAX_SLICES)
                    return Fail(D, RKH_ERR_UNSUPPORTED, "more than %u slices per picture", RKHV_MAX_SLICES);
                if (D->NumSlices && H.PpsId != D->Slices[0].PpsId)
                    return Fail(D, RKH_ERR_SYNTAX, "slices of one picture use different PPS ids");
                if (!D->HavePending)
                {
                    D->HavePending = 1;
                    D->StreamLen = 0;
                    D->NumSlices = 0;
                    if (!D->Stream.Virt)
                    {
                        R = EnsureBuf(D, &D->Stream, 512 * 1024);
                        if (R)
                            return R;
                    }
                }
                if (!H.DependentSliceSegment)
                    D->LastIndep = H;
                D->Slices[D->NumSlices++] = H;
                R = AppendSlice(D, &Nal);
                if (R)
                    return Fail(D, R, "out of memory for the stream buffer");
                break;
            }
            case RKHV_NAL_VPS:
                R = FinishPicture(D);
                if (R)
                    return R;
                break;
            case RKHV_NAL_SPS:
            {
                rkhv_sps S;

                R = FinishPicture(D);
                if (R)
                    return R;
                R = rkhv_parse_sps(Nal.Data, Nal.Size, &S);
                if (R)
                    return Fail(D, R, "malformed SPS");
                D->Sps[S.SpsId] = S;
                break;
            }
            case RKHV_NAL_PPS:
            {
                rkhv_pps P;

                R = FinishPicture(D);
                if (R)
                    return R;
                R = rkhv_parse_pps(Nal.Data, Nal.Size, &P);
                if (R)
                    return Fail(D, R, "malformed PPS");
                D->Pps[P.PpsId] = P;
                break;
            }
            case RKHV_NAL_AUD:
            case 39:                            /* prefix SEI */
                R = FinishPicture(D);
                if (R)
                    return R;
                break;
            case RKHV_NAL_EOS:
            case RKHV_NAL_EOB:
                R = FinishPicture(D);
                if (R)
                    return R;
                D->AfterEos = 1;
                break;
            default:
                break;
        }
    }
    return RKH_OK;
}

int
rkhv_dec_flush(rkhv_dec *D, rkh_output_cb Cb, void *User)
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
