/*
 * PROJECT:     LiberNT Media Foundation decoders
 * FILE:        dll/win32/msmpeg2vdec/rkvdec_backend.c
 * PURPOSE:     Wine's decoder transform interface (wg_transform_*) implemented on the RK3328 RKVDEC hardware
 *              through the user-mode H.264 / HEVC libraries of drivers/directx/rkvdec/umd, or on the Amlogic SM1
 *              decoder (H.264) through drivers/directx/mesonvdec/umd. Video only.
 *
 * SPDX-FileCopyrightText: 2026 LiberNT contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Input samples are Annex-B access units or length-prefixed (AVCC / HVCC) access units; the codec configuration
 * (avcC / hvcC) is taken from MF_MT_MPEG_SEQUENCE_HEADER or MF_MT_USER_DATA, converted to start-code NAL units and
 * decoded before the first sample. The libraries emit pictures in display order through a callback, the pictures are
 * copied (cropped, NV12) into a queue and receive the smallest pending input timestamp, which gives correct
 * presentation times for streams with reordering.
 */

#include "gst_private.h"

#include "mfapi.h"
#include "mferror.h"

#include "rkvdec_os_win.h"
#include "rkvdec_hevc.h"
#include "mvdec.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mfplat);

#define MAX_DECODE_ERRORS 32

struct packet
{
    BYTE *data;
    UINT32 size;
    UINT64 sequence;
    BOOL discontinuity;
};

struct timestamp
{
    INT64 pts;
    UINT64 duration;
    BOOL has_duration;
    UINT64 sequence;            /* of the packet it came with */
};

/* H.264 holds back at most this many decoded pictures. */
#define MAX_REORDER 16

struct frame
{
    BYTE *data;                 /* luma (width x height) followed by interleaved CbCr (2 * ((width + 1) / 2) per row) */
    UINT32 width, height;
    INT64 pts;
    UINT64 duration;
    BOOL has_pts, has_duration, discontinuity;
};

struct transform
{
    CRITICAL_SECTION cs;
    struct wg_transform_attrs attrs;

    BOOL hevc;
    rkvdec_os os;
    rkvdec_win *win;
    rkh_dec *h264;
    rkhv_dec *h265;
    MVDEC_DECODER *meson;

    BYTE *config;               /* parameter sets as Annex-B, decoded after every (re)creation of the decoder */
    UINT32 config_size;
    UINT32 nal_length_size;     /* 1..4 when the stream uses length-prefixed access units, else 0 */

    struct packet *queue;
    UINT32 queue_size;
    UINT32 queue_head;
    UINT32 queue_count;
    UINT64 next_sequence;

    struct timestamp *times;
    UINT32 times_count;
    UINT32 times_size;

    struct frame *frames;
    UINT32 frames_head;
    UINT32 frames_count;
    UINT32 frames_size;

    BOOL draining;
    BOOL drain_flushed;
    BOOL discontinuity;         /* the next output frame follows a discontinuity */
    HRESULT error;              /* reported once by the next read, cleared by it */

    GUID output_subtype;
    MFVideoInfo output_info;
    UINT32 stream_width;
    UINT32 stream_height;
    MFVideoArea stream_aperture;
    MFRatio stream_aspect;
    MFRatio frame_rate;
};

static const GUID *const video_output_subtypes[] =
{
    &MFVideoFormat_NV12,
    &MFVideoFormat_YV12,
    &MFVideoFormat_IYUV,
    &MFVideoFormat_I420,
    &MFVideoFormat_YUY2,
};

static struct transform *get_transform(wg_transform_t handle)
{
    return (struct transform *)(UINT_PTR)handle;
}

static BYTE *wg_sample_data(struct wg_sample *sample)
{
    return (BYTE *)(UINT_PTR)sample->data;
}

static BOOL is_video_output_subtype(const GUID *subtype)
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(video_output_subtypes); ++i)
        if (IsEqualGUID(subtype, video_output_subtypes[i]))
            return TRUE;
    return FALSE;
}

static BOOL is_h264_subtype(const GUID *subtype)
{
    return IsEqualGUID(subtype, &MFVideoFormat_H264) || IsEqualGUID(subtype, &MFVideoFormat_H264_ES);
}

static BOOL is_hevc_subtype(const GUID *subtype)
{
    return IsEqualGUID(subtype, &MFVideoFormat_HEVC) || IsEqualGUID(subtype, &MFVideoFormat_HEVC_ES)
            || IsEqualGUID(subtype, &MFVideoFormat_H265);
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Annex-B / length-prefixed conversion                                                                          */
/* ------------------------------------------------------------------------------------------------------------- */

static const BYTE start_code[4] = {0, 0, 0, 1};

static BOOL has_start_code(const BYTE *data, UINT32 size)
{
    return (size >= 4 && !data[0] && !data[1] && !data[2] && data[3] == 1)
            || (size >= 3 && !data[0] && !data[1] && data[2] == 1);
}

/* Counts the NAL units of a length-prefixed access unit; 0 if it is not a well-formed one with this length size. */
static UINT32 count_prefixed_nals(const BYTE *data, UINT32 size, UINT32 length_size)
{
    UINT32 pos = 0, count = 0, length, i;

    while (pos + length_size <= size)
    {
        for (length = 0, i = 0; i < length_size; ++i)
            length = length << 8 | data[pos + i];
        pos += length_size;
        if (!length || length > size - pos || (data[pos] & 0x80))
            return 0;
        pos += length;
        ++count;
    }
    return pos == size ? count : 0;
}

/* Converts a length-prefixed access unit into start-code form. */
static BYTE *prefixed_to_annexb(const BYTE *data, UINT32 size, UINT32 length_size, UINT32 count, UINT32 *out_size)
{
    UINT32 pos = 0, length, i, out_pos = 0;
    BYTE *out;

    if (!(out = malloc(size + count * 4 + 4)))
        return NULL;
    while (pos < size)
    {
        for (length = 0, i = 0; i < length_size; ++i)
            length = length << 8 | data[pos + i];
        pos += length_size;
        memcpy(out + out_pos, start_code, 4);
        out_pos += 4;
        memcpy(out + out_pos, data + pos, length);
        out_pos += length;
        pos += length;
    }
    *out_size = out_pos;
    return out;
}

static BOOL append_config_nal(BYTE *out, UINT32 *out_size, const BYTE *nal, UINT32 length)
{
    memcpy(out + *out_size, start_code, 4);
    memcpy(out + *out_size + 4, nal, length);
    *out_size += 4 + length;
    return TRUE;
}

/* avcC record: version, profile, compat, level, 0xfc|lengthSizeMinusOne, 0xe0|numSPS, {len16, sps}*, numPPS,
 * {len16, pps}*. */
static HRESULT convert_avcc(struct transform *transform, const BYTE *data, UINT32 size)
{
    UINT32 pos = 5, count, length, out_size = 0, i, set;
    BYTE *out;

    if (!(out = malloc(size + 2 * (31 + 255) * 4 + 8)))
        return E_OUTOFMEMORY;

    for (set = 0; set < 2 && pos < size; ++set)
    {
        count = set ? data[pos] : data[pos] & 0x1f;
        ++pos;
        for (i = 0; i < count; ++i)
        {
            if (pos + 2 > size || pos + 2 + (length = data[pos] << 8 | data[pos + 1]) > size)
            {
                WARN("Truncated avcC record.\n");
                free(out);
                return MF_E_INVALIDMEDIATYPE;
            }
            append_config_nal(out, &out_size, data + pos + 2, length);
            pos += 2 + length;
        }
    }

    transform->nal_length_size = (data[4] & 3) + 1;
    transform->config = out;
    transform->config_size = out_size;
    return S_OK;
}

/* hvcC record: 22 bytes of profile data, byte 21 low bits = lengthSizeMinusOne, byte 22 = numOfArrays, then per array
 * {type, numNalus16, {len16, nal}*}. */
static HRESULT convert_hvcc(struct transform *transform, const BYTE *data, UINT32 size)
{
    UINT32 pos = 23, arrays = data[22], count, length, out_size = 0, i, a;
    BYTE *out;

    if (!(out = malloc(size * 2 + 64)))
        return E_OUTOFMEMORY;

    for (a = 0; a < arrays; ++a)
    {
        if (pos + 3 > size)
            goto truncated;
        count = data[pos + 1] << 8 | data[pos + 2];
        pos += 3;
        for (i = 0; i < count; ++i)
        {
            if (pos + 2 > size || pos + 2 + (length = data[pos] << 8 | data[pos + 1]) > size)
                goto truncated;
            append_config_nal(out, &out_size, data + pos + 2, length);
            pos += 2 + length;
        }
    }

    transform->nal_length_size = (data[21] & 3) + 1;
    transform->config = out;
    transform->config_size = out_size;
    return S_OK;

truncated:
    WARN("Truncated hvcC record.\n");
    free(out);
    return MF_E_INVALIDMEDIATYPE;
}

static HRESULT set_config(struct transform *transform, const BYTE *data, UINT32 size)
{
    if (transform->hevc && size >= 23 && data[0] == 1)
        return convert_hvcc(transform, data, size);
    if (!transform->hevc && size >= 7 && data[0] == 1)
        return convert_avcc(transform, data, size);

    /* Parameter sets that are already Annex-B. */
    if (!has_start_code(data, size))
    {
        WARN("Unrecognized codec configuration, %u bytes.\n", size);
        return S_OK;
    }
    if (!(transform->config = malloc(size)))
        return E_OUTOFMEMORY;
    memcpy(transform->config, data, size);
    transform->config_size = size;
    return S_OK;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Queues                                                                                                        */
/* ------------------------------------------------------------------------------------------------------------- */

static void clear_input(struct transform *transform)
{
    while (transform->queue_count)
    {
        free(transform->queue[transform->queue_head].data);
        transform->queue_head = (transform->queue_head + 1) % transform->queue_size;
        --transform->queue_count;
    }
    transform->queue_head = 0;
}

static void clear_frames(struct transform *transform)
{
    while (transform->frames_count)
    {
        free(transform->frames[transform->frames_head].data);
        transform->frames_head = (transform->frames_head + 1) % transform->frames_size;
        --transform->frames_count;
    }
    transform->frames_head = 0;
}

static void destroy_decoder(struct transform *transform)
{
    if (transform->h264)
        rkh_dec_destroy(transform->h264);
    if (transform->h265)
        rkhv_dec_destroy(transform->h265);
    transform->h264 = NULL;
    transform->h265 = NULL;
}

static void free_transform(struct transform *transform)
{
    clear_input(transform);
    clear_frames(transform);
    destroy_decoder(transform);
    if (transform->win)
        rkvdec_win_close(transform->win);
    MvdecClose(transform->meson);
    free(transform->queue);
    free(transform->times);
    free(transform->frames);
    free(transform->config);
    DeleteCriticalSection(&transform->cs);
    free(transform);
}

/* Records an input timestamp, keeping the list sorted (insertion sort, the list is short). */
static void add_timestamp(struct transform *transform, const struct wg_sample *sample, UINT64 sequence)
{
    struct timestamp ts = {sample->pts, sample->duration, !!(sample->flags & WG_SAMPLE_FLAG_HAS_DURATION),
            sequence};
    UINT32 i;

    if (!(sample->flags & WG_SAMPLE_FLAG_HAS_PTS))
        return;
    if (transform->times_count == transform->times_size)
    {
        UINT32 size = transform->times_size ? transform->times_size * 2 : 32;
        struct timestamp *times = realloc(transform->times, size * sizeof(*times));

        if (!times)
            return;
        transform->times = times;
        transform->times_size = size;
    }
    for (i = transform->times_count; i && transform->times[i - 1].pts > ts.pts; --i)
        transform->times[i] = transform->times[i - 1];
    transform->times[i] = ts;
    ++transform->times_count;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Decoder                                                                                                       */
/* ------------------------------------------------------------------------------------------------------------- */

static struct frame *next_frame(struct transform *transform)
{
    struct frame *frame;

    if (transform->frames_count == transform->frames_size)
    {
        UINT32 size = transform->frames_size ? transform->frames_size * 2 : 8, i;
        struct frame *frames = calloc(size, sizeof(*frames));

        if (!frames)
            return NULL;
        for (i = 0; i < transform->frames_count; ++i)
            frames[i] = transform->frames[(transform->frames_head + i) % transform->frames_size];
        free(transform->frames);
        transform->frames = frames;
        transform->frames_size = size;
        transform->frames_head = 0;
    }
    frame = &transform->frames[(transform->frames_head + transform->frames_count) % transform->frames_size];
    memset(frame, 0, sizeof(*frame));
    return frame;
}

static void finish_frame(struct transform *transform, struct frame *frame)
{
    if (transform->times_count)
    {
        frame->pts = transform->times[0].pts;
        frame->has_pts = TRUE;
        if ((frame->has_duration = transform->times[0].has_duration))
            frame->duration = transform->times[0].duration;
        memmove(transform->times, transform->times + 1, --transform->times_count * sizeof(*transform->times));
    }
    frame->discontinuity = transform->discontinuity;
    transform->discontinuity = FALSE;
    ++transform->frames_count;
}

/* Pictures the firmware dropped leave their timestamps behind. */
static BOOL meson_frame_callback(void *user, const MVDEC_PICTURE *picture)
{
    struct transform *transform = user;
    struct frame *frame;
    UINT32 i, count = 0;

    if (!(frame = next_frame(transform)))
    {
        free(picture->Data);
        return FALSE;
    }
    frame->data = picture->Data;
    frame->width = picture->Width;
    frame->height = picture->Height;

    for (i = 0; i < transform->times_count; ++i)
        if (!picture->HasCookie || transform->times[i].sequence + MAX_REORDER >= picture->Cookie)
            transform->times[count++] = transform->times[i];
    transform->times_count = count;
    finish_frame(transform, frame);
    return TRUE;
}

static int frame_callback(void *user, const rkh_out_frame *src)
{
    struct transform *transform = user;
    UINT32 width = src->Width, height = src->Height, chroma_width = (width + 1) / 2, chroma_height = (height + 1) / 2;
    UINT32 y, copy;
    struct frame *frame;
    const BYTE *uv;
    BYTE *dst;

    if (!width || !height)
        return 0;

    if (!(frame = next_frame(transform)))
        return 1;
    if (!(frame->data = malloc((size_t)width * height + (size_t)chroma_width * 2 * chroma_height)))
        return 1;
    frame->width = width;
    frame->height = height;

    dst = frame->data;
    for (y = 0; y < height; ++y)
        memcpy(dst + (size_t)y * width, src->Data + (size_t)(src->CropY + y) * src->HorStride + src->CropX, width);

    dst += (size_t)width * height;
    copy = min(width, chroma_width * 2);
    if (src->Monochrome)
        memset(dst, 0x80, (size_t)chroma_width * 2 * chroma_height);
    else
    {
        uv = src->Data + (size_t)src->VerStride * src->HorStride;
        for (y = 0; y < chroma_height; ++y)
        {
            memcpy(dst + (size_t)y * chroma_width * 2,
                    uv + (size_t)(src->CropY / 2 + y) * src->HorStride + src->CropX, copy);
            if (copy < chroma_width * 2)
                memset(dst + (size_t)y * chroma_width * 2 + copy, 0x80, chroma_width * 2 - copy);
        }
    }

    finish_frame(transform, frame);
    return 0;
}

static int meson_status(DWORD error)
{
    if (error == ERROR_SUCCESS)
        return RKH_OK;
    return error == ERROR_NOT_ENOUGH_MEMORY ? RKH_ERR_NOMEM : RKH_ERR_HW;
}

/* The firmware decodes 8-bit 4:2:0 only. */
static BOOL is_meson_stream(const BYTE *data, UINT32 size)
{
    size_t pos = 0;
    rkh_nal nal;
    rkh_sps sps;

    while (rkh_nal_next(data, size, &pos, &nal))
    {
        if (nal.Type != 7)
            continue;
        if (rkh_parse_sps(nal.Data, nal.Size, &sps) == RKH_ERR_UNSUPPORTED)
            return FALSE;
        if (sps.ChromaFormatIdc != 1 || sps.BitDepthLumaMinus8 || sps.BitDepthChromaMinus8)
            return FALSE;
    }
    return TRUE;
}

static int meson_decode(struct transform *transform, const BYTE *data, UINT32 size, const UINT64 *sequence)
{
    DWORD error;

    if (!is_meson_stream(data, size))
        return RKH_ERR_UNSUPPORTED;
    if ((error = MvdecDecode(transform->meson, data, size, sequence, meson_frame_callback, transform)))
        WARN("Meson decode failed, error %lu.\n", error);
    return meson_status(error);
}

static HRESULT decoder_status_to_hr(int status)
{
    if (status == RKH_ERR_UNSUPPORTED)
        return MF_E_INVALIDMEDIATYPE;
    if (status == RKH_ERR_NOMEM)
        return E_OUTOFMEMORY;
    return E_FAIL;
}

static int decoder_decode(struct transform *transform, const BYTE *data, UINT32 size, const UINT64 *sequence)
{
    int ret;

    if (transform->meson)
        return meson_decode(transform, data, size, sequence);

    if (transform->hevc)
    {
        if ((ret = rkhv_dec_decode(transform->h265, data, size, frame_callback, transform)))
            WARN("HEVC decode failed, %d: %s\n", ret, rkhv_dec_error(transform->h265));
    }
    else if ((ret = rkh_dec_decode(transform->h264, data, size, frame_callback, transform)))
        WARN("H.264 decode failed, %d: %s\n", ret, rkh_dec_error(transform->h264));
    return ret;
}

static int decoder_flush(struct transform *transform)
{
    int ret;

    if (transform->meson)
        return meson_status(MvdecDrain(transform->meson, meson_frame_callback, transform));

    if (transform->hevc)
    {
        if ((ret = rkhv_dec_flush(transform->h265, frame_callback, transform)))
            WARN("HEVC flush failed, %d: %s\n", ret, rkhv_dec_error(transform->h265));
    }
    else if ((ret = rkh_dec_flush(transform->h264, frame_callback, transform)))
        WARN("H.264 flush failed, %d: %s\n", ret, rkh_dec_error(transform->h264));
    return ret;
}

/* (Re)creates the decoder state and feeds it the parameter sets of the codec configuration. */
static HRESULT create_decoder(struct transform *transform)
{
    int ret;

    destroy_decoder(transform);
    if (transform->meson)
        MvdecReset(transform->meson);
    else if (transform->hevc)
        transform->h265 = rkhv_dec_create(&transform->os, 1);
    else
        transform->h264 = rkh_dec_create(&transform->os, 1);
    if (!transform->h264 && !transform->h265 && !transform->meson)
        return E_OUTOFMEMORY;

    if (transform->config_size && (ret = decoder_decode(transform, transform->config, transform->config_size, NULL)))
        return decoder_status_to_hr(ret);
    return S_OK;
}

/* Decodes queued input until at least one frame is available. */
static HRESULT receive_frame(struct transform *transform)
{
    unsigned int errors = 0;
    struct packet *packet;
    BYTE *converted;
    UINT32 size, count;
    int ret;

    while (!transform->frames_count)
    {
        if (transform->queue_count)
        {
            packet = &transform->queue[transform->queue_head];
            converted = NULL;
            size = packet->size;

            count = 0;
            if (transform->nal_length_size)
            {
                if ((count = count_prefixed_nals(packet->data, size, transform->nal_length_size)))
                    converted = prefixed_to_annexb(packet->data, size, transform->nal_length_size, count, &size);
            }
            else if (!has_start_code(packet->data, size) && (count = count_prefixed_nals(packet->data, size, 4)))
                converted = prefixed_to_annexb(packet->data, size, 4, count, &size);

            ret = 0;
            if (packet->discontinuity)
            {
                if (transform->frames_count || !(ret = decoder_flush(transform)))
                    transform->discontinuity = TRUE;
            }
            if (!ret)
                ret = decoder_decode(transform, converted ? converted : packet->data, size, &packet->sequence);
            free(converted);

            free(packet->data);
            transform->queue_head = (transform->queue_head + 1) % transform->queue_size;
            --transform->queue_count;

            if (ret)
            {
                transform->error = decoder_status_to_hr(ret);
                if (ret == RKH_ERR_UNSUPPORTED || ++errors > MAX_DECODE_ERRORS)
                    break;
            }
        }
        else if (transform->draining && !transform->drain_flushed)
        {
            transform->drain_flushed = TRUE;
            if ((ret = decoder_flush(transform)))
                transform->error = decoder_status_to_hr(ret);
        }
        else
            break;
    }

    if (transform->frames_count)
        return S_OK;
    if (transform->draining && transform->drain_flushed && !transform->queue_count)
    {
        transform->draining = transform->drain_flushed = FALSE;
        transform->times_count = 0;
    }
    return MF_E_TRANSFORM_NEED_MORE_INPUT;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Types                                                                                                         */
/* ------------------------------------------------------------------------------------------------------------- */

static HRESULT get_video_output(IMFMediaType *type, GUID *subtype, MFVideoInfo *info, MFRatio *aspect)
{
    UINT64 ratio;
    UINT32 size;
    HRESULT hr;

    memset(info, 0, sizeof(*info));
    if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, subtype)))
        return hr;
    if (!is_video_output_subtype(subtype))
    {
        WARN("Unsupported output subtype %s.\n", debugstr_guid(subtype));
        return MF_E_INVALIDMEDIATYPE;
    }

    if (SUCCEEDED(IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &ratio)))
    {
        info->dwWidth = ratio >> 32;
        info->dwHeight = (UINT32)ratio;
    }
    if (FAILED(IMFMediaType_GetBlob(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, (BYTE *)&info->MinimumDisplayAperture,
            sizeof(info->MinimumDisplayAperture), &size)))
        memset(&info->MinimumDisplayAperture, 0, sizeof(info->MinimumDisplayAperture));

    aspect->Numerator = aspect->Denominator = 1;
    if (SUCCEEDED(IMFMediaType_GetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, &ratio)) && (ratio >> 32) && (UINT32)ratio)
    {
        aspect->Numerator = ratio >> 32;
        aspect->Denominator = (UINT32)ratio;
    }
    return S_OK;
}

static HRESULT create_video(struct transform *transform, IMFMediaType *input_type, IMFMediaType *output_type)
{
    UINT32 header_size;
    BYTE *header;
    GUID subtype;
    UINT64 ratio;
    HRESULT hr;

    if (FAILED(hr = IMFMediaType_GetGUID(input_type, &MF_MT_SUBTYPE, &subtype)))
        return hr;
    if (is_hevc_subtype(&subtype))
        transform->hevc = TRUE;
    else if (!is_h264_subtype(&subtype))
    {
        FIXME("Unsupported input subtype %s.\n", debugstr_guid(&subtype));
        return MF_E_INVALIDMEDIATYPE;
    }
    if (FAILED(hr = get_video_output(output_type, &transform->output_subtype, &transform->output_info,
            &transform->stream_aspect)))
        return hr;

    transform->stream_width = transform->output_info.dwWidth;
    transform->stream_height = transform->output_info.dwHeight;
    transform->stream_aperture = transform->output_info.MinimumDisplayAperture;
    if (SUCCEEDED(IMFMediaType_GetUINT64(input_type, &MF_MT_FRAME_RATE, &ratio)) && (ratio >> 32) && (UINT32)ratio)
    {
        transform->frame_rate.Numerator = ratio >> 32;
        transform->frame_rate.Denominator = (UINT32)ratio;
    }

    if (SUCCEEDED(IMFMediaType_GetAllocatedBlob(input_type, &MF_MT_MPEG_SEQUENCE_HEADER, &header, &header_size))
            || SUCCEEDED(IMFMediaType_GetAllocatedBlob(input_type, &MF_MT_USER_DATA, &header, &header_size)))
    {
        hr = set_config(transform, header, header_size);
        CoTaskMemFree(header);
        if (FAILED(hr))
            return hr;
    }

    if (!(transform->win = rkvdec_win_open(&transform->os)))
    {
        DWORD error = transform->hevc ? ERROR_NOT_SUPPORTED : MvdecOpen(&transform->meson);

        if (error)
        {
            WARN("No hardware decoder is available, error %lu.\n", error);
            return MF_E_TOPO_CODEC_NOT_FOUND;
        }
    }
    if (FAILED(hr = create_decoder(transform)))
        return hr;

    TRACE("Created RKVDEC %s decoder %p, output %s %ux%u, nal length size %u.\n", transform->hevc ? "HEVC" : "H.264",
            transform, debugstr_guid(&transform->output_subtype), transform->stream_width, transform->stream_height,
            transform->nal_length_size);
    return S_OK;
}

HRESULT wg_transform_create_mf(IMFMediaType *input_type, IMFMediaType *output_type,
        const struct wg_transform_attrs *attrs, wg_transform_t *out)
{
    struct transform *transform;
    GUID major;
    HRESULT hr;

    TRACE("input_type %p, output_type %p.\n", input_type, output_type);

    *out = 0;
    if (FAILED(hr = IMFMediaType_GetMajorType(input_type, &major)))
        return hr;
    if (!IsEqualGUID(&major, &MFMediaType_Video))
        return MF_E_TOPO_CODEC_NOT_FOUND;
    if (!(transform = calloc(1, sizeof(*transform))))
        return E_OUTOFMEMORY;

    InitializeCriticalSection(&transform->cs);
    transform->attrs = *attrs;
    transform->queue_size = attrs->input_queue_length + 1;

    if (!(transform->queue = calloc(transform->queue_size, sizeof(*transform->queue))))
        hr = E_OUTOFMEMORY;
    else
        hr = create_video(transform, input_type, output_type);

    if (FAILED(hr))
    {
        WARN("Failed to create transform, hr %#lx.\n", hr);
        free_transform(transform);
        return hr;
    }

    *out = (wg_transform_t)(UINT_PTR)transform;
    return S_OK;
}

void wg_transform_destroy(wg_transform_t handle)
{
    TRACE("transform %#I64x.\n", handle);

    free_transform(get_transform(handle));
}

HRESULT wg_transform_push_data(wg_transform_t handle, struct wg_sample *sample)
{
    struct transform *transform = get_transform(handle);
    BYTE *data;
    HRESULT hr = S_OK;

    TRACE("transform %p, sample %p, size %u, flags %#x.\n", transform, sample, sample->size, sample->flags);

    EnterCriticalSection(&transform->cs);

    if (transform->draining || transform->queue_count == transform->queue_size)
        hr = MF_E_NOTACCEPTING;
    else if (sample->size)
    {
        if (!(data = malloc(sample->size)))
            hr = E_OUTOFMEMORY;
        else
        {
            struct packet *packet = &transform->queue[(transform->queue_head + transform->queue_count++)
                    % transform->queue_size];

            memcpy(data, wg_sample_data(sample), sample->size);
            packet->data = data;
            packet->size = sample->size;
            packet->sequence = transform->next_sequence++;
            packet->discontinuity = !!(sample->flags & WG_SAMPLE_FLAG_DISCONTINUITY);
            add_timestamp(transform, sample, packet->sequence);
        }
    }

    LeaveCriticalSection(&transform->cs);
    return hr;
}

/* ------------------------------------------------------------------------------------------------------------- */
/* Output                                                                                                        */
/* ------------------------------------------------------------------------------------------------------------- */

/* An aperture covering the whole frame is the same as no aperture. */
static BOOL is_full_frame_aperture(const MFVideoArea *aperture, UINT32 width, UINT32 height)
{
    return !aperture->OffsetX.value && !aperture->OffsetY.value
            && aperture->Area.cx == (LONG)width && aperture->Area.cy == (LONG)height;
}

/* Returns TRUE if the decoded geometry differs from the one last reported. */
static BOOL update_stream_geometry(struct transform *transform, const struct frame *frame)
{
    UINT32 align = transform->attrs.output_plane_align;
    UINT32 width = (frame->width + align) & ~align, height = (frame->height + align) & ~align;
    MFVideoArea aperture = {{0}}, current = transform->stream_aperture;

    if (is_full_frame_aperture(&current, transform->stream_width, transform->stream_height))
        memset(&current, 0, sizeof(current));

    if (width != frame->width || height != frame->height)
    {
        aperture.Area.cx = frame->width;
        aperture.Area.cy = frame->height;
    }

    if (width == transform->stream_width && height == transform->stream_height
            && !memcmp(&aperture, &current, sizeof(aperture)))
        return FALSE;

    TRACE("Stream geometry changed to %ux%u, visible %ux%u.\n", width, height, frame->width, frame->height);

    transform->stream_width = width;
    transform->stream_height = height;
    transform->stream_aperture = aperture;
    return TRUE;
}

static void pack_yuy2_row(BYTE *dst, const BYTE *y, const BYTE *uv, UINT32 width)
{
    UINT32 i;

    for (i = 0; i + 1 < width; i += 2, dst += 4)
    {
        dst[0] = y[i];
        dst[1] = uv[i];
        dst[2] = y[i + 1];
        dst[3] = uv[i + 1];
    }
    if (width & 1)
    {
        dst[0] = dst[2] = y[width - 1];
        dst[1] = uv[width - 1];
        dst[3] = uv[width];
    }
}

/* Lays out planes like Wine's GStreamer transform: rows padded to the plane alignment, plus any padding the output
 * type's display aperture requests. */
static HRESULT copy_video_frame(struct transform *transform, const struct frame *frame, struct wg_sample *sample)
{
    const MFVideoArea *aperture = &transform->output_info.MinimumDisplayAperture;
    BOOL yuy2 = IsEqualGUID(&transform->output_subtype, &MFVideoFormat_YUY2);
    BOOL nv12 = IsEqualGUID(&transform->output_subtype, &MFVideoFormat_NV12);
    UINT32 align = transform->attrs.output_plane_align, width = frame->width, height = frame->height;
    UINT32 chroma_width = (width + 1) / 2, chroma_height = (height + 1) / 2;
    UINT32 plane_width = (width + align) & ~align, plane_height = (height + align) & ~align;
    UINT32 pitch, chroma_pitch, chroma_rows, size, row, col;
    BYTE *data = wg_sample_data(sample), *u_plane, *v_plane;
    const BYTE *src_y = frame->data, *src_uv = frame->data + (size_t)width * height;
    LONG extra;

    if (!is_mf_video_area_empty(aperture))
    {
        if ((extra = (LONG)transform->output_info.dwWidth - aperture->OffsetX.value - aperture->Area.cx) > 0)
            plane_width = max(plane_width, width + extra);
        if ((extra = (LONG)transform->output_info.dwHeight - aperture->OffsetY.value - aperture->Area.cy) > 0)
            plane_height = max(plane_height, height + extra);
    }

    if (sample->stride < 0)
    {
        FIXME("Bottom-up output is not supported.\n");
        return E_NOTIMPL;
    }
    if (sample->stride)
        pitch = sample->stride;
    else
        pitch = ((yuy2 ? plane_width * 2 : plane_width) + align) & ~align;

    chroma_rows = (plane_height + 1) / 2;
    chroma_pitch = nv12 ? pitch : pitch / 2;
    if (yuy2)
        size = pitch * plane_height;
    else if (nv12)
        size = pitch * (plane_height + chroma_rows);
    else
        size = pitch * plane_height + 2 * chroma_pitch * chroma_rows;

    if (pitch < (yuy2 ? width * 2 : width) || (!yuy2 && chroma_pitch < (nv12 ? chroma_width * 2 : chroma_width))
            || sample->max_size < size)
    {
        ERR("Output buffer is too small, pitch %u, size %u, need %ux%u.\n", pitch, sample->max_size, width, height);
        return MF_E_BUFFERTOOSMALL;
    }

    if (yuy2)
    {
        for (row = 0; row < plane_height; ++row)
        {
            UINT32 src = min(row, height - 1);

            pack_yuy2_row(data + row * pitch, src_y + (size_t)src * width,
                    src_uv + (size_t)(src / 2) * chroma_width * 2, width);
        }
    }
    else
    {
        for (row = 0; row < plane_height; ++row)
            memcpy(data + row * pitch, src_y + (size_t)min(row, height - 1) * width, width);

        u_plane = data + pitch * plane_height;
        for (row = 0; nv12 && row < chroma_rows; ++row)
            memcpy(u_plane + row * pitch, src_uv + (size_t)min(row, chroma_height - 1) * chroma_width * 2,
                    chroma_width * 2);

        v_plane = u_plane + chroma_pitch * chroma_rows;
        if (IsEqualGUID(&transform->output_subtype, &MFVideoFormat_YV12))
        {
            BYTE *plane = u_plane;
            u_plane = v_plane;
            v_plane = plane;
        }
        for (row = 0; !nv12 && row < chroma_rows; ++row)
        {
            const BYTE *uv = src_uv + (size_t)min(row, chroma_height - 1) * chroma_width * 2;

            for (col = 0; col < chroma_width; ++col)
            {
                u_plane[row * chroma_pitch + col] = uv[2 * col];
                v_plane[row * chroma_pitch + col] = uv[2 * col + 1];
            }
        }
    }

    sample->size = size;
    return S_OK;
}

static void release_frame(struct transform *transform)
{
    const struct frame *frame = &transform->frames[transform->frames_head];

    if (transform->meson)
        MvdecRelease(transform->meson, frame->data, frame->width * frame->height
                + ((frame->width + 1) & ~1u) * ((frame->height + 1) / 2));
    else
        free(frame->data);
    transform->frames[transform->frames_head].data = NULL;
    transform->frames_head = (transform->frames_head + 1) % transform->frames_size;
    --transform->frames_count;
}

static HRESULT read_video(struct transform *transform, struct wg_sample *sample)
{
    const struct frame *frame;
    HRESULT hr;

    if (FAILED(hr = receive_frame(transform)))
    {
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT && FAILED(transform->error))
        {
            hr = transform->error;
            transform->error = S_OK;
        }
        return hr;
    }
    transform->error = S_OK;

    frame = &transform->frames[transform->frames_head];

    if (update_stream_geometry(transform, frame) && transform->attrs.allow_format_change)
        return MF_E_TRANSFORM_STREAM_CHANGE;

    if (FAILED(hr = copy_video_frame(transform, frame, sample)))
        return hr;

    if (frame->has_pts)
    {
        sample->pts = frame->pts;
        sample->flags |= WG_SAMPLE_FLAG_HAS_PTS;
        if (transform->attrs.preserve_timestamps)
            sample->flags |= WG_SAMPLE_FLAG_PRESERVE_TIMESTAMPS;
    }
    if (frame->has_duration && frame->duration)
    {
        sample->duration = frame->duration;
        sample->flags |= WG_SAMPLE_FLAG_HAS_DURATION;
    }
    if (frame->discontinuity)
        sample->flags |= WG_SAMPLE_FLAG_DISCONTINUITY;
    sample->flags |= WG_SAMPLE_FLAG_SYNC_POINT;

    release_frame(transform);
    return S_OK;
}

HRESULT wg_transform_read_data(wg_transform_t handle, struct wg_sample *sample)
{
    struct transform *transform = get_transform(handle);
    HRESULT hr;

    TRACE("transform %p, sample %p, max_size %u, stride %d.\n", transform, sample, sample->max_size, sample->stride);

    EnterCriticalSection(&transform->cs);
    hr = read_video(transform, sample);
    LeaveCriticalSection(&transform->cs);

    if (hr != S_OK)
        sample->size = 0;
    return hr;
}

bool wg_transform_get_status(wg_transform_t handle, bool *accepts_input)
{
    struct transform *transform = get_transform(handle);

    EnterCriticalSection(&transform->cs);
    *accepts_input = !transform->draining && transform->queue_count < transform->queue_size;
    LeaveCriticalSection(&transform->cs);
    return true;
}

HRESULT wg_transform_get_output_type(wg_transform_t handle, IMFMediaType **media_type)
{
    struct transform *transform = get_transform(handle);
    MFVIDEOFORMAT format = {0};
    HRESULT hr;

    TRACE("transform %p, media_type %p.\n", transform, media_type);

    EnterCriticalSection(&transform->cs);
    format.dwSize = sizeof(format);
    format.guidFormat = transform->output_subtype;
    format.videoInfo.dwWidth = transform->stream_width;
    format.videoInfo.dwHeight = transform->stream_height;
    format.videoInfo.PixelAspectRatio = transform->stream_aspect;
    format.videoInfo.FramesPerSecond = transform->frame_rate;
    format.videoInfo.MinimumDisplayAperture = transform->stream_aperture;
    format.videoInfo.GeometricAperture = transform->stream_aperture;
    format.videoInfo.PanScanAperture = transform->stream_aperture;
    hr = MFCreateVideoMediaType(&format, (IMFVideoMediaType **)media_type);
    LeaveCriticalSection(&transform->cs);
    return hr;
}

HRESULT wg_transform_set_output_type(wg_transform_t handle, IMFMediaType *media_type)
{
    struct transform *transform = get_transform(handle);
    MFVideoInfo info;
    MFRatio aspect;
    GUID subtype;
    HRESULT hr;

    TRACE("transform %p, media_type %p.\n", transform, media_type);

    EnterCriticalSection(&transform->cs);

    if (SUCCEEDED(hr = get_video_output(media_type, &subtype, &info, &aspect)))
    {
        transform->output_subtype = subtype;
        transform->output_info = info;
        if (!transform->attrs.allow_format_change)
        {
            transform->stream_width = info.dwWidth;
            transform->stream_height = info.dwHeight;
            transform->stream_aperture = info.MinimumDisplayAperture;
            transform->stream_aspect = aspect;
        }
    }

    LeaveCriticalSection(&transform->cs);
    return hr;
}

HRESULT wg_transform_drain(wg_transform_t handle)
{
    struct transform *transform = get_transform(handle);

    TRACE("transform %p.\n", transform);

    EnterCriticalSection(&transform->cs);
    transform->draining = TRUE;
    transform->drain_flushed = FALSE;
    LeaveCriticalSection(&transform->cs);
    return S_OK;
}

HRESULT wg_transform_flush(wg_transform_t handle)
{
    struct transform *transform = get_transform(handle);
    HRESULT hr;

    TRACE("transform %p.\n", transform);

    EnterCriticalSection(&transform->cs);
    clear_input(transform);
    clear_frames(transform);
    transform->times_count = 0;
    transform->draining = transform->drain_flushed = FALSE;
    transform->discontinuity = FALSE;
    transform->error = S_OK;
    /* Drop all reference state: decoding resumes at the next random access point. */
    hr = create_decoder(transform);
    LeaveCriticalSection(&transform->cs);
    return hr;
}

void wg_transform_notify_qos(wg_transform_t handle,
        bool underflow, double proportion, int64_t diff, uint64_t timestamp)
{
    TRACE("transform %#I64x, underflow %d, proportion %.16e, diff %I64d, timestamp %I64u.\n",
            handle, underflow, proportion, diff, timestamp);
}

HRESULT check_video_transform_support(const MFVIDEOFORMAT *input, const MFVIDEOFORMAT *output)
{
    if ((!is_h264_subtype(&input->guidFormat) && !is_hevc_subtype(&input->guidFormat))
            || !is_video_output_subtype(&output->guidFormat))
        return MF_E_INVALIDMEDIATYPE;
    if (is_h264_subtype(&input->guidFormat) && MvdecProbe())
        return S_OK;
    return rkvdec_win_probe() ? S_OK : MF_E_TOPO_CODEC_NOT_FOUND;
}

HRESULT check_audio_transform_support(const WAVEFORMATEX *input, const WAVEFORMATEX *output)
{
    return MF_E_TOPO_CODEC_NOT_FOUND;
}
