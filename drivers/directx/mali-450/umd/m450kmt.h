/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     D3DKMT wrapper that gives a Mesa lima winsys buffers, GPU VA windows and GP/PP job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef _LIBERNT_M450KMT_H_
#define _LIBERNT_M450KMT_H_

#include <stdint.h>
#include "m450_pack.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t M450KMT_STATUS;
#define M450KMT_OK(Status)      ((Status) >= 0)
#define M450KMT_STATUS_BUSY     ((M450KMT_STATUS)-1071775486) /* STATUS_GRAPHICS_ALLOCATION_BUSY */
#define M450KMT_RESOURCE_DATA_MAX 64

typedef struct _M450KMT_DEVICE M450KMT_DEVICE;

typedef struct _M450KMT_INFO
{
    uint32_t GpVersion;
    uint32_t PpVersion;
    uint32_t PpCount;
    uint32_t L2Size;
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t ScreenPitch;
} M450KMT_INFO;

typedef struct _M450KMT_BO
{
    uint32_t hAllocation;
    uint32_t hResource;
    void *RuntimeResource;
    uint32_t Size;
    void *CpuVa;
} M450KMT_BO;

typedef struct _M450KMT_MAP
{
    const M450KMT_BO *Bo;
    uint32_t Flags;
    uint64_t GpuVa;
    uint64_t Offset;
    uint64_t Size;
} M450KMT_MAP;

M450KMT_STATUS m450kmt_open(M450KMT_DEVICE **DeviceOut);
/*
 * Runtime mode for a D3D9 user-mode driver: every kernel call goes through the D3DDDI_DEVICECALLBACKS the runtime
 * handed over at CreateDevice (allocate, lock, render, create context, escape), not through D3DKMT.
 * Callbacks points at a D3DDDI_DEVICECALLBACKS and is copied.
 */
M450KMT_STATUS m450kmt_open_umd(void *RuntimeAdapter, void *RuntimeDevice, const void *Callbacks, M450KMT_DEVICE **DeviceOut);
void m450kmt_close(M450KMT_DEVICE *Device);
void m450kmt_info(const M450KMT_DEVICE *Device, M450KMT_INFO *InfoOut);

M450KMT_STATUS m450kmt_bo_create(M450KMT_DEVICE *Device, uint32_t Size, M450KMT_BO *Bo);
/* A linear 2D surface the miniport can present or copy; D3dFormat is a D3DDDIFORMAT. */
typedef struct _M450KMT_SURFACE
{
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t BitsPerPixel;
    uint32_t D3dFormat;
    int Primary;
    uint32_t VidPnSourceId;
} M450KMT_SURFACE;

/*
 * Runtime mode only. Creates the single allocation of a runtime resource; destroying the BO releases the whole
 * runtime resource. A NULL Surface makes a plain Size-byte buffer; otherwise Pitch * Height must not exceed Size.
 */
M450KMT_STATUS m450kmt_bo_create_runtime(
    M450KMT_DEVICE *Device,
    void *RuntimeResource,
    const M450KMT_SURFACE *Surface,
    uint32_t Size,
    const void *ResourceData,
    uint32_t ResourceDataSize,
    M450KMT_BO *Bo);
/* Reads the resource private data written by m450kmt_bo_create_runtime (BO size and creator data). */
M450KMT_STATUS m450kmt_resource_parse(
    const void *Private,
    uint32_t PrivateSize,
    uint32_t *BoSize,
    const void **ResourceData,
    uint32_t *ResourceDataSize);
/* Runtime mode: the runtime context handle the present callback needs. */
void *m450kmt_context(const M450KMT_DEVICE *Device);
/* Runtime mode: moves a BO under another runtime resource after RotateResourceIdentities. */
void m450kmt_bo_set_runtime_resource(M450KMT_BO *Bo, void *RuntimeResource);
/* Runtime mode only. Wraps the allocation the runtime opened for a shared resource. */
M450KMT_STATUS m450kmt_bo_adopt_runtime(
    M450KMT_DEVICE *Device,
    void *RuntimeResource,
    uint32_t hAllocation,
    uint32_t Size,
    M450KMT_BO *Bo);
M450KMT_STATUS m450kmt_bo_map(M450KMT_DEVICE *Device, M450KMT_BO *Bo, void **CpuVaOut);
M450KMT_STATUS m450kmt_bo_unmap(M450KMT_DEVICE *Device, M450KMT_BO *Bo);
M450KMT_STATUS m450kmt_bo_destroy(M450KMT_DEVICE *Device, M450KMT_BO *Bo);

/*
 * GP and PP jobs run one at a time in submission order; the caller orders a GP job before the PP job that
 * consumes its tile lists. Fence, when given, joins the allocation list so m450kmt_bo_wait() waits for it.
 */
M450KMT_STATUS m450kmt_submit_gp(M450KMT_DEVICE *Device, const M450PACK_GP_JOB *Job, const M450KMT_MAP *Maps, uint32_t MapCount, const M450KMT_BO *Fence);
M450KMT_STATUS m450kmt_submit_pp(M450KMT_DEVICE *Device, const M450PACK_PP_JOB *Job, const M450KMT_MAP *Maps, uint32_t MapCount, const M450KMT_BO *Fence);

/* Returns M450KMT_STATUS_BUSY instead of blocking when Block is zero and a submission still uses the BO. */
M450KMT_STATUS m450kmt_bo_wait(M450KMT_DEVICE *Device, M450KMT_BO *Bo, int Block);

/* Returns once every earlier submission has retired. Do not call while the device sync buffer is mapped. */
M450KMT_STATUS m450kmt_wait_idle(M450KMT_DEVICE *Device);

#ifdef __cplusplus
}
#endif

#endif
