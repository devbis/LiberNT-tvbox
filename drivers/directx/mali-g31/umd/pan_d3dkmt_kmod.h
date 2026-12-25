/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mesa pan_kmod backend that drives the Mali-G31 WDDM miniport through D3DKMT
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "kmod/pan_kmod.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PAN_D3DKMT_SUBMIT_FRAGMENT  0x1u

struct pan_kmod_dev *pan_d3dkmt_kmod_dev_create(const struct pan_kmod_allocator *allocator);

/* A linear 2D surface the miniport can present; d3d_format is a D3DDDIFORMAT. */
struct pan_d3dkmt_surface
{
   uint32_t width;
   uint32_t height;
   uint32_t pitch;
   uint32_t bits_per_pixel;
   uint32_t d3d_format;
   bool primary;
   uint32_t vidpn_source_id;
};

/* D3D10 user-mode driver variant: kernel access goes through the runtime's D3DDDI_DEVICECALLBACKS. */
struct pan_kmod_dev *pan_d3dkmt_kmod_dev_create_umd(void *adapter, void *device, const void *callbacks);

/*
 * The next BO allocated between begin and end becomes the single allocation of runtime_resource; a NULL surface
 * makes it a plain buffer. end() returns whether a BO consumed it. begin fails if another call is in flight.
 */
bool pan_d3dkmt_kmod_runtime_begin(struct pan_kmod_dev *dev, void *runtime_resource,
                                   const struct pan_d3dkmt_surface *surface);
/* Attaches resource-level data (at most 64 bytes) that OpenResource in another process reads back. */
bool pan_d3dkmt_kmod_runtime_set_data(struct pan_kmod_dev *dev, const void *data, uint32_t size);
/* Same window for an import: the next share import (any fd value) adopts the allocation the runtime opened. */
bool pan_d3dkmt_kmod_runtime_open_begin(struct pan_kmod_dev *dev, void *runtime_resource, uint32_t allocation,
                                        uint32_t size);
bool pan_d3dkmt_kmod_runtime_end(struct pan_kmod_dev *dev);

/*
 * Non-runtime mode: the next BO allocated after share_begin becomes a shared render target another adapter's compositor
 * (DWM) can open; finish the window with pan_d3dkmt_kmod_runtime_end(). blob is at most 64 bytes of resource-level data.
 */
bool pan_d3dkmt_kmod_share_begin(struct pan_kmod_dev *dev, uint32_t width, uint32_t height, const void *blob,
                                 uint32_t blob_size);
/* The D3DKMT global share of a BO created through share_begin, or 0. */
uint32_t pan_d3dkmt_kmod_bo_global_share(struct pan_kmod_bo *bo);
/* LUID of the adapter the device is open on. */
bool pan_d3dkmt_kmod_adapter_luid(struct pan_kmod_dev *dev, uint32_t *low, int32_t *high);

/* Kernel allocation handle backing a BO. */
uint32_t pan_d3dkmt_kmod_bo_allocation(struct pan_kmod_bo *bo);

/* After a resource identity rotation: bos[i] now belongs to runtime_resources[i]. */
bool pan_d3dkmt_kmod_rebind(struct pan_kmod_dev *dev, struct pan_kmod_bo *const *bos, void *const *runtime_resources,
                            unsigned count);

/* Runtime context handle for the DXGI present callback. */
void *pan_d3dkmt_kmod_present_context(struct pan_kmod_dev *dev);

/* Runs a job chain against the listed BO handles; returns 0 or a negative errno. seq_out names the job for wait_seq. */
int pan_d3dkmt_kmod_submit(struct pan_kmod_dev *dev, uint64_t job_chain, const uint32_t *bo_handles,
                           uint32_t bo_count, uint32_t flags, uint64_t *seq_out);

/* Returns 0 once job seq has retired, ETIMEDOUT while it has not and timeout_ns is 0, or another errno. */
int pan_d3dkmt_kmod_wait_seq(struct pan_kmod_dev *dev, uint64_t seq, int64_t timeout_ns);

/* CPU pointer of the BO contents; stays valid until the BO is freed. */
void *pan_d3dkmt_kmod_bo_cpu(struct pan_kmod_bo *bo);

/* Blocks until every submitted job chain has retired. */
int pan_d3dkmt_kmod_wait_idle(struct pan_kmod_dev *dev);

#ifdef __cplusplus
}
#endif
