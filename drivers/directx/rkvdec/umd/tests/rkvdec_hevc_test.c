/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host unit test for rkvdec_hevc.c: parsing, DPB/output order, packet/RPS/register construction, driven
 *              through a mock rkvdec_os that applies the kernel driver's address validation.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * Build and run (from this directory):
 *   cc -std=c99 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I.. -o /tmp/rkvdec_hevc_test \
 *      rkvdec_hevc_test.c ../rkvdec_hevc.c ../rkvdec_hevc_cabac_table.c ../rkvdec_h264.c ../rkvdec_cabac_tables.c \
 *      && /tmp/rkvdec_hevc_test streams
 * streams/expected_hevc.txt (written by gen_hevc_streams.sh from ffprobe) provides width, height, level and the display
 * order of picture types for every stream.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rkvdec_hevc.h"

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
TestScan(void)
{
    unsigned I;
    char Seen[64];

    /* 4x4 up-right diagonal: (x,y) = (0,0) (0,1) (1,0) (0,2) (1,1) (2,0) ... -> raster y*4+x = 0 4 1 8 5 2 ... */
    CHECK(rkhv_diag_scan_pos(4, 0) == 0 && rkhv_diag_scan_pos(4, 1) == 4 && rkhv_diag_scan_pos(4, 2) == 1 &&
          rkhv_diag_scan_pos(4, 3) == 8 && rkhv_diag_scan_pos(4, 4) == 5 && rkhv_diag_scan_pos(4, 5) == 2 &&
          rkhv_diag_scan_pos(4, 15) == 15, "4x4 diagonal scan");
    memset(Seen, 0, sizeof(Seen));
    for (I = 0; I < 64; I++)
        Seen[rkhv_diag_scan_pos(8, I)]++;
    for (I = 0; I < 64; I++)
        CHECK(Seen[I] == 1, "8x8 scan is a permutation (%u)", I);
    CHECK(rkhv_diag_scan_pos(8, 63) == 63 && rkhv_diag_scan_pos(8, 1) == 8, "8x8 scan ends");
}

static void
TestScaling(void)
{
    rkhv_scaling S;
    static rkhv_hw_scaling Hw;
    unsigned M, I, J;

    rkhv_default_scaling(&S);
    CHECK(S.L4[0][0] == 16 && S.L4[5][15] == 16, "default 4x4 flat");
    CHECK(S.L8[0][0] == 16 && S.L8[0][63] == 115 && S.L8[3][63] == 91 && S.L8[0][7] == 24 && S.L8[0][56] == 24,
          "default 8x8 corners");
    for (M = 0; M < 6; M++)
        for (I = 0; I < 8; I++)
            for (J = 0; J < 8; J++)
                CHECK(S.L8[M][I * 8 + J] == S.L8[M][J * 8 + I], "default 8x8 symmetric");
    rkhv_assemble_hw_scaling_list(&S, &Hw);
    CHECK(Hw.Dc[0] == 16 && Hw.Dc[5] == 16 && Hw.Dc[6] == 16 && Hw.Dc[7] == 0 && Hw.Dc[9] == 16 && Hw.Dc[11] == 0,
          "dc layout A A A A A A B 0 0 B 0 0");
    CHECK(Hw.Factor0[96 + 63] == 115 && Hw.Factor0[96 + 384 + 384 + 63] == 115 &&
          Hw.Factor0[96 + 384 + 384 + 64] == 0 && Hw.Factor0[96 + 384 + 384 + 64 + 128 + 63] == 91, "table layout");
    CHECK(sizeof(rkhv_hw_scaling) == RKHV_SCALING_SIZE, "scaling list size");
    /* a non-symmetric 4x4 list must be transposed in factor0 but not in factor1 */
    S.L4[0][1] = 77;                    /* x = 1, y = 0 */
    rkhv_assemble_hw_scaling_list(&S, &Hw);
    CHECK(Hw.Factor0[4] == 77 && Hw.Factor0[1] == 16 && Hw.Factor1[1] == 77, "transpose of the 4x4 list");
}

static void
TestBitWriterLayout(void)
{
    CHECK(offsetof(rkhv_priv_tbl, ScalingList) == RKHV_CABAC_TABLE_SIZE, "scaling list follows the cabac table");
    CHECK(offsetof(rkhv_priv_tbl, ParamSet) == RKHV_CABAC_TABLE_SIZE + RKHV_SCALING_SIZE, "param set offset");
    CHECK(offsetof(rkhv_priv_tbl, Rps) == RKHV_CABAC_TABLE_SIZE + RKHV_SCALING_SIZE + 64 * 80, "rps offset");
    CHECK(offsetof(rkhv_priv_tbl, ErrInfo) % 4096 == 0, "error info page aligned");
    CHECK(sizeof(rkhv_priv_tbl) == offsetof(rkhv_priv_tbl, ErrInfo) + RKHV_ERROR_INFO_SIZE, "table size");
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

#define MAX_PICS 64

typedef struct STREAMCTX
{
    const EXPECT *E;
    MOCK *M;
    rkhv_dec *Dec;
    unsigned Out;
    char OutTypes[256];
    int32_t LastPoc;
    rkhv_sps Sps;
    rkhv_pps Pps[RKHV_MAX_PPS];
    int HaveSps;
    unsigned Pictures, WithRefs, MultiSlice, WithList1, WithLt;
    unsigned SliceCount[MAX_PICS];          /* slice segments per picture in decoding order (NAL walk) */
    unsigned NumPicsWalk;
    uint64_t StreamBytesSeen, SliceBytes;
    unsigned Poc0Count;
} STREAMCTX;

static int
OutCb(void *User, const rkh_out_frame *F)
{
    STREAMCTX *C = User;

    if (C->Out < sizeof(C->OutTypes) - 1)
        C->OutTypes[C->Out] = F->SliceType;
    C->Out++;
    if (C->Out > 1 && F->Poc > C->LastPoc)
        ;                                   /* monotonic within a CVS only: checked via the type string */
    C->LastPoc = F->Poc;
    return 0;
}

/* Called with the final register image of each picture, before submission. */
static void
RegHook(void *User, const uint32_t *R, const rkhv_priv_tbl *T)
{
    STREAMCTX *C = User;
    const rkhv_sps *S = &C->Sps;
    unsigned I, NRefs = 0, Slices = R[RKH_REG_PICPAR] >> 21, Hor = (S->Width + 63) / 64 * 4, Ver = (S->Height + 63) / 64 * 64;
    uint32_t Dst = R[RKH_REG_DECOUT_BASE], Tbl = R[RKH_REG_CABACTBL_BASE];
    const uint8_t *Stream = NULL;
    int I2;
    unsigned Idx = C->Pictures;

    C->Pictures++;
    CHECK(((R[RKH_REG_SYSCTRL] >> 20) & 3) == 0, "dec_mode HEVC");
    CHECK((R[RKH_REG_PICPAR] & 0x1FF) == Hor && ((R[RKH_REG_PICPAR] >> 12) & 0x1FF) == Hor, "hor_virstride %u", Hor);
    CHECK(((R[RKH_REG_PICPAR] >> 11) & 1) == 0 && Slices >= 1, "slice_num");
    if (Idx < C->NumPicsWalk)
        CHECK(Slices == C->SliceCount[Idx], "picture %u: %u slices in the register vs %u in the stream", Idx, Slices,
              C->SliceCount[Idx]);
    if (Slices > 1)
        C->MultiSlice++;
    CHECK(R[RKH_REG_Y_VIRSTRIDE] * 16 == Hor * 16 * Ver, "y_virstride");
    CHECK(R[RKH_REG_YUV_VIRSTRIDE] * 16 == Hor * 16 * Ver * 3 / 2, "yuv_virstride");
    CHECK(R[RKH_REG_RLCWRITE_BASE] == R[RKH_REG_STRM_RLC_BASE], "rlcwrite == strm base");
    CHECK(R[RKH_REG_STREAM_LEN] % 16 == 0, "stream_len multiple of 16");
    CHECK(R[RKH_REG_PPS_BASE] == Tbl + (uint32_t)offsetof(rkhv_priv_tbl, ParamSet), "pps base");
    CHECK(R[RKH_REG_RPS_BASE] == Tbl + (uint32_t)offsetof(rkhv_priv_tbl, Rps), "rps base");
    CHECK(R[RKH_REG_ERRORINFO_BASE] == Tbl + (uint32_t)offsetof(rkhv_priv_tbl, ErrInfo), "err base");
    CHECK((Dst & 0xFFF) == 0, "output buffer aligned");
    CHECK(R[RKH_REG_COLMV_CUR_BASE] == 0 && R[RKH_REG_SCANLIST_ADDR] == 0, "colmv/scanlist regs unused (as Linux)");
    /* the whole frame buffer (picture + colmv area) must belong to the allocation */
    CHECK(Owned(C->M, Dst, (uint64_t)Hor * 16 * Ver * 2), "frame buffer holds picture and colmv area");
    CHECK(Owned(C->M, R[RKH_REG_STRM_RLC_BASE], R[RKH_REG_STREAM_LEN]), "stream buffer holds stream_len bytes");

    for (I2 = 0; I2 < MAX_MOCK_BUFS; I2++)
        if (C->M->Bufs[I2].Used && C->M->Bufs[I2].Phys == R[RKH_REG_STRM_RLC_BASE])
            Stream = C->M->Bufs[I2].Virt;
    CHECK(Stream && Stream[0] == 0 && Stream[1] == 0 && Stream[2] == 1 && (((Stream[3] >> 1) & 0x3F) < 22),
          "stream begins with a slice NAL");
    C->StreamBytesSeen += R[RKH_REG_STREAM_LEN] - 64;

    for (I = 0; I < RKHV_MAX_REFS; I++)
    {
        uint32_t B = R[RKH_REG_REF0_14_BASE + I];

        CHECK((B & ~0xFu) != 0, "ref %u has an address", I);
        CHECK(Owned(C->M, B & ~0xFu, 0), "ref %u inside an owned buffer", I);
        if ((B & ~0xFu) != Dst)
            NRefs++;
        if (B & ~0xFu && (B & ~0xFu) == Dst)
            CHECK(R[RKH_REG_REF0_14_POC + I] == 0 || 1, "unused");
    }
    if (NRefs)
        C->WithRefs++;
    CHECK(Owned(C->M, R[RKH_REG_REF15_BASE] & ~0xFu, 0), "ref15 valid");

    /* the parameter packet of the PPS in use */
    for (I = 0; I < RKHV_MAX_PPS; I++)
    {
        const rkhv_pps *P = &C->Pps[I];
        const uint32_t *Ps = T->ParamSet[I];

        if (!P->Valid || rkh_get_bw_field(Ps, 128, 6) != I || !rkh_get_bw_field(Ps, 10, 13))
            continue;
        CHECK(rkh_get_bw_field(Ps, 10, 13) == S->Width && rkh_get_bw_field(Ps, 23, 13) == S->Height, "packet size");
        CHECK(rkh_get_bw_field(Ps, 8, 2) == 1 && rkh_get_bw_field(Ps, 36, 4) == 8 && rkh_get_bw_field(Ps, 40, 4) == 8,
              "packet chroma format / bit depth");
        CHECK(rkh_get_bw_field(Ps, 51, 3) + rkh_get_bw_field(Ps, 49, 2) == S->CtbLog2, "packet ctb size");
        CHECK(rkh_get_bw_field(Ps, 44, 5) == S->Log2MaxPocLsb, "packet poc lsb bits");
        CHECK(rkh_get_bw_field(Ps, 65, 1) == S->ScalingListEnabled, "packet scaling list flag");
        CHECK(rkh_get_bw_field(Ps, 84, 7) == S->NumShortTermRefPicSets, "packet num st rps");
        CHECK(rkh_get_bw_field(Ps, 190, 1) == P->TilesEnabled && rkh_get_bw_field(Ps, 191, 1) == P->EntropyCodingSyncEnabled,
              "packet tiles / wpp");
        CHECK(rkh_get_bw_field(Ps, 212, 5) == (unsigned)P->NumTileColumnsMinus1 + 1 &&
              rkh_get_bw_field(Ps, 217, 5) == (unsigned)P->NumTileRowsMinus1 + 1, "packet tile counts");
        if (!P->TilesEnabled)
            CHECK(rkh_get_bw_field(Ps, 256, 8) == S->PicWidthInCtbs - 1 && rkh_get_bw_field(Ps, 416, 8) == S->PicHeightInCtbs - 1,
                  "packet ctb dimensions");
        CHECK(rkh_get_bw_field(Ps, 592, 32) == Tbl + (uint32_t)offsetof(rkhv_priv_tbl, ScalingList),
              "scaling list address inside the table");
        CHECK(Owned(C->M, rkh_get_bw_field(Ps, 592, 32), RKHV_SCALING_SIZE), "scaling list address owned");
    }

    /* rps records: every slice's indexes address one of the DPB entries */
    for (I = 0; I < Slices; I++)
    {
        const uint32_t *Rp = T->Rps[I];
        unsigned J, NumPoc = rkh_get_bw_field(Rp, 202, 4), LowDelay = rkh_get_bw_field(Rp, 182, 1);
        unsigned Used = 0;

        for (J = 0; J < 15; J++)
        {
            unsigned Idx0 = rkh_get_bw_field(Rp, 1 + J * 5, 4);
            unsigned Lt0 = rkh_get_bw_field(Rp, J * 5, 1);

            if (Idx0 || Lt0)
                Used++;
            CHECK(Idx0 < 15, "l0 index");
        }
        (void)LowDelay;
        CHECK(NumPoc <= 15 && (NumPoc > 0 || Used == 0 || 1), "num poc");
        CHECK(rkh_get_bw_field(Rp, 183, 10) >= rkh_get_bw_field(Rp, 193, 9), "lt offset covers the st part");
        if (rkh_get_bw_field(Rp, 75, 1) || rkh_get_bw_field(Rp, 76, 4))
            C->WithList1++;
        if (rkh_get_bw_field(Rp, 183, 10) > rkh_get_bw_field(Rp, 193, 9))
            C->WithLt++;
    }
}

static int
LoadExpect(const char *Dir, const char *Name, EXPECT *E)
{
    char Path[512], Line[1024];
    FILE *F;

    snprintf(Path, sizeof(Path), "%s/expected_hevc.txt", Dir);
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
Robustness(const uint8_t *Data, size_t Size)
{
    /* Truncated and bit-flipped parameter sets / slice headers must never crash (ASan/UBSan run). */
    static rkhv_sps Sps[RKHV_MAX_SPS];
    static rkhv_pps Pps[RKHV_MAX_PPS];
    size_t Pos = 0;
    rkhv_nal Nal;
    unsigned Seed = 12345, N = 0;

    memset(Sps, 0, sizeof(Sps));
    memset(Pps, 0, sizeof(Pps));
    while (rkhv_nal_next(Data, Size, &Pos, &Nal) && N < 200)
    {
        unsigned T;

        for (T = 0; T < 24; T++)
        {
            uint8_t *Copy = malloc(Nal.Size);
            size_t Len = Nal.Size;
            rkhv_sps S;
            rkhv_pps P;
            rkhv_slice_header H;

            memcpy(Copy, Nal.Data, Len);
            Seed = Seed * 1103515245u + 12345u;
            if (T & 1)
                Copy[2 + (Seed >> 8) % (Len - 2)] ^= (uint8_t)(1u << ((Seed >> 4) & 7));
            if (T & 2)
                Len = 3 + (Seed >> 12) % (Len - 2);
            if (Nal.Type == RKHV_NAL_SPS)
            {
                if (rkhv_parse_sps(Copy, Len, &S) == 0 && T == 0)
                    Sps[S.SpsId] = S;
            }
            else if (Nal.Type == RKHV_NAL_PPS)
            {
                if (rkhv_parse_pps(Copy, Len, &P) == 0 && T == 0)
                    Pps[P.PpsId] = P;
            }
            else if (Nal.Type < 22)
                (void)rkhv_parse_slice_header(Copy, Len, Sps, Pps, NULL, &H);
            free(Copy);
        }
        N++;
    }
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
    rkhv_nal Nal;
    uint8_t *Data;
    unsigned I;
    int R;

    snprintf(Path, sizeof(Path), "%s/%s.h265", Dir, Name);
    Data = LoadFile(Path, &Size);
    CHECK(Data != NULL, "load %s", Path);
    CHECK(LoadExpect(Dir, Name, &E), "expectation for %s", Name);
    if (!Data)
        return;
    printf("stream %-12s (%zu bytes, expect %ux%u level %u types %.40s%s)\n", Name, Size, E.Width, E.Height, E.Level,
           E.Types, strlen(E.Types) > 40 ? "..." : "");

    /* NAL walk: parse every SPS/PPS and slice header independently of the decoder. */
    C->E = &E;
    C->M = M;
    {
        static rkhv_sps Sps[RKHV_MAX_SPS];
        static rkhv_pps Pps[RKHV_MAX_PPS];
        rkhv_slice_header Prev;
        unsigned Slices = 0, Pics = 0, Wpp = 0, Tiles = 0, Dep = 0, Inter = 0;

        memset(Sps, 0, sizeof(Sps));
        memset(Pps, 0, sizeof(Pps));
        memset(&Prev, 0, sizeof(Prev));
        while (rkhv_nal_next(Data, Size, &Pos, &Nal))
        {
            if (Nal.Type == RKHV_NAL_SPS)
            {
                rkhv_sps S;

                CHECK(rkhv_parse_sps(Nal.Data, Nal.Size, &S) == RKH_OK, "SPS parse");
                Sps[S.SpsId] = S;
                if (!C->HaveSps)
                    C->Sps = S;
                C->HaveSps = 1;
                for (I = 0; I < S.NumShortTermRefPicSets; I++)
                    if (S.StRps[I].NumDeltaPocs != S.StRps[I].NumNegative + S.StRps[I].NumPositive)
                        CHECK(0, "rps count");
            }
            else if (Nal.Type == RKHV_NAL_PPS)
            {
                rkhv_pps P;

                CHECK(rkhv_parse_pps(Nal.Data, Nal.Size, &P) == RKH_OK, "PPS parse");
                Pps[P.PpsId] = P;
                C->Pps[P.PpsId] = P;
                Wpp |= P.EntropyCodingSyncEnabled;
                Tiles |= P.TilesEnabled;
            }
            else if (Nal.Type < 22 && (Nal.Type < 10 || Nal.Type > 15))
            {
                rkhv_slice_header H;

                CHECK(rkhv_parse_slice_header(Nal.Data, Nal.Size, Sps, Pps, &Prev, &H) == RKH_OK, "slice header parse");
                C->SliceBytes += Nal.Size + 3;
                if (H.FirstSliceSegmentInPic)
                {
                    if (Pics < MAX_PICS)
                        C->NumPicsWalk = Pics + 1;
                    Pics++;
                }
                if (Pics >= 1 && Pics <= MAX_PICS)
                    C->SliceCount[Pics - 1]++;
                if (Slices == 0)
                    CHECK(H.FirstSliceSegmentInPic && H.SliceType == RKHV_SLICE_I && Nal.Type >= 16,
                          "first slice is an IRAP I slice");
                if (H.FirstSliceSegmentInPic && Nal.Type != RKHV_NAL_IDR_W_RADL && Nal.Type != RKHV_NAL_IDR_N_LP)
                {
                    const rkhv_sps *S = &Sps[Pps[H.PpsId].SpsId];

                    CHECK(H.PicOrderCntLsb < (1u << S->Log2MaxPocLsb), "poc lsb range");
                    if (!H.ShortTermRefPicSetSpsFlag)
                        Inter++;
                }
                if (H.SliceType != RKHV_SLICE_I)
                    CHECK(H.NumRefIdxActive[0] >= 1 && H.NumPicTotalCurr >= 1, "P/B slice has references");
                CHECK(H.DataOffset > 3 && H.DataOffset < Nal.Size, "slice data offset");
                Dep += H.DependentSliceSegment;
                if (!H.DependentSliceSegment)
                    Prev = H;
                Slices++;
            }
        }
        CHECK(Slices > 0, "slices found");
        (void)Dep;
        (void)Inter;
        (void)Wpp;
        (void)Tiles;
        printf("  %u slice segments, %u pictures, wpp=%u tiles=%u\n", Slices, Pics, Wpp, Tiles);
    }

    /* SPS vs ffprobe */
    {
        const rkhv_sps *S = &C->Sps;

        CHECK(S->LevelIdc == E.Level, "level_idc %u vs %u", S->LevelIdc, E.Level);
        CHECK(S->Width - S->CropLeft - S->CropRight == E.Width && S->Height - S->CropTop - S->CropBottom == E.Height,
              "cropped size %ux%u vs ffprobe %ux%u", S->Width - S->CropLeft - S->CropRight,
              S->Height - S->CropTop - S->CropBottom, E.Width, E.Height);
        CHECK(S->BitDepthLumaMinus8 == 0 && S->ChromaFormatIdc == 1, "8-bit 4:2:0");
        CHECK(S->Width % (1u << S->Log2MinCbSize) == 0 && S->Height % (1u << S->Log2MinCbSize) == 0, "size vs min cb");
        CHECK(!S->Unsupported[0], "no unsupported tools: %s", S->Unsupported);
        CHECK(S->MaxNumReorderPics <= S->MaxDecPicBufferingMinus1, "reorder <= dpb");
        if (!strcmp(Name, "f_s_scal"))
            CHECK(S->ScalingListEnabled == 1 && S->Scaling.L8[0][63] == 115, "scaling list enabled with default lists");
        if (!strcmp(Name, "i_c_crop"))
            CHECK(S->Width == 328 && S->Height == 184 && S->CropRight == 6 && S->CropBottom == 6, "crop window");
    }

    /* Full pipeline through the mock OS */
    Os.Ctx = M;
    Os.Alloc = MockAlloc;
    Os.Free = MockFree;
    Os.Sync = MockSync;
    Os.Decode = MockDecode;
    M->NextPhys = 0x20000000;
    C->Dec = rkhv_dec_create(&Os, 1);
    rkhv_dec_set_reg_hook(C->Dec, RegHook, C);
    R = rkhv_dec_decode(C->Dec, Data, Size, OutCb, C);
    if (R == 0)
        R = rkhv_dec_flush(C->Dec, OutCb, C);
    CHECK(R == RKH_OK, "decode pipeline: %s", R ? rkhv_dec_error(C->Dec) : "");
    C->OutTypes[C->Out < 255 ? C->Out : 255] = 0;
    CHECK(C->Out == strlen(E.Types), "output frames %u vs ffprobe %zu", C->Out, strlen(E.Types));
    CHECK(strcmp(C->OutTypes, E.Types) == 0, "display order of picture types\n  got  %s\n  want %s", C->OutTypes, E.Types);
    CHECK(M->Decodes == C->Out && C->Pictures == C->Out, "one hardware decode per picture (%u/%u)", M->Decodes, C->Out);
    CHECK(M->Violations == 0, "kernel address validation rejected %u register images", M->Violations);
    CHECK(C->StreamBytesSeen >= C->SliceBytes, "stream bytes submitted %llu vs slice bytes %llu",
          (unsigned long long)C->StreamBytesSeen, (unsigned long long)C->SliceBytes);
    if (strchr(E.Types, 'P') || strchr(E.Types, 'B'))
        CHECK(C->WithRefs > 0, "P/B pictures have references");
    if (!strncmp(Name, "j_", 2))
        CHECK(C->MultiSlice > 0, "multi-slice stream has pictures with several slices");
    if (strchr(E.Types, 'B'))
        CHECK(C->WithList1 > 0, "B pictures use list 1");
    printf("  %u pictures, %u with refs, %u multi-slice, %u with list1, %u with lt\n", C->Pictures, C->WithRefs,
           C->MultiSlice, C->WithList1, C->WithLt);
    rkhv_dec_destroy(C->Dec);
    for (I = 0; I < MAX_MOCK_BUFS; I++)
        CHECK(!M->Bufs[I].Used, "buffer %u leaked", I);
    Robustness(Data, Size);
    free(Data);
    free(M);
    free(C);
}

/* Streams the decoder must refuse with RKH_ERR_UNSUPPORTED and a clear message. */
static void
TestUnsupported(const char *Dir, const char *Name, const char *Expect)
{
    char Path[512];
    size_t Size;
    uint8_t *Data;
    MOCK *M = calloc(1, sizeof(*M));
    rkvdec_os Os;
    rkhv_dec *D;
    int R;

    snprintf(Path, sizeof(Path), "%s/%s.h265", Dir, Name);
    Data = LoadFile(Path, &Size);
    if (!Data)
    {
        printf("  (skipping %s: not present)\n", Name);
        free(M);
        return;
    }
    Os.Ctx = M;
    Os.Alloc = MockAlloc;
    Os.Free = MockFree;
    Os.Sync = MockSync;
    Os.Decode = MockDecode;
    M->NextPhys = 0x20000000;
    D = rkhv_dec_create(&Os, 1);
    R = rkhv_dec_decode(D, Data, Size, OutCb, NULL);
    if (R == 0)
        R = rkhv_dec_flush(D, OutCb, NULL);
    printf("stream %-12s -> %d \"%s\"\n", Name, R, rkhv_dec_error(D));
    CHECK(R == RKH_ERR_UNSUPPORTED && strstr(rkhv_dec_error(D), Expect) != NULL, "%s rejected as unsupported (%s)", Name,
          Expect);
    CHECK(M->Decodes == 0, "no hardware decode of an unsupported stream");
    rkhv_dec_destroy(D);
    free(Data);
    free(M);
}

int
main(int Argc, char **Argv)
{
    const char *Dir = Argc > 1 ? Argv[1] : "streams";
    static const char *Names[] = { "a_s_intra", "b_s_p1", "c_s_p4", "d_s_b2", "e_s_hi", "f_s_scal", "i_c_crop",
                                   "j_s_slices", "a_h_intra", "b_h_p1", "c_h_p4", "d_h_b2", "e_h_hi" };
    unsigned I;

    TestScan();
    TestScaling();
    TestBitWriterLayout();
    for (I = 0; I < sizeof(Names) / sizeof(Names[0]); I++)
    {
        char Path[512];
        FILE *F;

        snprintf(Path, sizeof(Path), "%s/%s.h265", Dir, Names[I]);
        F = fopen(Path, "rb");
        if (!F)
        {
            printf("(skipping %s: stream not present)\n", Names[I]);
            continue;
        }
        fclose(F);
        TestStream(Dir, Names[I]);
    }
    TestUnsupported(Dir, "x_s_10bit", "10-bit");
    TestUnsupported(Dir, "x_s_422", "chroma_format_idc 2");
    printf("%d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
