/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Console test of the RKVDEC hardware decoder THROUGH Media Foundation (no display): an Annex-B H.264 /
 *              HEVC file is split into access units, fed to the video decoder MFT as samples and the NV12 output is
 *              cropped to the display rectangle, CRC-32 (zlib) checked and optionally written.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * Usage: mfthwtest [-avcc] [-len N] [-clsid] [-dll path] [-speed] [-v] in.h264|in.h265 [out.nv12|NUL]
 *   -avcc    wrap the stream as length-prefixed AVCC / HVCC samples with the codec configuration record
 *            (MF_MT_MPEG_SEQUENCE_HEADER) instead of Annex-B samples
 *   -len N   NAL length field size for -avcc (1, 2 or 4, default 4)
 *   -clsid   skip MFTEnumEx and CoCreateInstance the decoder class directly
 *   -dll path  create the decoder class from this library instead of the registered one
 *   -speed   skip the checksum and print the decoding time
 *   -v       print every output frame
 * Prints `crc32 xxxxxxxx` of the cropped NV12 bytes in output order (equal to ffmpeg -pix_fmt nv12 rawvideo).
 * Exit code 0 on success, non-zero on any error.
 */

#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>

#include "rkvdec_hevc.h"

#define MAX_SETS 64

typedef struct NALREF
{
    const uint8_t *Data;    /* NAL unit without start code */
    size_t Size;
    size_t Start;           /* offset of its start code */
    int Type;
} NALREF;

typedef struct AU
{
    size_t Start, End;      /* byte range in the file, start codes included */
    size_t FirstNal, NalCount;
} AU;

static int g_Hevc;
static int g_Verbose;
static const char *g_Dll;
static int g_Speed;

static uint32_t g_Crc;
static FILE *g_Out;

static void
CrcUpdate(const uint8_t *Data, size_t Len)
{
    uint32_t Crc = ~g_Crc;
    size_t I;
    int K;

    if (g_Speed)
        return;
    for (I = 0; I < Len; I++)
    {
        Crc ^= Data[I];
        for (K = 0; K < 8; K++)
            Crc = (Crc >> 1) ^ (0xEDB88320u & (0u - (Crc & 1u)));
    }
    g_Crc = ~Crc;
    if (g_Out)
        fwrite(Data, 1, Len, g_Out);
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Annex-B parsing                                                                                               */
/* ------------------------------------------------------------------------------------------------------------- */

static int
NalTypeOf(const uint8_t *Nal)
{
    return g_Hevc ? (Nal[0] >> 1) & 0x3F : Nal[0] & 0x1F;
}

static int
IsVcl(int Type)
{
    return g_Hevc ? Type < 32 : (Type >= 1 && Type <= 5);
}

static int
IsParamSet(int Type)
{
    return g_Hevc ? (Type >= 32 && Type <= 34) : (Type == 7 || Type == 8);
}

/* Splits the stream into NAL units. Returns their number. */
static size_t
SplitNals(const uint8_t *Buf, size_t Size, NALREF **Out)
{
    NALREF *Nals = NULL;
    size_t Count = 0, Cap = 0, I = 0;

    while (I + 3 <= Size)
    {
        size_t Start, End;

        if (!(Buf[I] == 0 && Buf[I + 1] == 0 && Buf[I + 2] == 1))
        {
            I++;
            continue;
        }
        Start = (I > 0 && Buf[I - 1] == 0) ? I - 1 : I;
        End = I + 3;
        while (End + 3 <= Size && !(Buf[End] == 0 && Buf[End + 1] == 0 && (Buf[End + 2] == 1 || Buf[End + 2] == 0)))
            End++;
        if (End + 3 > Size)
            End = Size;
        else
        {
            /* End is at the 00 00 01 / 00 00 00 of the next start code: skip any further trailing zeros */
        }
        if (Count == Cap)
        {
            Cap = Cap ? Cap * 2 : 1024;
            Nals = realloc(Nals, Cap * sizeof(*Nals));
            if (!Nals)
                return 0;
        }
        Nals[Count].Data = Buf + I + 3;
        Nals[Count].Size = End - (I + 3);
        Nals[Count].Start = Start;
        Nals[Count].Type = 0;
        if (Nals[Count].Size >= 2)
            Nals[Count].Type = NalTypeOf(Nals[Count].Data);
        Count++;
        I = End;
    }
    *Out = Nals;
    return Count;
}

/* Groups NAL units into access units. */
static size_t
SplitAus(const uint8_t *Buf, size_t Size, NALREF *Nals, size_t NalCount, AU **Out)
{
    AU *Aus = NULL;
    size_t Count = 0, I;
    int HaveVcl = 0;

    for (I = 0; I < NalCount; I++)
    {
        const NALREF *N = &Nals[I];
        int Start = 0, Vcl = IsVcl(N->Type), First = 0;

        if (N->Size < 2)
            continue;
        if (Vcl)
            First = g_Hevc ? (N->Data[2] & 0x80) != 0 : (N->Data[1] & 0x80) != 0;
        if (!Count)
            Start = 1;
        else if (g_Hevc)
            Start = N->Type == 35 || (HaveVcl && (((N->Type >= 32 && N->Type <= 34) || N->Type == 39) || (Vcl && First)));
        else
            Start = N->Type == 9 || (HaveVcl && ((N->Type >= 6 && N->Type <= 8) || (Vcl && First)));
        if (Start && Count && !HaveVcl && N->Type != 9 && !(g_Hevc && N->Type == 35))
            Start = 0;      /* parameter sets / SEI before the first slice belong to the same access unit */
        if (Start)
        {
            Aus = realloc(Aus, (Count + 1) * sizeof(*Aus));
            if (!Aus)
                return 0;
            Aus[Count].Start = N->Start;
            Aus[Count].FirstNal = I;
            Aus[Count].NalCount = 0;
            Count++;
            HaveVcl = 0;
        }
        Aus[Count - 1].NalCount++;
        if (Vcl)
            HaveVcl = 1;
    }
    for (I = 0; I < Count; I++)
        Aus[I].End = (I + 1 < Count) ? Aus[I + 1].Start : Size;
    *Out = Aus;
    return Count;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* AVCC / HVCC construction                                                                                      */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct SETS
{
    const NALREF *Nal[MAX_SETS];
    unsigned Count;
} SETS;

static int
CollectSets(const NALREF *Nals, size_t NalCount, SETS *S)
{
    size_t I, J;

    S->Count = 0;
    for (I = 0; I < NalCount; I++)
    {
        if (IsVcl(Nals[I].Type))
            break;
        if (!IsParamSet(Nals[I].Type) || Nals[I].Size < 2)
            continue;
        for (J = 0; J < S->Count; J++)
            if (S->Nal[J]->Size == Nals[I].Size && !memcmp(S->Nal[J]->Data, Nals[I].Data, Nals[I].Size))
                break;
        if (J == S->Count && S->Count < MAX_SETS)
            S->Nal[S->Count++] = &Nals[I];
    }
    return S->Count != 0;
}

static int
IsConfigNal(const SETS *S, const NALREF *N)
{
    unsigned J;

    for (J = 0; J < S->Count; J++)
        if (S->Nal[J]->Size == N->Size && !memcmp(S->Nal[J]->Data, N->Data, N->Size))
            return 1;
    return 0;
}

static uint8_t *
BuildConfig(const SETS *S, unsigned LenSize, uint32_t *OutSize)
{
    size_t Cap = 64, Pos = 0;
    unsigned I, T, Count;
    uint8_t *B;

    for (I = 0; I < S->Count; I++)
        Cap += S->Nal[I]->Size + 3;
    B = malloc(Cap);
    if (!B)
        return NULL;
    memset(B, 0, Cap);

    if (!g_Hevc)
    {
        const NALREF *Sps = NULL;

        for (I = 0; I < S->Count; I++)
            if (S->Nal[I]->Type == 7)
            {
                Sps = S->Nal[I];
                break;
            }
        if (!Sps || Sps->Size < 4)
        {
            free(B);
            return NULL;
        }
        B[Pos++] = 1;
        B[Pos++] = Sps->Data[1];
        B[Pos++] = Sps->Data[2];
        B[Pos++] = Sps->Data[3];
        B[Pos++] = (uint8_t)(0xFC | (LenSize - 1));
        for (T = 7; T <= 8; T++)
        {
            Count = 0;
            for (I = 0; I < S->Count; I++)
                if (S->Nal[I]->Type == (int)T)
                    Count++;
            B[Pos++] = (uint8_t)(T == 7 ? 0xE0 | Count : Count);
            for (I = 0; I < S->Count; I++)
                if (S->Nal[I]->Type == (int)T)
                {
                    B[Pos++] = (uint8_t)(S->Nal[I]->Size >> 8);
                    B[Pos++] = (uint8_t)S->Nal[I]->Size;
                    memcpy(B + Pos, S->Nal[I]->Data, S->Nal[I]->Size);
                    Pos += S->Nal[I]->Size;
                }
        }
    }
    else
    {
        unsigned Arrays = 0;

        B[0] = 1;
        B[13] = 0xF0;
        B[15] = 0xFC;
        B[16] = 0xFD;
        B[17] = 0xF8;
        B[18] = 0xF8;
        B[21] = (uint8_t)(LenSize - 1);
        Pos = 23;
        for (T = 32; T <= 34; T++)
        {
            Count = 0;
            for (I = 0; I < S->Count; I++)
                if (S->Nal[I]->Type == (int)T)
                    Count++;
            if (!Count)
                continue;
            Arrays++;
            B[Pos++] = (uint8_t)(0x80 | T);
            B[Pos++] = (uint8_t)(Count >> 8);
            B[Pos++] = (uint8_t)Count;
            for (I = 0; I < S->Count; I++)
                if (S->Nal[I]->Type == (int)T)
                {
                    B[Pos++] = (uint8_t)(S->Nal[I]->Size >> 8);
                    B[Pos++] = (uint8_t)S->Nal[I]->Size;
                    memcpy(B + Pos, S->Nal[I]->Data, S->Nal[I]->Size);
                    Pos += S->Nal[I]->Size;
                }
        }
        B[22] = (uint8_t)Arrays;
    }
    *OutSize = (uint32_t)Pos;
    return B;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Media Foundation                                                                                              */
/* ------------------------------------------------------------------------------------------------------------- */

static int g_Failed;

#define CHECK(Expr) \
    do { \
        HRESULT Hr_ = (Expr); \
        if (FAILED(Hr_)) { \
            printf("%s failed: %08lx\n", #Expr, (unsigned long)Hr_); \
            return Hr_; \
        } \
    } while (0)

typedef struct OUTSTATE
{
    IMFTransform *Mft;
    unsigned Frames;
    unsigned Bad;
    LONGLONG LastPts;
    int HavePts;
    unsigned ExpectW, ExpectH;
} OUTSTATE;

static HRESULT
SelectOutputType(IMFTransform *Mft)
{
    IMFMediaType *Type;
    DWORD I;
    HRESULT Hr;

    for (I = 0; SUCCEEDED(Hr = IMFTransform_GetOutputAvailableType(Mft, 0, I, &Type)); I++)
    {
        GUID Sub;

        if (SUCCEEDED(IMFMediaType_GetGUID(Type, &MF_MT_SUBTYPE, &Sub)) && IsEqualGUID(&Sub, &MFVideoFormat_NV12))
        {
            Hr = IMFTransform_SetOutputType(Mft, 0, Type, 0);
            IMFMediaType_Release(Type);
            return Hr;
        }
        IMFMediaType_Release(Type);
    }
    printf("no NV12 output type (%08lx)\n", (unsigned long)Hr);
    return FAILED(Hr) ? Hr : E_FAIL;
}

static HRESULT
HandleSample(OUTSTATE *St, IMFSample *Sample)
{
    IMFMediaType *Type;
    IMFMediaBuffer *Buf;
    UINT64 Size64;
    UINT32 Stride = 0, Len;
    MFVideoArea Area;
    unsigned W, H, VisW, VisH, Y;
    LONGLONG Pts = 0, Dur = 0;
    BYTE *Data;
    DWORD Max, Cur;
    HRESULT Hr;
    UINT32 Got;
    int HasPts;

    CHECK(IMFTransform_GetOutputCurrentType(St->Mft, 0, &Type));
    Hr = IMFMediaType_GetUINT64(Type, &MF_MT_FRAME_SIZE, &Size64);
    W = (unsigned)(Size64 >> 32);
    H = (unsigned)Size64;
    VisW = W;
    VisH = H;
    if (SUCCEEDED(IMFMediaType_GetBlob(Type, &MF_MT_MINIMUM_DISPLAY_APERTURE, (BYTE *)&Area, sizeof(Area), &Got))
        && Area.Area.cx && Area.Area.cy)
    {
        VisW = (unsigned)Area.Area.cx;
        VisH = (unsigned)Area.Area.cy;
    }
    if (FAILED(IMFMediaType_GetUINT32(Type, &MF_MT_DEFAULT_STRIDE, &Stride)) || (LONG)Stride <= 0)
        Stride = W;
    IMFMediaType_Release(Type);
    if (FAILED(Hr))
        return Hr;

    HasPts = SUCCEEDED(IMFSample_GetSampleTime(Sample, &Pts));
    IMFSample_GetSampleDuration(Sample, &Dur);

    CHECK(IMFSample_ConvertToContiguousBuffer(Sample, &Buf));
    CHECK(IMFMediaBuffer_Lock(Buf, &Data, &Max, &Cur));
    Len = Cur;
    if ((size_t)Stride * H + (size_t)Stride * ((H + 1) / 2) > Len)
    {
        printf("frame %u: buffer too small: %u bytes for %ux%u stride %u\n", St->Frames, Len, W, H, Stride);
        St->Bad++;
    }
    else
    {
        const BYTE *Uv = Data + (size_t)Stride * H;

        for (Y = 0; Y < VisH; Y++)
            CrcUpdate(Data + (size_t)Y * Stride, VisW);
        for (Y = 0; Y < (VisH + 1) / 2; Y++)
            CrcUpdate(Uv + (size_t)Y * Stride, (VisW + 1) & ~1u);
    }
    IMFMediaBuffer_Unlock(Buf);
    IMFMediaBuffer_Release(Buf);

    if (g_Verbose || St->Frames == 0)
        printf("frame %3u: %ux%u (coded %ux%u stride %u) pts %lld dur %lld%s\n", St->Frames, VisW, VisH, W, H, Stride,
               (long long)Pts, (long long)Dur, HasPts ? "" : " (no pts)");
    if (HasPts)
    {
        if (St->HavePts && Pts < St->LastPts)
        {
            printf("frame %u: timestamp went backwards: %lld after %lld\n", St->Frames, (long long)Pts,
                   (long long)St->LastPts);
            St->Bad++;
        }
        St->LastPts = Pts;
        St->HavePts = 1;
    }
    if (St->ExpectW && (VisW != St->ExpectW || VisH != St->ExpectH))
    {
        printf("frame %u: visible size %ux%u differs from the SPS size %ux%u\n", St->Frames, VisW, VisH, St->ExpectW,
               St->ExpectH);
        St->Bad++;
    }
    St->Frames++;
    return S_OK;
}

/* Pulls everything the transform has ready. Returns S_OK when it needs more input. */
static HRESULT
Pull(OUTSTATE *St)
{
    for (;;)
    {
        MFT_OUTPUT_STREAM_INFO Info;
        MFT_OUTPUT_DATA_BUFFER Out;
        IMFSample *Sample = NULL;
        IMFMediaBuffer *Buf;
        DWORD Status = 0;
        HRESULT Hr;

        CHECK(IMFTransform_GetOutputStreamInfo(St->Mft, 0, &Info));
        memset(&Out, 0, sizeof(Out));
        if (!(Info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES))
        {
            CHECK(MFCreateSample(&Sample));
            CHECK(MFCreateMemoryBuffer(Info.cbSize, &Buf));
            IMFSample_AddBuffer(Sample, Buf);
            IMFMediaBuffer_Release(Buf);
            Out.pSample = Sample;
        }
        Hr = IMFTransform_ProcessOutput(St->Mft, 0, 1, &Out, &Status);
        if (Hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
        {
            if (Sample)
                IMFSample_Release(Sample);
            return S_OK;
        }
        if (Hr == MF_E_TRANSFORM_STREAM_CHANGE)
        {
            if (Sample)
                IMFSample_Release(Sample);
            if (Out.pEvents)
                IMFCollection_Release(Out.pEvents);
            printf("stream change: renegotiating the output type\n");
            Hr = SelectOutputType(St->Mft);
            if (FAILED(Hr))
                return Hr;
            continue;
        }
        if (FAILED(Hr))
        {
            if (Sample)
                IMFSample_Release(Sample);
            printf("ProcessOutput failed: %08lx\n", (unsigned long)Hr);
            return Hr;
        }
        Hr = HandleSample(St, Out.pSample);
        if (Out.pSample)
            IMFSample_Release(Out.pSample);
        if (Out.pEvents)
            IMFCollection_Release(Out.pEvents);
        if (FAILED(Hr))
            return Hr;
    }
}

static HRESULT
CreateFromLibrary(const GUID *Clsid, IMFTransform **Out)
{
    HRESULT (WINAPI *GetClassObject)(REFCLSID, REFIID, void **);
    IClassFactory *Factory;
    HMODULE Module = LoadLibraryExA(g_Dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    HRESULT Hr;

    if (!Module)
        return HRESULT_FROM_WIN32(GetLastError());
    GetClassObject = (void *)GetProcAddress(Module, "DllGetClassObject");
    if (!GetClassObject)
        return HRESULT_FROM_WIN32(GetLastError());
    Hr = GetClassObject(Clsid, &IID_IClassFactory, (void **)&Factory);
    if (FAILED(Hr))
        return Hr;
    Hr = IClassFactory_CreateInstance(Factory, NULL, &IID_IMFTransform, (void **)Out);
    IClassFactory_Release(Factory);
    return Hr;
}

static HRESULT
CreateDecoder(int UseClsid, IMFTransform **Out)
{
    static const GUID ClsidH264 = {0x62ce7e72, 0x4c71, 0x4d20, {0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d}};
    static const GUID ClsidHevc = {0x420a51a3, 0xd605, 0x430c, {0xb4, 0xfc, 0x45, 0x27, 0x4f, 0xa6, 0xc5, 0x62}};
    MFT_REGISTER_TYPE_INFO In;
    IMFActivate **Act = NULL;
    UINT32 Count = 0, I;
    HRESULT Hr = E_FAIL;

    *Out = NULL;
    if (g_Dll)
    {
        Hr = CreateFromLibrary(g_Hevc ? &ClsidHevc : &ClsidH264, Out);
        printf("%s: %08lx\n", g_Dll, (unsigned long)Hr);
        return Hr;
    }
    if (!UseClsid)
    {
        In.guidMajorType = MFMediaType_Video;
        In.guidSubtype = g_Hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264;
        Hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
                       MFT_ENUM_FLAG_SORTANDFILTER, &In, NULL, &Act, &Count);
        printf("MFTEnumEx: %08lx, %u decoder(s)\n", (unsigned long)Hr, Count);
        for (I = 0; SUCCEEDED(Hr) && I < Count; I++)
        {
            WCHAR *Name = NULL;
            UINT32 Len;

            if (SUCCEEDED(IMFActivate_GetAllocatedString(Act[I], &MFT_FRIENDLY_NAME_Attribute, &Name, &Len)))
            {
                printf("  [%u] %ls\n", I, Name);
                CoTaskMemFree(Name);
            }
        }
        for (I = 0; I < Count && !*Out; I++)
            if (FAILED(Hr = IMFActivate_ActivateObject(Act[I], &IID_IMFTransform, (void **)Out)))
            {
                printf("  [%u] ActivateObject: %08lx\n", I, (unsigned long)Hr);
                *Out = NULL;
            }
            else
                printf("  using [%u]\n", I);
        for (I = 0; I < Count; I++)
            IMFActivate_Release(Act[I]);
        CoTaskMemFree(Act);
        if (*Out)
            return S_OK;
        printf("no decoder from the registry\n");
        return FAILED(Hr) ? Hr : MF_E_TOPO_CODEC_NOT_FOUND;
    }
    Hr = CoCreateInstance(g_Hevc ? &ClsidHevc : &ClsidH264, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                          (void **)Out);
    printf("CoCreateInstance: %08lx\n", (unsigned long)Hr);
    return Hr;
}

static HRESULT
Run(const uint8_t *File, size_t FileSize, int Wrap, unsigned LenSize, int UseClsid)
{
    NALREF *Nals = NULL;
    AU *Aus = NULL;
    size_t NalCount, AuCount, A;
    SETS Sets;
    IMFTransform *Mft;
    IMFMediaType *InType;
    OUTSTATE St;
    unsigned W = 0, H = 0;
    LONGLONG Pts = 0, Dur = 333333;
    HRESULT Hr;
    uint8_t *Config = NULL, *Wrapped;
    uint32_t ConfigSize = 0;
    size_t I;

    NalCount = SplitNals(File, FileSize, &Nals);
    AuCount = SplitAus(File, FileSize, Nals, NalCount, &Aus);
    if (!NalCount || !AuCount)
    {
        printf("no NAL units found\n");
        return E_FAIL;
    }
    printf("%u NAL units, %u access units\n", (unsigned)NalCount, (unsigned)AuCount);
    CollectSets(Nals, NalCount, &Sets);

    /* Frame size from the first SPS (what an application gets from its demuxer). */
    for (I = 0; I < Sets.Count; I++)
    {
        if (!g_Hevc && Sets.Nal[I]->Type == 7)
        {
            rkh_sps Sps;
            unsigned X, Y;

            if (rkh_parse_sps(Sets.Nal[I]->Data, Sets.Nal[I]->Size, &Sps) == 0)
            {
                rkh_sps_crop_rect(&Sps, &X, &Y, &W, &H);
                break;
            }
        }
        else if (g_Hevc && Sets.Nal[I]->Type == 33)
        {
            static rkhv_sps Sps;

            if (rkhv_parse_sps(Sets.Nal[I]->Data, Sets.Nal[I]->Size, &Sps) == 0)
            {
                W = Sps.Width - Sps.CropLeft - Sps.CropRight;
                H = Sps.Height - Sps.CropTop - Sps.CropBottom;
                break;
            }
        }
    }
    printf("SPS display size %ux%u, %s samples\n", W, H, Wrap ? "length-prefixed" : "Annex-B");

    Hr = CreateDecoder(UseClsid, &Mft);
    if (FAILED(Hr))
        return Hr;

    CHECK(MFCreateMediaType(&InType));
    CHECK(IMFMediaType_SetGUID(InType, &MF_MT_MAJOR_TYPE, &MFMediaType_Video));
    CHECK(IMFMediaType_SetGUID(InType, &MF_MT_SUBTYPE, g_Hevc ? &MFVideoFormat_HEVC : &MFVideoFormat_H264));
    CHECK(IMFMediaType_SetUINT32(InType, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    if (W && H)
        CHECK(IMFMediaType_SetUINT64(InType, &MF_MT_FRAME_SIZE, (UINT64)W << 32 | H));
    CHECK(IMFMediaType_SetUINT64(InType, &MF_MT_FRAME_RATE, (UINT64)30 << 32 | 1));
    if (Wrap)
    {
        if (!Sets.Count || !(Config = BuildConfig(&Sets, LenSize, &ConfigSize)))
        {
            printf("cannot build the codec configuration record\n");
            return E_FAIL;
        }
        printf("%s record: %u bytes, NAL length size %u\n", g_Hevc ? "hvcC" : "avcC", ConfigSize, LenSize);
        CHECK(IMFMediaType_SetBlob(InType, &MF_MT_MPEG_SEQUENCE_HEADER, Config, ConfigSize));
    }
    CHECK(IMFTransform_SetInputType(Mft, 0, InType, 0));
    IMFMediaType_Release(InType);
    CHECK(SelectOutputType(Mft));

    CHECK(IMFTransform_ProcessMessage(Mft, MFT_MESSAGE_COMMAND_FLUSH, 0));
    CHECK(IMFTransform_ProcessMessage(Mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    CHECK(IMFTransform_ProcessMessage(Mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));

    memset(&St, 0, sizeof(St));
    St.Mft = Mft;
    St.ExpectW = W;
    St.ExpectH = H;
    Wrapped = malloc(FileSize + FileSize / 2 + 64);

    for (A = 0; A < AuCount; A++)
    {
        IMFSample *Sample;
        IMFMediaBuffer *Buf;
        BYTE *Dst;
        const uint8_t *Src = File + Aus[A].Start;
        size_t Len = Aus[A].End - Aus[A].Start;

        if (Wrap)
        {
            size_t Out = 0, N;

            for (N = 0; N < Aus[A].NalCount; N++)
            {
                const NALREF *Nal = &Nals[Aus[A].FirstNal + N];
                unsigned B;

                if (IsParamSet(Nal->Type) && IsConfigNal(&Sets, Nal))
                    continue;
                if (LenSize < 4 && Nal->Size >= ((size_t)1 << (8 * LenSize)))
                {
                    printf("NAL of %u bytes does not fit a %u byte length field\n", (unsigned)Nal->Size, LenSize);
                    return E_FAIL;
                }
                for (B = LenSize; B > 0; B--)
                    Wrapped[Out++] = (uint8_t)(Nal->Size >> (8 * (B - 1)));
                memcpy(Wrapped + Out, Nal->Data, Nal->Size);
                Out += Nal->Size;
            }
            if (!Out)
                continue;
            Src = Wrapped;
            Len = Out;
        }

        CHECK(MFCreateSample(&Sample));
        CHECK(MFCreateMemoryBuffer((DWORD)Len, &Buf));
        CHECK(IMFMediaBuffer_Lock(Buf, &Dst, NULL, NULL));
        memcpy(Dst, Src, Len);
        IMFMediaBuffer_Unlock(Buf);
        IMFMediaBuffer_SetCurrentLength(Buf, (DWORD)Len);
        IMFSample_AddBuffer(Sample, Buf);
        IMFMediaBuffer_Release(Buf);
        IMFSample_SetSampleTime(Sample, Pts);
        IMFSample_SetSampleDuration(Sample, Dur);
        Pts += Dur;

        for (;;)
        {
            Hr = IMFTransform_ProcessInput(Mft, 0, Sample, 0);
            if (Hr != MF_E_NOTACCEPTING)
                break;
            Hr = Pull(&St);
            if (FAILED(Hr))
                break;
        }
        IMFSample_Release(Sample);
        if (FAILED(Hr))
        {
            printf("ProcessInput (AU %u) failed: %08lx\n", (unsigned)A, (unsigned long)Hr);
            return Hr;
        }
        Hr = Pull(&St);
        if (FAILED(Hr))
            return Hr;
    }

    CHECK(IMFTransform_ProcessMessage(Mft, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0));
    CHECK(IMFTransform_ProcessMessage(Mft, MFT_MESSAGE_COMMAND_DRAIN, 0));
    Hr = Pull(&St);
    if (FAILED(Hr))
        return Hr;

    printf("crc32 %08lx\n", (unsigned long)g_Crc);
    printf("%u access units in, %u frames out\n", (unsigned)AuCount, St.Frames);
    IMFTransform_Release(Mft);
    free(Wrapped);
    free(Config);
    free(Nals);
    free(Aus);
    if (!St.Frames || St.Bad)
    {
        printf("FAILED: %u frames, %u problems\n", St.Frames, St.Bad);
        return E_FAIL;
    }
    return S_OK;
}

int
main(int argc, char **argv)
{
    const char *In = NULL, *OutName = NULL;
    int Wrap = 0, UseClsid = 0, I;
    unsigned LenSize = 4;
    uint8_t *Data;
    size_t Size, Len;
    FILE *F;
    ULONGLONG Start;
    HRESULT Hr;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (I = 1; I < argc; I++)
    {
        if (!strcmp(argv[I], "-avcc") || !strcmp(argv[I], "-hvcc"))
            Wrap = 1;
        else if (!strcmp(argv[I], "-len") && I + 1 < argc)
            LenSize = (unsigned)atoi(argv[++I]);
        else if (!strcmp(argv[I], "-clsid"))
            UseClsid = 1;
        else if (!strcmp(argv[I], "-dll") && I + 1 < argc)
            g_Dll = argv[++I];
        else if (!strcmp(argv[I], "-speed"))
            g_Speed = 1;
        else if (!strcmp(argv[I], "-v"))
            g_Verbose = 1;
        else if (!In)
            In = argv[I];
        else if (!OutName)
            OutName = argv[I];
    }
    if (!In || (LenSize != 1 && LenSize != 2 && LenSize != 4))
    {
        printf("usage: mfthwtest [-avcc] [-len 1|2|4] [-clsid] [-dll path] [-speed] [-v] in.h264|in.h265 [out.nv12|NUL]\n");
        return 2;
    }
    Len = strlen(In);
    g_Hevc = (Len > 5 && (!_stricmp(In + Len - 5, ".h265") || !_stricmp(In + Len - 5, ".hevc"))) ||
             (Len > 4 && !_stricmp(In + Len - 4, ".265"));

    F = fopen(In, "rb");
    if (!F)
    {
        printf("cannot open %s\n", In);
        return 1;
    }
    fseek(F, 0, SEEK_END);
    Size = (size_t)ftell(F);
    fseek(F, 0, SEEK_SET);
    Data = malloc(Size + 8);
    if (!Data || fread(Data, 1, Size, F) != Size)
    {
        printf("cannot read %s\n", In);
        fclose(F);
        return 1;
    }
    fclose(F);
    memset(Data + Size, 0, 8);

    if (OutName && _stricmp(OutName, "NUL"))
    {
        g_Out = fopen(OutName, "wb");
        if (!g_Out)
        {
            printf("cannot create %s\n", OutName);
            return 1;
        }
    }

    Hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(Hr))
    {
        printf("CoInitializeEx failed: %08lx\n", (unsigned long)Hr);
        return 1;
    }
    Hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(Hr))
    {
        printf("MFStartup failed: %08lx\n", (unsigned long)Hr);
        return 1;
    }
    printf("%s, %s input\n", g_Hevc ? "HEVC" : "H.264", Wrap ? "length-prefixed" : "Annex-B");
    Start = GetTickCount64();
    Hr = Run(Data, Size, Wrap, LenSize, UseClsid);
    if (g_Speed)
        printf("%lu ms\n", (unsigned long)(GetTickCount64() - Start));
    MFShutdown();
    CoUninitialize();
    if (g_Out)
        fclose(g_Out);
    free(Data);
    g_Failed = FAILED(Hr);
    if (g_Failed)
        printf("mfthwtest: FAILED (%08lx)\n", (unsigned long)Hr);
    return g_Failed ? 1 : 0;
}
