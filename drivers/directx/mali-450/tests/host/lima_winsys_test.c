/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the lima D3DKMT winsys ioctl emulation and VA allocator against a fake m450kmt
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drm-uapi/drm.h"
#include "drm-uapi/lima_drm.h"
#include "m450kmt.h"
#include "lima_d3dkmt_public.h"
#include "lima_d3dkmt_va.h"
#include "util/os_time.h"

#define FAKE_PP 2u

#ifdef __APPLE__
#include <time.h>

/* The macOS SDK maps timespec_get to this symbol, which its libc does not export for the vendored c11 shim. */
int
c23_timespec_get(struct timespec *ts, int base)
{
   (void)base;
   return clock_gettime(CLOCK_REALTIME, ts) ? 0 : base;
}
#endif

static unsigned fake_gp_submits;
static unsigned fake_pp_submits;
static M450KMT_MAP fake_maps[M450PACK_MAX_MAPPINGS];
static uint32_t fake_map_count;
static M450PACK_PP_JOB fake_pp;
static M450PACK_GP_JOB fake_gp;
static int fake_busy;
static uint32_t fake_next_alloc = 1;
static unsigned fake_live_bos;

M450KMT_STATUS
m450kmt_open(M450KMT_DEVICE **Device)
{
   *Device = (M450KMT_DEVICE *)(uintptr_t)1;
   return 0;
}

void
m450kmt_close(M450KMT_DEVICE *Device)
{
   (void)Device;
}

void
m450kmt_info(const M450KMT_DEVICE *Device, M450KMT_INFO *Info)
{
   (void)Device;
   memset(Info, 0, sizeof(*Info));
   Info->GpVersion = 0xC807;
   Info->PpVersion = 0xCF07;
   Info->PpCount = FAKE_PP;
}

M450KMT_STATUS
m450kmt_bo_create(M450KMT_DEVICE *Device, uint32_t Size, M450KMT_BO *Bo)
{
   (void)Device;
   Bo->hAllocation = fake_next_alloc++;
   Bo->Size = Size;
   Bo->CpuVa = NULL;
   fake_live_bos++;
   return 0;
}

static void *fake_rr;
static M450KMT_SURFACE fake_surface;
static int fake_has_surface;
static uint32_t fake_data_size;
static unsigned fake_adopted;

M450KMT_STATUS
m450kmt_open_umd(void *RuntimeAdapter, void *RuntimeDevice, const void *Callbacks, M450KMT_DEVICE **Device)
{
   (void)RuntimeAdapter;
   (void)RuntimeDevice;
   (void)Callbacks;
   *Device = (M450KMT_DEVICE *)(uintptr_t)2;
   return 0;
}

M450KMT_STATUS
m450kmt_bo_create_runtime(M450KMT_DEVICE *Device, void *RuntimeResource, const M450KMT_SURFACE *Surface,
                          uint32_t Size, const void *ResourceData, uint32_t ResourceDataSize, M450KMT_BO *Bo)
{
   (void)ResourceData;
   fake_rr = RuntimeResource;
   fake_has_surface = Surface != NULL;
   if (Surface)
      fake_surface = *Surface;
   fake_data_size = ResourceDataSize;
   m450kmt_bo_create(Device, Size, Bo);
   Bo->RuntimeResource = RuntimeResource;
   return 0;
}

M450KMT_STATUS
m450kmt_resource_parse(const void *Private, uint32_t PrivateSize, uint32_t *BoSize, const void **ResourceData,
                       uint32_t *ResourceDataSize)
{
   (void)Private;
   (void)PrivateSize;
   (void)BoSize;
   (void)ResourceData;
   (void)ResourceDataSize;
   return -1;
}

void *
m450kmt_context(const M450KMT_DEVICE *Device)
{
   return (void *)Device;
}

void
m450kmt_bo_set_runtime_resource(M450KMT_BO *Bo, void *RuntimeResource)
{
   Bo->RuntimeResource = RuntimeResource;
}

M450KMT_STATUS
m450kmt_bo_adopt_runtime(M450KMT_DEVICE *Device, void *RuntimeResource, uint32_t hAllocation, uint32_t Size,
                         M450KMT_BO *Bo)
{
   (void)Device;
   Bo->hAllocation = hAllocation;
   Bo->RuntimeResource = RuntimeResource;
   Bo->Size = Size;
   Bo->CpuVa = NULL;
   fake_live_bos++;
   fake_adopted++;
   return 0;
}

M450KMT_STATUS
m450kmt_bo_map(M450KMT_DEVICE *Device, M450KMT_BO *Bo, void **Cpu)
{
   (void)Device;
   Bo->CpuVa = calloc(1, Bo->Size);
   *Cpu = Bo->CpuVa;
   return Bo->CpuVa ? 0 : -1;
}

M450KMT_STATUS
m450kmt_bo_unmap(M450KMT_DEVICE *Device, M450KMT_BO *Bo)
{
   (void)Device;
   free(Bo->CpuVa);
   Bo->CpuVa = NULL;
   return 0;
}

M450KMT_STATUS
m450kmt_bo_destroy(M450KMT_DEVICE *Device, M450KMT_BO *Bo)
{
   (void)Device;
   assert(!Bo->CpuVa);
   fake_live_bos--;
   memset(Bo, 0, sizeof(*Bo));
   return 0;
}

M450KMT_STATUS
m450kmt_bo_wait(M450KMT_DEVICE *Device, M450KMT_BO *Bo, int Block)
{
   (void)Device;
   (void)Bo;
   (void)Block;
   return fake_busy ? M450KMT_STATUS_BUSY : 0;
}

M450KMT_STATUS
m450kmt_wait_idle(M450KMT_DEVICE *Device)
{
   (void)Device;
   return 0;
}

static M450KMT_STATUS
record(const M450KMT_MAP *Maps, uint32_t Count)
{
   memcpy(fake_maps, Maps, Count * sizeof(*Maps));
   fake_map_count = Count;
   return 0;
}

M450KMT_STATUS
m450kmt_submit_gp(M450KMT_DEVICE *Device, const M450PACK_GP_JOB *Job, const M450KMT_MAP *Maps, uint32_t Count,
                  const M450KMT_BO *Fence)
{
   (void)Device;
   assert(Fence);
   fake_gp = *Job;
   fake_gp_submits++;
   return record(Maps, Count);
}

M450KMT_STATUS
m450kmt_submit_pp(M450KMT_DEVICE *Device, const M450PACK_PP_JOB *Job, const M450KMT_MAP *Maps, uint32_t Count,
                  const M450KMT_BO *Fence)
{
   (void)Device;
   assert(Fence);
   fake_pp = *Job;
   fake_pp_submits++;
   return record(Maps, Count);
}

static void
test_va(void)
{
   struct lima_va_heap *heap = calloc(1, sizeof(*heap));
   uint32_t a, b, c;
   uint64_t total;

   lima_va_init(heap, 0x10000, 0x100000);
   total = lima_va_free_bytes(heap);
   assert(total == 0xF0000);

   a = lima_va_alloc(heap, 1);
   b = lima_va_alloc(heap, 0x2000);
   c = lima_va_alloc(heap, 0x1000);
   assert(a == 0x10000 && b == 0x11000 && c == 0x13000);
   assert(lima_va_alloc(heap, 0) == 0);
   assert(lima_va_alloc(heap, 0x200000) == 0);

   assert(lima_va_free(heap, b, 0x2000));
   assert(!lima_va_free(heap, b, 0x2000));
   assert(!lima_va_free(heap, b + 0x1000, 0x1000));
   assert(lima_va_alloc(heap, 0x1000) == b);
   assert(lima_va_free(heap, a, 1));
   assert(lima_va_free(heap, b, 0x1000));
   assert(lima_va_free(heap, c, 0x1000));
   assert(heap->count == 1 && lima_va_free_bytes(heap) == total);
   assert(lima_va_alloc(heap, (uint32_t)total) == 0x10000 && heap->count == 0);
   assert(lima_va_alloc(heap, 0x1000) == 0);
   free(heap);
}

static void
test_ioctl(void)
{
   int fd = lima_d3dkmt_open();
   struct drm_lima_get_param param = {0};
   struct drm_lima_ctx_create ctx = {0};
   struct drm_lima_gem_create create[3] = {{.size = 100}, {.size = 0x2000}, {.size = 0x1000, .flags = LIMA_BO_FLAG_HEAP}};
   struct drm_lima_gem_info info[3] = {0};
   struct drm_lima_gem_submit_bo bos[3];
   struct drm_lima_gp_frame gp = {{0x1000, 0x1010, 0x2000, 0x2020, 0x3000, 0x4000}};
   struct drm_lima_m450_pp_frame pp = {0};
   struct drm_lima_gem_submit submit = {0};
   struct drm_lima_gem_wait wait = {0};
   uint32_t out;
   int sync_fd, dup_fd;

   assert(fd >= 0);
   param.param = DRM_LIMA_PARAM_GPU_ID;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GET_PARAM, &param) && param.value == DRM_LIMA_PARAM_GPU_ID_MALI450);
   param.param = DRM_LIMA_PARAM_NUM_PP;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GET_PARAM, &param) && param.value == FAKE_PP);
   param.param = 99;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GET_PARAM, &param) < 0 && errno == EINVAL);
   assert(lima_d3dkmt_ioctl(fd + 1, DRM_IOCTL_LIMA_GET_PARAM, &param) < 0 && errno == EBADF);

   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_CTX_CREATE, &ctx) && ctx.id == 1);

   for (unsigned i = 0; i < 3; i++) {
      assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_CREATE, &create[i]));
      info[i].handle = create[i].handle;
      assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_INFO, &info[i]));
      assert(info[i].va >= 0x10000 && !(info[i].va & 0xFFF));
      bos[i].handle = create[i].handle;
      bos[i].flags = LIMA_SUBMIT_BO_READ | (i == 1 ? LIMA_SUBMIT_BO_WRITE : 0);
   }
   assert(create[0].size == 0x1000);
   assert(info[1].va == info[0].va + 0x1000);

   {
      uint32_t *cpu = lima_d3dkmt_bo_map(fd, create[0].handle);
      assert(cpu && lima_d3dkmt_bo_map(fd, create[0].handle) == cpu);
      cpu[0] = 1;
      lima_d3dkmt_bo_unmap(fd, create[0].handle);
      assert(lima_d3dkmt_bo_map(fd, 999) == NULL);
   }

   assert(!lima_d3dkmt_syncobj_create(fd, 1, &out));

   submit.ctx = ctx.id;
   submit.pipe = LIMA_PIPE_GP;
   submit.nr_bos = 3;
   submit.frame_size = sizeof(gp);
   submit.bos = (uintptr_t)bos;
   submit.frame = (uintptr_t)&gp;
   submit.out_sync = out;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit));
   assert(fake_gp_submits == 1 && fake_map_count == 3);
   assert(fake_gp.RunVs && fake_gp.RunPlbu && fake_gp.Regs[M450PACK_GP_HEAP_END] == 0x4000);
   assert(fake_maps[1].GpuVa == info[1].va && (fake_maps[1].Flags & M450PACK_MAP_WRITE));
   assert(fake_maps[0].Size == 0x1000 && (fake_maps[0].Flags & M450PACK_MAP_READ));

   gp.frame[1] = gp.frame[0];
   gp.frame[3] = gp.frame[2];
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) && fake_gp_submits == 1);

   submit.in_sync[0] = 999;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == ENOENT);
   submit.in_sync[0] = out;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit));
   submit.in_sync[0] = 0;

   submit.frame_size = sizeof(gp) - 4;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == EINVAL);
   submit.frame_size = sizeof(gp);
   submit.ctx = 7;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == ENOENT);
   submit.ctx = ctx.id;
   bos[2].handle = bos[0].handle;
   gp.frame[3] = gp.frame[2] + 4;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == EINVAL);
   bos[2].handle = create[2].handle;
   submit.nr_bos = M450PACK_MAX_MAPPINGS + 1;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == ENOSPC);
   submit.nr_bos = 3;

   pp.num_pp = FAKE_PP;
   pp.frame[0] = 0x1234;
   pp.wb[12] = 0x77;
   pp.plbu_array_address[1] = 0x5000;
   pp.fragment_stack_address[1] = 0x6000;
   submit.pipe = LIMA_PIPE_PP;
   submit.frame = (uintptr_t)&pp;
   submit.frame_size = sizeof(pp);
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit));
   assert(fake_pp_submits == 1 && fake_pp.PpCount == FAKE_PP && fake_pp.Frame[0] == 0x1234);
   assert(fake_pp.Wb[1][0] == 0x77 && fake_pp.PlbuArray[1] == 0x5000 && fake_pp.Stack[1] == 0x6000);

   pp.use_dlbu = 1;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == ENOSYS);
   pp.use_dlbu = 0;
   pp.num_pp = FAKE_PP + 1;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit) < 0 && errno == EINVAL);
   pp.num_pp = FAKE_PP;
   assert(fake_pp_submits == 1);

   /* GEM_WAIT: a read wait covers writers only; a write wait covers every access. */
   fake_busy = 1;
   wait.handle = create[1].handle;
   wait.op = LIMA_GEM_WAIT_READ;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_WAIT, &wait) < 0 && errno == EBUSY);
   wait.timeout_ns = os_time_get_nano() + 2000000;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_WAIT, &wait) < 0 && errno == ETIMEDOUT);
   wait.handle = create[2].handle;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_WAIT, &wait));
   wait.op = LIMA_GEM_WAIT_WRITE;
   wait.timeout_ns = 0;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_WAIT, &wait) < 0 && errno == EBUSY);
   fake_busy = 0;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_WAIT, &wait));
   wait.op = 0;
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_WAIT, &wait) < 0 && errno == EINVAL);

   /* Syncobjs and sync files. */
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_SUBMIT, &submit));
   fake_busy = 1;
   assert(lima_d3dkmt_syncobj_wait(fd, &out, 1, 0, 0, NULL) == -ETIME);
   assert(!lima_d3dkmt_syncobj_export_sync_file(fd, out, &sync_fd));
   dup_fd = lima_d3dkmt_sync_dup(sync_fd);
   assert(dup_fd >= 0 && dup_fd != sync_fd);
   assert(lima_d3dkmt_sync_wait(sync_fd, 0) < 0 && errno == ETIME);
   assert(lima_d3dkmt_sync_wait(sync_fd, 1) < 0 && errno == ETIME);
   fake_busy = 0;
   assert(!lima_d3dkmt_sync_wait(dup_fd, -1));
   assert(!lima_d3dkmt_syncobj_wait(fd, &out, 1, INT64_MAX, 0, NULL));
   {
      int acc = -1;
      assert(!lima_d3dkmt_sync_accumulate("t", &acc, sync_fd) && acc >= 0);
      assert(!lima_d3dkmt_sync_accumulate("t", &acc, dup_fd));
      lima_d3dkmt_sync_close(acc);
   }
   lima_d3dkmt_sync_close(dup_fd);
   assert(lima_d3dkmt_sync_wait(dup_fd, 0) < 0 && errno == EINVAL);
   {
      uint32_t second;
      assert(!lima_d3dkmt_syncobj_create(fd, 1, &second));
      assert(!lima_d3dkmt_syncobj_import_sync_file(fd, second, sync_fd));
      assert(!lima_d3dkmt_syncobj_wait(fd, &second, 1, INT64_MAX, 0, NULL));
      assert(!lima_d3dkmt_syncobj_destroy(fd, second));
      assert(lima_d3dkmt_syncobj_destroy(fd, second) == -ENOENT);
   }
   lima_d3dkmt_sync_close(sync_fd);
   assert(!lima_d3dkmt_syncobj_destroy(fd, out));

   /* GEM_CLOSE returns the VA to the heap. */
   {
      struct drm_gem_close close_req = {.handle = create[0].handle};
      struct drm_lima_gem_create again = {.size = 0x1000};
      struct drm_lima_gem_info again_info = {0};

      assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close_req));
      assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close_req) < 0 && errno == ENOENT);
      assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_CREATE, &again));
      again_info.handle = again.handle;
      assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_INFO, &again_info) && again_info.va == info[0].va);
   }

   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_CTX_FREE, &(struct drm_lima_ctx_free){.id = ctx.id}));
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_CTX_FREE, &(struct drm_lima_ctx_free){.id = ctx.id}) < 0);

   lima_d3dkmt_close(fd);
   assert(fake_live_bos == 0);
}

static void
test_runtime(void)
{
   int rr0, rr1, rr2;
   int fd = lima_d3dkmt_open_umd(NULL, NULL, NULL);
   int plain = lima_d3dkmt_open();
   struct lima_d3dkmt_surface surface = {.width = 64, .height = 32, .pitch = 256, .bits_per_pixel = 32,
                                         .d3d_format = 21, .primary = 1, .vidpn_source_id = 0};
   struct drm_lima_gem_create create = {.size = 0x2000};
   struct drm_lima_gem_create other = {.size = 0x1000};
   struct drm_gem_open open_req = {.name = 7};
   struct drm_lima_gem_info info = {0};
   uint32_t data = 0xabcd;
   void *rebind[1];

   assert(fd >= 0 && plain >= 0);
   assert(lima_d3dkmt_runtime_context(fd) == (void *)(uintptr_t)2);
   assert(!lima_d3dkmt_runtime_context(plain));
   assert(!lima_d3dkmt_runtime_begin(plain, &rr0, NULL));
   assert(!lima_d3dkmt_runtime_begin(fd, NULL, NULL));

   /* The window binds exactly one GEM_CREATE to the runtime resource. */
   assert(lima_d3dkmt_runtime_begin(fd, &rr0, &surface));
   assert(!lima_d3dkmt_runtime_begin(fd, &rr1, NULL));
   assert(lima_d3dkmt_runtime_set_data(fd, &data, sizeof(data)));
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_CREATE, &create));
   assert(fake_rr == &rr0 && fake_has_surface && fake_surface.Pitch == 256 && fake_surface.Primary == 1);
   assert(fake_data_size == sizeof(data));
   fake_rr = NULL;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_CREATE, &other));
   assert(!fake_rr);
   assert(lima_d3dkmt_runtime_end(fd));
   assert(lima_d3dkmt_bo_allocation(fd, create.handle) != 0);
   assert(!lima_d3dkmt_bo_allocation(fd, 999));

   /* An unconsumed window reports failure. */
   assert(lima_d3dkmt_runtime_begin(fd, &rr1, NULL));
   assert(!lima_d3dkmt_runtime_end(fd));

   /* GEM_OPEN only succeeds inside an open window. */
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_GEM_OPEN, &open_req) < 0 && errno == ENOENT);
   assert(!lima_d3dkmt_runtime_open_begin(fd, &rr2, 0, 0x1000));
   assert(lima_d3dkmt_runtime_open_begin(fd, &rr2, 0x55, 0x1800));
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_GEM_OPEN, &(struct drm_gem_open){.name = 0}) < 0);
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_GEM_OPEN, &open_req));
   assert(lima_d3dkmt_ioctl(fd, DRM_IOCTL_GEM_OPEN, &(struct drm_gem_open){.name = 7}) < 0);
   assert(lima_d3dkmt_runtime_end(fd));
   assert(fake_adopted == 1 && open_req.size == 0x1800);
   assert(lima_d3dkmt_bo_allocation(fd, open_req.handle) == 0x55);
   info.handle = open_req.handle;
   assert(!lima_d3dkmt_ioctl(fd, DRM_IOCTL_LIMA_GEM_INFO, &info) && info.va);

   rebind[0] = &rr1;
   assert(lima_d3dkmt_rebind(fd, &open_req.handle, rebind, 1));
   assert(!lima_d3dkmt_rebind(fd, &(uint32_t){999}, rebind, 1));

   lima_d3dkmt_close(plain);
   lima_d3dkmt_close(fd);
   assert(fake_live_bos == 0);
}

int
main(void)
{
   test_va();
   test_ioctl();
   test_runtime();
   puts("lima_d3dkmt_test: OK");
   return 0;
}
