/*
 * PROJECT:     LiberNT Media Foundation decoders
 * FILE:        dll/win32/msmpeg2vdec/rkvdec_dispatch.c
 * PURPOSE:     wg_transform_* front that sends H.264 / HEVC to the RKVDEC backend and everything else (AAC, and H.264
 *              when the hardware is missing) to the FFmpeg backend, when that is built in.
 *
 * SPDX-FileCopyrightText: 2026 LiberNT contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * rkvdec_backend.c and ffmpeg.c are compiled with their public wg_transform_* names redefined to rkvdec_* and
 * ffmpeg_* (see CMakeLists.txt); this file provides the real names.
 */

#include "gst_private.h"

#include "mfapi.h"
#include "mferror.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mfplat);

#define DECLARE_BACKEND(p) \
    HRESULT p##_wg_transform_create_mf(IMFMediaType *, IMFMediaType *, const struct wg_transform_attrs *, \
            wg_transform_t *); \
    void p##_wg_transform_destroy(wg_transform_t); \
    HRESULT p##_wg_transform_push_data(wg_transform_t, struct wg_sample *); \
    HRESULT p##_wg_transform_read_data(wg_transform_t, struct wg_sample *); \
    bool p##_wg_transform_get_status(wg_transform_t, bool *); \
    HRESULT p##_wg_transform_get_output_type(wg_transform_t, IMFMediaType **); \
    HRESULT p##_wg_transform_set_output_type(wg_transform_t, IMFMediaType *); \
    HRESULT p##_wg_transform_drain(wg_transform_t); \
    HRESULT p##_wg_transform_flush(wg_transform_t); \
    void p##_wg_transform_notify_qos(wg_transform_t, bool, double, int64_t, uint64_t); \
    HRESULT p##_check_video_transform_support(const MFVIDEOFORMAT *, const MFVIDEOFORMAT *); \
    HRESULT p##_check_audio_transform_support(const WAVEFORMATEX *, const WAVEFORMATEX *);

DECLARE_BACKEND(rkvdec)

#ifdef MSMPEG2VDEC_FFMPEG
DECLARE_BACKEND(ffmpeg)
#define FFMPEG(call) ffmpeg_##call
#else
#define FFMPEG(call) ((void)0, MF_E_TOPO_CODEC_NOT_FOUND)
#endif

struct dispatch
{
    BOOL hardware;
    wg_transform_t inner;
};

static struct dispatch *get_dispatch(wg_transform_t handle)
{
    return (struct dispatch *)(UINT_PTR)handle;
}

HRESULT wg_transform_create_mf(IMFMediaType *input_type, IMFMediaType *output_type,
        const struct wg_transform_attrs *attrs, wg_transform_t *out)
{
    struct dispatch *dispatch;
    GUID major, subtype;
    HRESULT hr;

    *out = 0;
    if (FAILED(hr = IMFMediaType_GetMajorType(input_type, &major)))
        return hr;
    if (!(dispatch = calloc(1, sizeof(*dispatch))))
        return E_OUTOFMEMORY;

    hr = MF_E_TOPO_CODEC_NOT_FOUND;
    if (IsEqualGUID(&major, &MFMediaType_Video))
    {
        if (SUCCEEDED(hr = rkvdec_wg_transform_create_mf(input_type, output_type, attrs, &dispatch->inner)))
            dispatch->hardware = TRUE;
        else if (SUCCEEDED(IMFMediaType_GetGUID(input_type, &MF_MT_SUBTYPE, &subtype))
                && (IsEqualGUID(&subtype, &MFVideoFormat_H264) || IsEqualGUID(&subtype, &MFVideoFormat_H264_ES)))
        {
            WARN("RKVDEC transform unavailable (%#lx), falling back to the software decoder.\n", hr);
#ifdef MSMPEG2VDEC_FFMPEG
            hr = ffmpeg_wg_transform_create_mf(input_type, output_type, attrs, &dispatch->inner);
#endif
        }
    }
#ifdef MSMPEG2VDEC_FFMPEG
    else
        hr = ffmpeg_wg_transform_create_mf(input_type, output_type, attrs, &dispatch->inner);
#endif

    if (FAILED(hr))
    {
        free(dispatch);
        return hr;
    }
    *out = (wg_transform_t)(UINT_PTR)dispatch;
    return S_OK;
}

#ifdef MSMPEG2VDEC_FFMPEG
#define CALL(dispatch, call, ...) \
    ((dispatch)->hardware ? rkvdec_##call(__VA_ARGS__) : ffmpeg_##call(__VA_ARGS__))
#else
#define CALL(dispatch, call, ...) rkvdec_##call(__VA_ARGS__)
#endif

void wg_transform_destroy(wg_transform_t handle)
{
    struct dispatch *dispatch = get_dispatch(handle);

    CALL(dispatch, wg_transform_destroy, dispatch->inner);
    free(dispatch);
}

HRESULT wg_transform_push_data(wg_transform_t handle, struct wg_sample *sample)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_push_data, dispatch->inner, sample);
}

HRESULT wg_transform_read_data(wg_transform_t handle, struct wg_sample *sample)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_read_data, dispatch->inner, sample);
}

bool wg_transform_get_status(wg_transform_t handle, bool *accepts_input)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_get_status, dispatch->inner, accepts_input);
}

HRESULT wg_transform_get_output_type(wg_transform_t handle, IMFMediaType **media_type)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_get_output_type, dispatch->inner, media_type);
}

HRESULT wg_transform_set_output_type(wg_transform_t handle, IMFMediaType *media_type)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_set_output_type, dispatch->inner, media_type);
}

HRESULT wg_transform_drain(wg_transform_t handle)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_drain, dispatch->inner);
}

HRESULT wg_transform_flush(wg_transform_t handle)
{
    struct dispatch *dispatch = get_dispatch(handle);

    return CALL(dispatch, wg_transform_flush, dispatch->inner);
}

void wg_transform_notify_qos(wg_transform_t handle,
        bool underflow, double proportion, int64_t diff, uint64_t timestamp)
{
    struct dispatch *dispatch = get_dispatch(handle);

    CALL(dispatch, wg_transform_notify_qos, dispatch->inner, underflow, proportion, diff, timestamp);
}

HRESULT check_video_transform_support(const MFVIDEOFORMAT *input, const MFVIDEOFORMAT *output)
{
    HRESULT hr;

    if (SUCCEEDED(hr = rkvdec_check_video_transform_support(input, output)))
        return hr;
    return FFMPEG(check_video_transform_support(input, output));
}

HRESULT check_audio_transform_support(const WAVEFORMATEX *input, const WAVEFORMATEX *output)
{
    return FFMPEG(check_audio_transform_support(input, output));
}
