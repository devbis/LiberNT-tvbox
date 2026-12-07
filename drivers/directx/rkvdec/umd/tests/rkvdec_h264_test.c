/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host unit test for rkvdec_h264.c: parsing, DPB/output order, reference lists, packet/RPS/register
 *              construction, driven through a mock rkvdec_os that applies the kernel driver's address validation.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * Build and run (from this directory):
 *   cc -std=c99 -Wall -Wextra -Werror -I.. -o /tmp/rkvdec_h264_test rkvdec_h264_test.c ../rkvdec_h264.c \
 *      ../rkvdec_cabac_tables.c && /tmp/rkvdec_h264_test streams
 * streams/expected.txt (written by gen_streams.sh from ffprobe) provides width, height, level and the display order
 * of picture types for every stream.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rkvdec_h264.h"

static int g_Failures;
static int g_Checks;

#define CHECK(Cond, ...)                                                                                          \
    do                                                                                                            \
    {                                                                                                             \
        g_Checks++;                                                                                               \
        if (!(Cond))                                                                                              \
        {                                                                                                         \
            g_Failures++;                                                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                           \
            printf(__VA_ARGS__);                                                                                  \
            printf("\n");                                                                                         \
        }                                                                                                         \
    } while (0)

/* ----------------------------------------------------------------------------------------------------------- */
/* Mock OS                                                                                                     */
/* ----------------------------------------------------------------------------------------------------------- */

#define MAX_MOCK_BUFS 64

typedef struct MOCKBUF
{
    int Used;
    uint32_t Phys;
    size_t Size;
    uint8_t *Virt;
} MOCKBUF;

typedef struct MOCK
{
    MOCKBUF Bufs[MAX_MOCK_BUFS];
    uint32_t NextPhys;
    unsigned Decodes;
    unsigned Violations;
    uint32_t LastRegs[RKH_REG_DWORDS];
} MOCK;

static int
MockAlloc(void *Ctx, size_t Size, int Cached, rkvdec_buf *Buf)
{
    MOCK *M = Ctx;
    int I;

    (void)Cached;
    for (I = 0; I < MAX_MOCK_BUFS; I++)
    {
        if (!M->Bufs[I].Used)
        {
            size_t Rounded = (Size + 4095) & ~(size_t)4095;

            M->Bufs[I].Virt = calloc(1, Rounded);
            M->Bufs[I].Used = 1;
            M->Bufs[I].Size = Rounded;
            M->Bufs[I].Phys = M->NextPhys;
            M->NextPhys += (uint32_t)Rounded;
            Buf->Id = (uint32_t)I + 1;
            Buf->Size = Rounded;
            Buf->Phys = M->Bufs[I].Phys;
            Buf->Virt = M->Bufs[I].Virt;
            Buf->Cached = 1;
            return 0;
        }
    }
    return -1;
}

static void
MockFree(void *Ctx, rkvdec_buf *Buf)
{
    MOCK *M = Ctx;

    free(M->Bufs[Buf->Id - 1].Virt);
    memset(&M->Bufs[Buf->Id - 1], 0, sizeof(M->Bufs[0]));
    memset(Buf, 0, sizeof(*Buf));
}

static int
MockSync(void *Ctx, const rkvdec_buf *Buf, size_t Off, size_t Len, int Dir)
{
    (void)Ctx;
    (void)Dir;
    return (Off + Len <= Buf->Size) ? 0 : -1;
}

static int
Owned(const MOCK *M, uint64_t Addr, uint64_t Extra)
{
    int I;

    for (I = 0; I < MAX_MOCK_BUFS; I++)
        if (M->Bufs[I].Used && Addr >= M->Bufs[I].Phys && Addr + Extra <= (uint64_t)M->Bufs[I].Phys + M->Bufs[I].Size)
            return 1;
    return 0;
}

/* Mirrors ValidateRegs() of the kernel driver (drivers/directx/rkvdec/rkvdec.c). */
static int
KernelValidate(const MOCK *M, const uint32_t *R, unsigned Num)
{
    static const struct { unsigned Off; int Optional; } Addr[] = {
        { 0x010, 0 }, { 0x018, 0 }, { 0x01C, 0 }, { 0x0A4, 0 }, { 0x0A8, 0 }, { 0x0AC, 0 },
        { 0x12C, 1 }, { 0x138, 1 }, { 0x17C, 1 }, { 0x180, 1 },
    };
    unsigned I;

    if (Num * 4 <= 0x180)
        return 0;
    if (((R[2] >> 20) & 3) != 1 && ((R[2] >> 20) & 3) != 0)
        return 0;
    for (I = 0; I < sizeof(Addr) / sizeof(Addr[0]); I++)
    {
        uint32_t V = R[Addr[I].Off / 4];
        uint64_t Extra = 0;

        if (V == 0)
        {
            if (!Addr[I].Optional)
                return 0;
            continue;
        }
        if (Addr[I].Off == 0x01C)
            Extra = (uint64_t)(R[9] & 0x1FFFFF) * 16;
        if (Addr[I].Off == 0x010)
            Extra = R[5];
        if (!Owned(M, V, Extra))
            return 0;
    }
    for (I = 0; I < 16; I++)
    {
        uint32_t V = R[I < 15 ? 10 + I : 48] & ~0xFu;

        if (V == 0 || !Owned(M, V, 0))
            return 0;
    }
    for (I = 0; I < 16; I++)
    {
        uint32_t V = R[0x13C / 4 + I];

        if (V != 0 && !Owned(M, V, 0))
            return 0;
    }
    return 1;
}

static int
MockDecode(void *Ctx, const uint32_t *Regs, unsigned Num, unsigned TimeoutMs, rkvdec_decode_result *Res)
{
    MOCK *M = Ctx;

    (void)TimeoutMs;
    M->Decodes++;
    if (!KernelValidate(M, Regs, Num))
        M->Violations++;
    memcpy(M->LastRegs, Regs, sizeof(M->LastRegs));
    Res->IntStatus = 1u << 12;
    Res->ElapsedUs = 100;
    Res->TimedOut = 0;
    return 0;
}

/* ----------------------------------------------------------------------------------------------------------- */
/* Helpers                                                                                                     */
/* ----------------------------------------------------------------------------------------------------------- */

static uint8_t *
LoadFile(const char *Path, size_t *Size)
{
    FILE *F = fopen(Path, "rb");
    uint8_t *D;

    if (!F)
        return NULL;
    fseek(F, 0, SEEK_END);
    *Size = (size_t)ftell(F);
    fseek(F, 0, SEEK_SET);
    D = malloc(*Size + 1);
    if (fread(D, 1, *Size, F) != *Size)
    {
        free(D);
        D = NULL;
    }
    fclose(F);
    return D;
}

/* ----------------------------------------------------------------------------------------------------------- */
/* Unit tests of the primitives                                                                                */
/* ----------------------------------------------------------------------------------------------------------- */

static void
TestBits(void)
{
    /* 1 | 010 | 011 | 00100 | 00101 | 0001000 -> ue: 0 1 2 3 4 7 */
    static const uint8_t D[] = { 0xA6, 0x42, 0x88, 0x00 };
    rkh_bits B;
    uint8_t Raw[] = { 0, 0, 3, 1, 0, 0, 3, 0, 0, 3, 5 }, Out[sizeof(Raw)];

    rkh_bits_init(&B, D, sizeof(D));
    CHECK(rkh_ue(&B) == 0, "ue 0");
    CHECK(rkh_ue(&B) == 1, "ue 1");
    CHECK(rkh_ue(&B) == 2, "ue 2");
    CHECK(rkh_ue(&B) == 3, "ue 3");
    CHECK(rkh_ue(&B) == 4, "ue 4");
    CHECK(rkh_ue(&B) == 7, "ue 7");
    rkh_bits_init(&B, D, sizeof(D));
    rkh_u(&B, 1);
    CHECK(rkh_se(&B) == 1 && rkh_se(&B) == -1, "se +1 -1");     /* 010 -> k=1 -> +1, 011 -> k=2 -> -1 */
    CHECK(rkh_unescape(Raw, sizeof(Raw), Out) == 8, "unescape length");
    CHECK(Out[2] == 1 && Out[5] == 0 && Out[6] == 0 && Out[7] == 5, "unescape content");
    {
        uint8_t Rbsp[] = { 0x12, 0x80 };

        rkh_bits_init(&B, Rbsp, 2);
        rkh_u(&B, 7);
        CHECK(rkh_more_rbsp_data(&B) == 1, "more data before the stop bit");
        rkh_u(&B, 1);
        CHECK(rkh_more_rbsp_data(&B) == 0, "no more data at the stop bit");
    }
}

static void
TestBitWriter(void)
{
    uint32_t B[8] = { 0 };

    rkh_set_bw_field(B, 184, 32, 0xDEADBEEFu);                  /* straddles words 5/6 */
    CHECK(rkh_get_bw_field(B, 184, 32) == 0xDEADBEEFu, "bw 32-bit straddle");
    CHECK(B[5] == 0xEF000000u && B[6] == 0x00DEADBEu, "bw words %08x %08x", B[5], B[6]);
    rkh_set_bw_field(B, 3, 5, 0x1F);
    rkh_set_bw_field(B, 4, 2, 0);
    CHECK(B[0] == 0xC8u, "bw masking %08x", B[0]);
    rkh_set_bw_field(B, 156, 7, (uint32_t)-3);                  /* negative, 7-bit field */
    CHECK(rkh_get_bw_field(B, 156, 7) == 0x7D, "bw negative");
}

static void
TestScalingDefaults(void)
{
    /* SPS without matrices -> flat 16; PPS flat. */
    rkh_sps S;
    rkh_pps P;
    uint8_t L4[6][16], L8[6][64];

    memset(&S, 0, sizeof(S));
    memset(&P, 0, sizeof(P));
    memset(S.Scaling4x4, 16, sizeof(S.Scaling4x4));
    memset(S.Scaling8x8, 16, sizeof(S.Scaling8x8));
    CHECK(rkh_resolve_scaling(&S, &P, L4, L8) == 0 && L4[0][5] == 16 && L8[5][63] == 16, "flat scaling");
    /* PPS present, no list signalled: rule A -> default lists (raster order, Intra4x4 first entries 6 13 / 13 20). */
    P.ScalingMatrixPresent = 1;
    CHECK(rkh_resolve_scaling(&S, &P, L4, L8) == 1, "scaling present");
    CHECK(L4[0][0] == 6 && L4[0][1] == 13 && L4[0][4] == 13 && L4[0][15] == 42, "default intra 4x4 %u %u %u", L4[0][0],
          L4[0][1], L4[0][4]);
    CHECK(L4[3][0] == 10 && L4[3][15] == 34 && L4[1][0] == 6 && L4[4][0] == 10, "default inter 4x4 and chroma fall-back");
    CHECK(L8[0][0] == 6 && L8[1][0] == 9 && L8[2][0] == 6 && L8[3][0] == 9 && L8[0][63] == 42 && L8[1][63] == 35,
          "default 8x8");
}

/* ----------------------------------------------------------------------------------------------------------- */
/* Per-stream pipeline test                                                                                    */
/* ----------------------------------------------------------------------------------------------------------- */

typedef struct EXPECT
{
    char Name[64];
    unsigned Width, Height, Level;
    char Types[256];
} EXPECT;

typedef struct STREAMCTX
{
    const EXPECT *E;
    MOCK *M;
    rkh_dec *Dec;
    unsigned Out;
    char OutTypes[256];
    int32_t LastPoc;
    unsigned LastDecode;
    const uint8_t *Data;
    size_t Size;
    rkh_sps Sps;
    rkh_pps Pps[256];
    int HaveSps;
    unsigned Pictures, PBPics, BPics;
    uint64_t StreamBytesSeen;
    unsigned WithRefs;
} STREAMCTX;

static int
OutCb(void *User, const rkh_out_frame *F)
{
    STREAMCTX *C = User;

    if (C->Out < sizeof(C->OutTypes) - 1)
        C->OutTypes[C->Out] = F->SliceType;
    C->Out++;
    return 0;
}

static unsigned
Entry(const uint32_t *Rps, unsigned List, unsigned I, unsigned *Valid)
{
    unsigned V = rkh_get_bw_field(Rps, 288 + List * 7 * 32 + I * 7, 5);

    *Valid = V >> 4;
    return V & 15;
}

static int32_t
RegPoc(const uint32_t *R, unsigned Id, int Bottom)
{
    if (!Bottom)
    {
        if (Id <= 7)
            return (int32_t)R[RKH_REG_REF0_14_POC + Id * 2];
        if (Id <= 14)
            return (int32_t)R[RKH_REG_REF15_29_POC + (Id - 8) * 2 + 1];
        return (int32_t)R[RKH_REG_REF30_POC];
    }
    if (Id <= 6)
        return (int32_t)R[RKH_REG_REF0_14_POC + Id * 2 + 1];
    if (Id <= 14)
        return (int32_t)R[RKH_REG_REF15_29_POC + (Id - 7) * 2];
    return (int32_t)R[RKH_REG_REF31_POC];
}

/* Called with the final register image of each picture, before submission. */
static void
RegHook(void *User, const uint32_t *R, const rkh_priv_tbl *T)
{
    STREAMCTX *C = User;
    const rkh_sps *S = &C->Sps;
    unsigned I, NRefs = 0, Mbw = rkh_sps_width_mbs(S), Mbh = rkh_sps_height_mbs(S);
    int32_t Cur = (int32_t)R[RKH_REG_CUR_POC];
    int32_t CurPoc = Cur < (int32_t)R[RKH_REG_CUR_POC1] ? Cur : (int32_t)R[RKH_REG_CUR_POC1];
    uint32_t Dst = R[RKH_REG_DECOUT_BASE];
    const uint8_t *Stream = NULL;
    int I2;

    C->Pictures++;
    /* common registers */
    CHECK(((R[RKH_REG_SYSCTRL] >> 20) & 3) == 1, "dec_mode H264");
    CHECK((R[RKH_REG_PICPAR] & 0x1FF) == Mbw && ((R[RKH_REG_PICPAR] >> 12) & 0x1FF) == Mbw, "hor_virstride %u mbs",
          Mbw);
    CHECK(((R[RKH_REG_PICPAR] >> 11) & 1) == 1 && (R[RKH_REG_PICPAR] >> 21) == 0x7FF, "slice_num bits");
    CHECK(R[RKH_REG_Y_VIRSTRIDE] * 16 == Mbw * 16 * Mbh * 16, "y_virstride");
    CHECK(R[RKH_REG_YUV_VIRSTRIDE] * 16 == (S->ChromaFormatIdc ? Mbw * 16 * Mbh * 16 * 3 / 2 : Mbw * 16 * Mbh * 16),
          "yuv_virstride");
    CHECK(R[RKH_REG_RLCWRITE_BASE] == R[RKH_REG_STRM_RLC_BASE], "rlcwrite == strm base");
    CHECK(R[RKH_REG_CABACTBL_BASE] == R[RKH_REG_PPS_BASE] - (uint32_t)offsetof(rkh_priv_tbl, ParamSet), "cabac base");
    CHECK(R[RKH_REG_RPS_BASE] == R[RKH_REG_CABACTBL_BASE] + (uint32_t)offsetof(rkh_priv_tbl, Rps), "rps base");
    CHECK(R[RKH_REG_ERRORINFO_BASE] == R[RKH_REG_CABACTBL_BASE] + (uint32_t)offsetof(rkh_priv_tbl, ErrInfo), "err base");
    CHECK((Dst & 0xFFF) == 0, "output buffer aligned");
    CHECK(R[RKH_REG_COLMV_CUR_BASE] == 0 && R[RKH_REG_SCANLIST_ADDR] == 0, "colmv/scanlist regs unused (as Linux)");

    /* the stream: start code first, total length = sum of the slice NAL sizes with start codes */
    for (I2 = 0; I2 < MAX_MOCK_BUFS; I2++)
        if (C->M->Bufs[I2].Used && C->M->Bufs[I2].Phys == R[RKH_REG_STRM_RLC_BASE])
            Stream = C->M->Bufs[I2].Virt;
    CHECK(Stream && Stream[0] == 0 && Stream[1] == 0 && Stream[2] == 1 && ((Stream[3] & 0x1F) == 1 || (Stream[3] & 0x1F) == 5),
          "stream begins with a slice NAL");
    C->StreamBytesSeen += R[RKH_REG_STREAM_LEN];

    /* DPB entries: valid refs have colmv_use (bit 3) and top/bottom used (bits 1,2), frame ref (bit 0 clear) and an
     * address that differs from the output; unused entries point at the output buffer with no flags. */
    for (I = 0; I < 16; I++)
    {
        uint32_t B = I < 15 ? R[RKH_REG_REF0_14_BASE + I] : R[RKH_REG_REF15_BASE];

        if (B & 8)
        {
            NRefs++;
            CHECK((B & 7) == 6, "ref %u flags %x", I, B & 15);
            CHECK((B & ~0xFu) != Dst, "ref %u must not be the output buffer", I);
        }
        else
            CHECK((B & ~0xFu) == Dst && (B & 15) == 0, "unused ref %u points at the output buffer", I);
    }
    if (NRefs)
        C->WithRefs++;

    /* packet at param_set[pps_id] for each PPS known: compare with the parsed values */
    for (I = 0; I < 256; I++)
    {
        const rkh_pps *P = &C->Pps[I];
        const uint32_t *Ps = T->ParamSet[I];

        if (!P->Valid || rkh_get_bw_field(Ps, 128, 8) != I || P->SpsId != S->SpsId)
            continue;
        CHECK(rkh_get_bw_field(Ps, 4, 8) == S->ProfileIdc, "packet profile");
        CHECK(rkh_get_bw_field(Ps, 13, 2) == S->ChromaFormatIdc, "packet chroma_format_idc");
        CHECK(rkh_get_bw_field(Ps, 22, 4) == S->Log2MaxFrameNumMinus4, "packet log2_max_frame_num");
        CHECK(rkh_get_bw_field(Ps, 26, 5) == S->MaxNumRefFrames, "packet max_num_ref_frames");
        CHECK(rkh_get_bw_field(Ps, 31, 2) == S->PicOrderCntType, "packet poc type");
        CHECK(rkh_get_bw_field(Ps, 33, 4) == S->Log2MaxPicOrderCntLsbMinus4, "packet log2_max_poc_lsb");
        CHECK(rkh_get_bw_field(Ps, 38, 9) == Mbw && rkh_get_bw_field(Ps, 47, 9) == Mbh, "packet size in mbs");
        CHECK(rkh_get_bw_field(Ps, 56, 1) == 1 && rkh_get_bw_field(Ps, 57, 1) == 0, "packet frame_mbs_only/mbaff");
        CHECK(rkh_get_bw_field(Ps, 58, 1) == S->Direct8x8Inference, "packet direct_8x8_inference");
        CHECK(rkh_get_bw_field(Ps, 141, 1) == P->EntropyCodingMode, "packet cabac flag");
        CHECK(rkh_get_bw_field(Ps, 154, 2) == P->WeightedBipredIdc && rkh_get_bw_field(Ps, 153, 1) == P->WeightedPred,
              "packet weighted flags");
        CHECK((int)rkh_get_bw_field(Ps, 156, 7) == (P->PicInitQpMinus26 & 0x7F), "packet init qp");
        CHECK(rkh_get_bw_field(Ps, 177, 1) == P->Transform8x8Mode, "packet transform 8x8");
        CHECK(rkh_get_bw_field(Ps, 183, 1) == (unsigned)(S->ScalingMatrixPresent || P->ScalingMatrixPresent),
              "packet scaling flag");
        CHECK(rkh_get_bw_field(Ps, 184, 32) == R[RKH_REG_CABACTBL_BASE] + (uint32_t)offsetof(rkh_priv_tbl, ScalingList),
              "packet scaling address");
        CHECK(rkh_get_bw_field(Ps, 216, 16) == 0, "no long term refs in these streams");
    }

    /* reference lists: P by descending (wrapped) frame_num, B0/B1 by POC on both sides of the current picture. */
    if (NRefs)
    {
        unsigned J, Valid;

        for (J = 0; J < 3; J++)
        {
            int32_t Pocs[16];
            unsigned Mask = 0, Below = 0, Above = 0;

            for (I = 0; I < NRefs; I++)
            {
                unsigned Idx = Entry(T->Rps, J, I, &Valid);

                CHECK(Valid == 1 && Idx < 16, "list %u entry %u valid", J, I);
                if (Idx >= 16)
                    return;
                CHECK(!(Mask & (1u << Idx)), "list %u: index %u listed twice", J, Idx);
                Mask |= 1u << Idx;
                Pocs[I] = RegPoc(R, Idx, 0) < RegPoc(R, Idx, 1) ? RegPoc(R, Idx, 0) : RegPoc(R, Idx, 1);
                if (Pocs[I] < CurPoc)
                    Below++;
                else
                    Above++;
                if (J == 0 && I > 0)
                {
                    int16_t Fn = (int16_t)rkh_get_bw_field(T->Rps, Idx * 16, 16);
                    int16_t Prev = (int16_t)rkh_get_bw_field(T->Rps, Entry(T->Rps, 0, I - 1, &Valid) * 16, 16);

                    CHECK(Fn < Prev, "P list not in descending frame_num order (%d after %d)", Fn, Prev);
                }
            }
            if (J == 0 || !Below || !Above)
                continue;       /* identical B0/B1 lists get swapped by the Linux helper; skip one-sided cases */
            /* B0: below descending, then above ascending. B1: above ascending, then below descending. */
            for (I = 1; I < NRefs; I++)
            {
                int InFirst = J == 1 ? Pocs[I] < CurPoc : Pocs[I] > CurPoc;
                int PrevFirst = J == 1 ? Pocs[I - 1] < CurPoc : Pocs[I - 1] > CurPoc;

                if (InFirst && PrevFirst)
                    CHECK(J == 1 ? Pocs[I] < Pocs[I - 1] : Pocs[I] > Pocs[I - 1], "B%u order", J - 1);
                else if (!InFirst && !PrevFirst)
                    CHECK(J == 1 ? Pocs[I] > Pocs[I - 1] : Pocs[I] < Pocs[I - 1], "B%u order (second half)", J - 1);
                else
                    CHECK(PrevFirst && !InFirst, "B%u halves in order", J - 1);
            }
        }
    }
    (void)Cur;
}

static int
LoadExpect(const char *Dir, const char *Name, EXPECT *E)
{
    char Path[512], Line[1024];
    FILE *F;

    snprintf(Path, sizeof(Path), "%s/expected.txt", Dir);
    F = fopen(Path, "r");
    if (!F)
        return 0;
    while (fgets(Line, sizeof(Line), F))
    {
        char *P;

        if (strncmp(Line, Name, strlen(Name)) != 0 || Line[strlen(Name)] != ' ')
            continue;
        memset(E, 0, sizeof(*E));
        snprintf(E->Name, sizeof(E->Name), "%s", Name);
        if ((P = strstr(Line, "width=")))
            E->Width = (unsigned)atoi(P + 6);
        if ((P = strstr(Line, "height=")))
            E->Height = (unsigned)atoi(P + 7);
        if ((P = strstr(Line, "level=")))
            E->Level = (unsigned)atoi(P + 6);
        if ((P = strstr(Line, "types=")))
        {
            char *Nl;

            snprintf(E->Types, sizeof(E->Types), "%s", P + 6);
            Nl = strpbrk(E->Types, "\r\n");
            if (Nl)
                *Nl = 0;
        }
        fclose(F);
        return 1;
    }
    fclose(F);
    return 0;
}

static void
TestStream(const char *Dir, const char *Name)
{
    char Path[512];
    EXPECT E;
    MOCK *M = calloc(1, sizeof(*M));
    STREAMCTX *C = calloc(1, sizeof(*C));
    rkvdec_os Os;
    size_t Pos = 0, Size;
    rkh_nal Nal;
    uint8_t *Data;
    uint64_t SliceBytes = 0;
    unsigned I;
    int R;

    snprintf(Path, sizeof(Path), "%s/%s.h264", Dir, Name);
    Data = LoadFile(Path, &Size);
    CHECK(Data != NULL, "load %s", Path);
    CHECK(LoadExpect(Dir, Name, &E), "expectation for %s", Name);
    if (!Data)
        return;
    printf("stream %-12s (%zu bytes, expect %ux%u level %u types %.40s%s)\n", Name, Size, E.Width, E.Height, E.Level,
           E.Types, strlen(E.Types) > 40 ? "..." : "");

    /* NAL walk: parse every SPS/PPS and slice header independently of the decoder. */
    memset(C, 0, sizeof(*C));
    C->E = &E;
    C->M = M;
    {
        static rkh_sps Sps[RKH_MAX_SPS];
        static rkh_pps Pps[RKH_MAX_PPS];
        unsigned Slices = 0, NonIdrFirst = 0;

        memset(Sps, 0, sizeof(Sps));
        memset(Pps, 0, sizeof(Pps));
        while (rkh_nal_next(Data, Size, &Pos, &Nal))
        {
            if (Nal.Type == 7)
            {
                rkh_sps S;

                CHECK(rkh_parse_sps(Nal.Data, Nal.Size, &S) == RKH_OK, "SPS parse");
                Sps[S.SpsId] = S;
                if (!C->HaveSps)
                    C->Sps = S;
                C->HaveSps = 1;
            }
            else if (Nal.Type == 8)
            {
                rkh_pps P;

                CHECK(rkh_parse_pps(Nal.Data, Nal.Size, Sps, &P) == RKH_OK, "PPS parse");
                Pps[P.PpsId] = P;
                C->Pps[P.PpsId] = P;
            }
            else if (Nal.Type == 1 || Nal.Type == 5)
            {
                rkh_slice_header H;

                CHECK(rkh_parse_slice_header(Nal.Data, Nal.Size, Sps, Pps, &H) == RKH_OK, "slice header parse");
                SliceBytes += Nal.Size + 3;
                if (Slices == 0)
                    CHECK(H.Idr && H.FirstMbInSlice == 0 && H.SliceType == RKH_SLICE_I, "first slice is an IDR I slice");
                if (!H.Idr && H.FirstMbInSlice == 0)
                    NonIdrFirst++;
                if (H.FirstMbInSlice == 0)
                    CHECK(H.PicOrderCntLsb < (1u << (Sps[Pps[H.PpsId].SpsId].Log2MaxPicOrderCntLsbMinus4 + 4)), "poc lsb range");
                Slices++;
            }
        }
        CHECK(Slices > 0, "slices found");
        (void)NonIdrFirst;
    }

    /* SPS vs ffprobe */
    {
        unsigned X, Y, W, H;

        CHECK(C->Sps.ProfileIdc == 100 && C->Sps.FrameMbsOnly == 1, "profile High, progressive");
        CHECK(C->Sps.LevelIdc == E.Level, "level_idc %u vs %u", C->Sps.LevelIdc, E.Level);
        rkh_sps_crop_rect(&C->Sps, &X, &Y, &W, &H);
        CHECK(W == E.Width && H == E.Height, "cropped size %ux%u vs ffprobe %ux%u", W, H, E.Width, E.Height);
        CHECK(rkh_sps_width_mbs(&C->Sps) == (E.Width + 15) / 16 && rkh_sps_height_mbs(&C->Sps) == (E.Height + 15) / 16,
              "mb size");
        CHECK(C->Sps.BitDepthLumaMinus8 == 0 && C->Sps.ChromaFormatIdc <= 1, "8-bit 4:2:0 / 4:0:0");
        if (!strcmp(Name, "g_s_cqm"))
        {
            uint8_t L4[6][16], L8[6][64];

            /* x264 cqm=jvt signals pic_scaling_matrix_present_flag with all lists falling back to the defaults. */
            CHECK(C->Pps[0].ScalingMatrixPresent == 1 || C->Sps.ScalingMatrixPresent == 1, "cqm stream carries scaling");
            CHECK(rkh_resolve_scaling(&C->Sps, &C->Pps[0], L4, L8) == 1, "scaling in effect");
            CHECK(L4[0][0] == 6 && L4[0][15] == 42 && L4[3][0] == 10, "JVT intra/inter 4x4 defaults");
            CHECK(L8[0][0] == 6 && L8[1][0] == 9, "JVT 8x8 defaults");
        }
    }

    /* Full pipeline through the mock OS */
    Os.Ctx = M;
    Os.Alloc = MockAlloc;
    Os.Free = MockFree;
    Os.Sync = MockSync;
    Os.Decode = MockDecode;
    M->NextPhys = 0x20000000;
    C->Dec = rkh_dec_create(&Os, 1);
    rkh_dec_set_reg_hook(C->Dec, RegHook, C);
    R = rkh_dec_decode(C->Dec, Data, Size, OutCb, C);
    if (R == 0)
        R = rkh_dec_flush(C->Dec, OutCb, C);
    CHECK(R == RKH_OK, "decode pipeline: %s", R ? rkh_dec_error(C->Dec) : "");
    C->OutTypes[C->Out < 255 ? C->Out : 255] = 0;
    CHECK(C->Out == strlen(E.Types), "output frames %u vs ffprobe %zu", C->Out, strlen(E.Types));
    CHECK(strcmp(C->OutTypes, E.Types) == 0, "display order of picture types\n  got  %s\n  want %s", C->OutTypes, E.Types);
    CHECK(M->Decodes == C->Out && C->Pictures == C->Out, "one hardware decode per picture (%u/%u)", M->Decodes, C->Out);
    CHECK(M->Violations == 0, "kernel address validation rejected %u register images", M->Violations);
    CHECK(C->StreamBytesSeen == SliceBytes, "stream bytes submitted %llu vs slice bytes %llu",
          (unsigned long long)C->StreamBytesSeen, (unsigned long long)SliceBytes);
    if (E.Types[0] && strchr(E.Types, 'P'))
        CHECK(C->WithRefs > 0, "P pictures have references");
    rkh_dec_destroy(C->Dec);
    for (I = 0; I < MAX_MOCK_BUFS; I++)
        CHECK(!M->Bufs[I].Used, "buffer %u leaked", I);
    free(Data);
    free(M);
    free(C);
}

typedef struct BITW
{
    uint8_t D[64];
    unsigned Pos;
} BITW;

static void
Wbit(BITW *W, unsigned V)
{
    if (V)
        W->D[W->Pos >> 3] |= (uint8_t)(0x80 >> (W->Pos & 7));
    W->Pos++;
}

static void
Wu(BITW *W, unsigned N, unsigned V)
{
    while (N--)
        Wbit(W, (V >> N) & 1);
}

static void
Wue(BITW *W, unsigned V)
{
    unsigned L = 0;

    while (((V + 1) >> (L + 1)) != 0)
        L++;
    Wu(W, L, 0);
    Wu(W, L + 1, V + 1);
}

static size_t
Wend(BITW *W)
{
    Wbit(W, 1);
    return (W->Pos + 7) / 8;
}

static int
NullAlloc(void *C, size_t S, int Cached, rkvdec_buf *B)
{
    (void)C;
    (void)Cached;
    B->Virt = calloc(1, S + 4096);
    B->Size = S;
    B->Phys = 0x1000;
    B->Id = 1;
    return 0;
}

static void
NullFree(void *C, rkvdec_buf *B)
{
    (void)C;
    free(B->Virt);
    B->Virt = NULL;
}

static int
NullSync(void *C, const rkvdec_buf *B, size_t O, size_t L, int D)
{
    (void)C; (void)B; (void)O; (void)L; (void)D;
    return 0;
}

static int
NullDecode(void *C, const uint32_t *R, unsigned N, unsigned T, rkvdec_decode_result *Res)
{
    (void)C; (void)R; (void)N; (void)T; (void)Res;
    g_Failures++;
    printf("FAIL: hardware decode must not be reached for unsupported streams\n");
    return -1;
}

/* Builds a one-picture stream from an SPS written with the given sps flags and expects a clean rejection. */
static void
RejectCase(const char *What, unsigned FrameMbsOnly, unsigned BitDepthMinus8, unsigned Chroma, int ExpectCode)
{
    BITW Sps, Pps, Sl;
    uint8_t Stream[256];
    size_t Pos = 0, N;
    rkvdec_os Os;
    rkh_dec *D;
    int R;

    memset(&Sps, 0, sizeof(Sps));
    memset(&Pps, 0, sizeof(Pps));
    memset(&Sl, 0, sizeof(Sl));
    Wu(&Sps, 8, BitDepthMinus8 || Chroma != 1 ? 110 : 66);      /* profile_idc */
    Wu(&Sps, 8, 0);
    Wu(&Sps, 8, 30);
    Wue(&Sps, 0);
    if (BitDepthMinus8 || Chroma != 1)
    {
        Wue(&Sps, Chroma);
        if (Chroma == 3)
            Wu(&Sps, 1, 0);
        Wue(&Sps, BitDepthMinus8);
        Wue(&Sps, BitDepthMinus8);
        Wu(&Sps, 1, 0);
        Wu(&Sps, 1, 0);
    }
    Wue(&Sps, 0);       /* log2_max_frame_num_minus4 */
    Wue(&Sps, 2);       /* poc type */
    Wue(&Sps, 1);       /* max refs */
    Wu(&Sps, 1, 0);
    Wue(&Sps, 19);
    Wue(&Sps, 14);
    Wu(&Sps, 1, FrameMbsOnly);
    if (!FrameMbsOnly)
        Wu(&Sps, 1, 0);
    Wu(&Sps, 1, 1);     /* direct_8x8_inference */
    Wu(&Sps, 1, 0);     /* cropping */
    Wu(&Sps, 1, 0);     /* vui */
    Wue(&Pps, 0); Wue(&Pps, 0); Wu(&Pps, 1, 0); Wu(&Pps, 1, 0); Wue(&Pps, 0); Wue(&Pps, 0); Wue(&Pps, 0);
    Wu(&Pps, 1, 0); Wu(&Pps, 2, 0); Wue(&Pps, 0); Wue(&Pps, 0); Wue(&Pps, 0); Wu(&Pps, 1, 0); Wu(&Pps, 1, 0);
    Wu(&Pps, 1, 0);
    Wue(&Sl, 0); Wue(&Sl, 7); Wue(&Sl, 0); Wu(&Sl, 4, 0);
    if (!FrameMbsOnly)
        Wu(&Sl, 1, 0);
    Wue(&Sl, 0);        /* idr_pic_id */
    Wu(&Sl, 1, 0); Wu(&Sl, 1, 0);
    Wue(&Sl, 0);        /* slice_qp_delta (se 0) */

    N = 0;
    Stream[N++] = 0; Stream[N++] = 0; Stream[N++] = 1; Stream[N++] = 0x67;
    { size_t L = Wend(&Sps); memcpy(Stream + N, Sps.D, L); N += L; }
    Stream[N++] = 0; Stream[N++] = 0; Stream[N++] = 1; Stream[N++] = 0x68;
    { size_t L = Wend(&Pps); memcpy(Stream + N, Pps.D, L); N += L; }
    Stream[N++] = 0; Stream[N++] = 0; Stream[N++] = 1; Stream[N++] = 0x65;
    { size_t L = Wend(&Sl); memcpy(Stream + N, Sl.D, L); N += L; }
    (void)Pos;

    Os.Ctx = NULL; Os.Alloc = NullAlloc; Os.Free = NullFree; Os.Sync = NullSync; Os.Decode = NullDecode;
    D = rkh_dec_create(&Os, 0);
    R = rkh_dec_decode(D, Stream, N, NULL, NULL);
    if (R == 0)
        R = rkh_dec_flush(D, NULL, NULL);
    CHECK(R == ExpectCode, "%s: result %d (%s), expected %d", What, R, rkh_dec_error(D), ExpectCode);
    printf("  %-28s -> %d \"%s\"\n", What, R, rkh_dec_error(D));
    rkh_dec_destroy(D);
}

static void
TestUnsupported(void)
{
    RejectCase("interlaced (frame_mbs_only=0)", 0, 0, 1, RKH_ERR_UNSUPPORTED);
    RejectCase("10-bit 4:2:0", 1, 2, 1, RKH_ERR_UNSUPPORTED);
    RejectCase("4:2:2 8-bit", 1, 0, 2, RKH_ERR_UNSUPPORTED);
}

int
main(int Argc, char **Argv)
{
    const char *Dir = Argc > 1 ? Argv[1] : "streams";
    static const char *Names[] = { "a_s_intra", "b_s_p1", "c_s_p4", "d_s_b2", "e_s_hi", "f_s_cavlc", "g_s_cqm",
                                   "i_c_crop", "a_h_intra", "b_h_p1", "c_h_p4", "d_h_b2", "e_h_hi" };
    unsigned I;

    TestBits();
    TestBitWriter();
    TestScalingDefaults();
    TestUnsupported();
    for (I = 0; I < sizeof(Names) / sizeof(Names[0]); I++)
        TestStream(Dir, Names[I]);
    printf("%d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
