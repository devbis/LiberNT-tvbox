/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Command-line HEVC decoder test: Annex-B file in, cropped NV12 frames (display order) out.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * Usage: rkvdechevc [-u] [-v] in.h265 out.nv12|NUL [maxframes]
 *   Output is raw NV12 (planar luma, then interleaved CbCr), cropped to the SPS conformance window, frames in
 *   output (display) order: byte-identical to `ffmpeg -i in.h265 -pix_fmt nv12 -f rawvideo out.nv12`.
 *   -u  use uncached buffer mappings (no cache maintenance), -v  trace every picture.
 *   maxframes limits the number of decoded pictures (debugging).
 * Exit code 0 on success, non-zero on any error.
 */

#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../rkvdec_abi.h"
#include "rkvdec_hevc.h"
#include "rkvdec_os_win.h"

typedef struct OUTCTX
{
    FILE *File;
    unsigned Frames;
    int Error;
    uint8_t *Row;
    uint32_t Crc;       /* CRC-32 (zlib) of everything written, so a run can be checked without copying the output */
} OUTCTX;

static size_t
PutRow(OUTCTX *C, const uint8_t *Data, size_t Len)
{
    uint32_t Crc = ~C->Crc;
    size_t I;
    int K;

    for (I = 0; I < Len; I++)
    {
        Crc ^= Data[I];
        for (K = 0; K < 8; K++)
            Crc = (Crc >> 1) ^ (0xEDB88320u & (0u - (Crc & 1u)));
    }
    C->Crc = ~Crc;
    return fwrite(Data, 1, Len, C->File);
}

static int
OutputFrame(void *User, const rkh_out_frame *F)
{
    OUTCTX *C = User;
    unsigned Y, ChromaH = F->Height / 2;

    printf("frame %3u: poc %5d type %c%s decode#%u hw %lu us\n", F->OutputIndex, F->Poc, F->SliceType,
           F->IsRef ? " ref" : "", F->DecodeIndex, (unsigned long)F->HwUs);
    for (Y = 0; Y < F->Height; Y++)
        if (PutRow(C, F->Data + (size_t)(F->CropY + Y) * F->HorStride + F->CropX, F->Width) != F->Width)
            goto WriteError;
    if (F->Monochrome)
    {
        memset(C->Row, 0x80, F->Width);
        for (Y = 0; Y < ChromaH; Y++)
            if (PutRow(C, C->Row, F->Width) != F->Width)
                goto WriteError;
    }
    else
    {
        const uint8_t *Uv = F->Data + (size_t)F->VerStride * F->HorStride;

        for (Y = 0; Y < ChromaH; Y++)
            if (PutRow(C, Uv + (size_t)(F->CropY / 2 + Y) * F->HorStride + F->CropX, F->Width) != F->Width)
                goto WriteError;
    }
    C->Frames++;
    return 0;
WriteError:
    printf("write error on the output file\n");
    C->Error = 1;
    return 1;
}

static void
TraceMsg(void *User, const char *Msg)
{
    (void)User;
    printf("  %s\n", Msg);
}

int
main(int argc, char **argv)
{
    const char *In = NULL, *OutName = NULL;
    unsigned MaxFrames = 0;
    int Cached = 1, Verbose = 0, I, Ret = 1, R;
    FILE *F;
    long Size;
    uint8_t *Data;
    rkvdec_os Os;
    rkvdec_win *Win;
    rkhv_dec *Dec;
    OUTCTX Ctx;
    DWORD T0;
    const rkh_stats *St;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (I = 1; I < argc; I++)
    {
        if (!strcmp(argv[I], "-u"))
            Cached = 0;
        else if (!strcmp(argv[I], "-v"))
            Verbose = 1;
        else if (!In)
            In = argv[I];
        else if (!OutName)
            OutName = argv[I];
        else
            MaxFrames = (unsigned)atoi(argv[I]);
    }
    if (!In || !OutName)
    {
        printf("usage: rkvdechevc [-u] [-v] in.h265 out.nv12|NUL [maxframes]\n");
        return 2;
    }

    F = fopen(In, "rb");
    if (!F)
    {
        printf("cannot open %s\n", In);
        return 1;
    }
    fseek(F, 0, SEEK_END);
    Size = ftell(F);
    fseek(F, 0, SEEK_SET);
    Data = malloc((size_t)Size + 4);
    if (!Data || fread(Data, 1, (size_t)Size, F) != (size_t)Size)
    {
        printf("cannot read %s\n", In);
        fclose(F);
        return 1;
    }
    fclose(F);

    memset(&Ctx, 0, sizeof(Ctx));
    Ctx.File = fopen(OutName, "wb");
    Ctx.Row = malloc(8192);
    if (!Ctx.File || !Ctx.Row)
    {
        printf("cannot create %s\n", OutName);
        return 1;
    }

    Win = rkvdec_win_open(&Os);
    if (!Win)
    {
        printf("cannot open %s: %lu\n", RKVDEC_USER_PATH, GetLastError());
        return 1;
    }
    Dec = rkhv_dec_create(&Os, Cached);
    if (!Dec)
    {
        printf("out of memory\n");
        return 1;
    }
    if (Verbose)
        rkhv_dec_set_trace(Dec, TraceMsg, NULL);
    rkhv_dec_set_max_pictures(Dec, MaxFrames);

    T0 = GetTickCount();
    R = rkhv_dec_decode(Dec, Data, (size_t)Size, OutputFrame, &Ctx);
    if (R == 0)
        R = rkhv_dec_flush(Dec, OutputFrame, &Ctx);
    if (R != 0)
        printf("DECODE ERROR %d: %s\n", R, rkhv_dec_error(Dec));
    St = rkhv_dec_stats(Dec);
    printf("crc32 %08lx\n", (unsigned long)Ctx.Crc);
    printf("%u pictures decoded, %u frames written, hardware time total %lu us (avg %lu us), wall %lu ms\n",
           St->Pictures, Ctx.Frames, (unsigned long)St->HwUsTotal,
           St->Pictures ? (unsigned long)(St->HwUsTotal / St->Pictures) : 0UL, GetTickCount() - T0);
    Ret = (R == 0 && !Ctx.Error) ? 0 : 1;

    rkhv_dec_destroy(Dec);
    fclose(Ctx.File);
    rkvdec_win_close(Win);
    free(Data);
    free(Ctx.Row);
    return Ret;
}
