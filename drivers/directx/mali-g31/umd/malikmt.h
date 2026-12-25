/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     D3DKMT wrapper that gives a Mesa panfrost winsys buffers, GPU VA windows and job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef _LIBERNT_MALIKMT_H_
#define _LIBERNT_MALIKMT_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MALIKMT_MAX_MAPPINGS    128u
#define MALIKMT_MAP_READ        0x1u
#define MALIKMT_MAP_WRITE       0x2u
#define MALIKMT_MAP_EXECUTE     0x4u

typedef int32_t MALIKMT_STATUS;
#define MALIKMT_OK(Status)      ((Status) >= 0)
#define MALIKMT_STATUS_BUSY     ((MALIKMT_STATUS)-1071775486) /* STATUS_GRAPHICS_ALLOCATION_BUSY */

#define MALIKMT_RESOURCE_DATA_MAX 64

typedef struct _MALIKMT_DEVICE MALIKMT_DEVICE;

typedef struct _MALIKMT_INFO
{
    uint32_t GpuId;
    uint32_t L2Features;
    uint32_t CoreFeatures;
    uint32_t TilerFeatures;
    uint32_t MemFeatures;
    uint32_t MmuFeatures;
    uint32_t AsPresent;
    uint32_t JsPresent;
    uint32_t ThreadMaxThreads;
    uint32_t ThreadFeatures;
    uint32_t ThreadMaxWorkgroup;
    uint32_t ThreadMaxBarrier;
    uint32_t TextureFeatures[4];
    uint32_t AfbcFeatures;
    uint32_t ShaderPresent;
    uint32_t TilerPresent;
    uint32_t L2Present;
} MALIKMT_INFO;

typedef struct _MALIKMT_BO
{
    uint32_t hAllocation;
    uint32_t hResource;
    uint32_t Size;
    void *CpuVa;
    void *RuntimeResource;
} MALIKMT_BO;

typedef struct _MALIKMT_MAP
{
    const MALIKMT_BO *Bo;
    uint32_t Flags;
    uint64_t GpuVa;
    uint64_t Offset;
    uint64_t Size;
} MALIKMT_MAP;

MALIKMT_STATUS malikmt_open(MALIKMT_DEVICE **DeviceOut);
/*
 * Runtime mode for a D3D10 user-mode driver: every kernel call goes through the D3DDDI_DEVICECALLBACKS the runtime
 * handed over at CreateDevice (legacy set: allocate, lock, render, create context, escape), not through D3DKMT.
 * Callbacks points at a D3DDDI_DEVICECALLBACKS and is copied; the shared-BO calls are not available in this mode.
 */
MALIKMT_STATUS malikmt_open_umd(void *RuntimeAdapter, void *RuntimeDevice, const void *Callbacks, MALIKMT_DEVICE **DeviceOut);
void malikmt_close(MALIKMT_DEVICE *Device);
void malikmt_info(const MALIKMT_DEVICE *Device, MALIKMT_INFO *InfoOut);

MALIKMT_STATUS malikmt_bo_create(MALIKMT_DEVICE *Device, uint32_t Size, MALIKMT_BO *Bo);
/* The CPU view is write combined: slow to read, and the miniport does not clean caches for it around jobs. */
MALIKMT_STATUS malikmt_bo_create_uncached(MALIKMT_DEVICE *Device, uint32_t Size, MALIKMT_BO *Bo);
/* A shared BO is a resource of its own; Share names it to other processes for malikmt_bo_open_shared(). */
MALIKMT_STATUS malikmt_bo_create_shared(MALIKMT_DEVICE *Device, uint32_t Size, MALIKMT_BO *Bo, uint32_t *Share);
MALIKMT_STATUS malikmt_bo_open_shared(MALIKMT_DEVICE *Device, uint32_t Share, MALIKMT_BO *Bo);
/*
 * Non-runtime mode. A shared 2D render target another adapter's compositor can open: ResourceData (at most 64 bytes) is
 * what the D3D10 OpenResource of the owning UMD reads back, Width/Height go into the DWM surface descriptor.
 */
MALIKMT_STATUS malikmt_bo_create_dwm_shared(
    MALIKMT_DEVICE *Device,
    uint32_t Size,
    uint32_t Width,
    uint32_t Height,
    const void *ResourceData,
    uint32_t ResourceDataSize,
    MALIKMT_BO *Bo,
    uint32_t *Share);
/* The LUID of the adapter the device is open on, as a low/high pair; FALSE when it is not known. */
int malikmt_adapter_luid(const MALIKMT_DEVICE *Device, uint32_t *LowPart, int32_t *HighPart);
/* A linear 2D surface the miniport can present or copy; D3dFormat is a D3DDDIFORMAT. */
typedef struct _MALIKMT_SURFACE
{
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t BitsPerPixel;
    uint32_t D3dFormat;
    int Primary;
    uint32_t VidPnSourceId;
} MALIKMT_SURFACE;

/*
 * Runtime mode only. Creates the single allocation of a runtime resource; destroying the BO releases the whole
 * runtime resource. A NULL Surface makes a plain Size-byte buffer; otherwise Pitch * Height must not exceed Size.
 */
MALIKMT_STATUS malikmt_bo_create_runtime(
    MALIKMT_DEVICE *Device,
    void *RuntimeResource,
    const MALIKMT_SURFACE *Surface,
    uint32_t Size,
    const void *ResourceData,
    uint32_t ResourceDataSize,
    MALIKMT_BO *Bo);
/*
 * Reads the resource-level private data the runtime hands to OpenResource: the creator's ResourceData and the BO
 * size. Fails when the blob was not written by malikmt_bo_create_runtime.
 */
MALIKMT_STATUS malikmt_resource_parse(
    const void *Private,
    uint32_t PrivateSize,
    uint32_t *BoSize,
    const void **ResourceData,
    uint32_t *ResourceDataSize);
/* Runtime mode: the runtime context handle the DXGI present callback needs. */
void *malikmt_context(const MALIKMT_DEVICE *Device);
/* Runtime mode: moves a BO under another runtime resource after RotateResourceIdentities. */
void malikmt_bo_set_runtime_resource(MALIKMT_BO *Bo, void *RuntimeResource);
/* Runtime mode only. Wraps the allocation the runtime opened for a shared resource. */
MALIKMT_STATUS malikmt_bo_adopt_runtime(
    MALIKMT_DEVICE *Device,
    void *RuntimeResource,
    uint32_t hAllocation,
    uint32_t Size,
    MALIKMT_BO *Bo);
MALIKMT_STATUS malikmt_bo_map(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo, void **CpuVaOut);
MALIKMT_STATUS malikmt_bo_unmap(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo);
MALIKMT_STATUS malikmt_bo_destroy(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo);

/*
 * Maps the windows into a private GPU address space and runs the job chain; completes in submission order.
 * Fence, when given, joins the allocation list so malikmt_bo_wait() on it waits for this and earlier users of it.
 */
MALIKMT_STATUS malikmt_submit(
    MALIKMT_DEVICE *Device,
    uint32_t JobSlot,
    uint64_t JobChain,
    const MALIKMT_MAP *Maps,
    uint32_t MapCount,
    const MALIKMT_BO *Fence);

/* Returns MALIKMT_STATUS_BUSY instead of blocking when Block is zero and a submission still uses the BO. */
MALIKMT_STATUS malikmt_bo_wait(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo, int Block);

/* Returns once every earlier submission has retired. Do not call while the device sync buffer is mapped. */
MALIKMT_STATUS malikmt_wait_idle(MALIKMT_DEVICE *Device);

/* Hardware counter session; one at a time per adapter. A dump fills Out with 64 32-bit counters per block (job manager, tiler, L2 slices, shader cores) for the chosen counter set. */
MALIKMT_STATUS malikmt_perf_start(MALIKMT_DEVICE *Device, uint32_t SetSel);
/* Masks: job manager, shader, tiler, L2/MMU enable bits */
MALIKMT_STATUS malikmt_perf_start_masked(MALIKMT_DEVICE *Device, uint32_t SetSel, const uint32_t Masks[4]);
MALIKMT_STATUS malikmt_perf_dump(MALIKMT_DEVICE *Device, void *Out, uint32_t Capacity, uint32_t *Written);
MALIKMT_STATUS malikmt_perf_stop(MALIKMT_DEVICE *Device);

#ifdef __cplusplus
}
#endif

#endif
