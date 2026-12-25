/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mesa pan_kmod backend that drives the Mali-G31 WDDM miniport through D3DKMT
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "kmod/pan_kmod_backend.h"
#include "pan_d3dkmt_kmod.h"
#include "malikmt.h"
#include "pan_d3dkmt_pending.h"
#include "pan_d3dkmt_va.h"
#include "util/os_memory.h"
#include "util/os_time.h"

#define D3D_PAGE_SIZE           0x1000ull
#define D3D_ARENA_SIZE          (8ull << 20)
#define D3D_DEDICATED_MIN       (1ull << 20)
#define D3D_DEAD_PAGES_MAX      (uint32_t)(D3D_ARENA_SIZE / D3D_PAGE_SIZE)
#define D3D_VA_LOW_BASE         0x01000000ull
#define D3D_VA_HW_LIMIT         (1ull << 39)
#define D3D_SLOT_FRAGMENT       0u
#define D3D_SLOT_VERTEX_TILER   1u
#define D3D_FENCE_SLOTS         16u
#define D3D_FENCE_BYTES         4096u

struct d3d_arena
{
   struct d3d_arena *next;
   MALIKMT_BO bo;
   uint64_t va;
   uint32_t pages;
   uint32_t used;
   uint32_t epoch;
   uint32_t share;
   uint32_t refs;
   uint64_t last_seq;
   uint8_t *page_used;
   bool exec;
   bool cached;
   bool dedicated;
};

struct d3d_kmod_dev
{
   struct pan_kmod_dev base;
   MALIKMT_DEVICE *kmt;
   bool runtime;
   struct d3d_pending pending;
   DWORD share_thread; /* Non-runtime mode: only this thread's allocations may consume a pending share window. */
   simple_mtx_t lock;
   struct d3d_arena *arenas;
   struct d3d_kmod_bo *dead; /* Freed BOs whose pages a queued job still uses. */
   uint32_t dead_pages;
   struct d3d_va_set va;
   uint32_t next_handle;
   uint32_t epoch;
   uint64_t submitted;
   uint64_t retired;
   MALIKMT_BO fences[D3D_FENCE_SLOTS];
   struct pan_kmod_vm vm;
};

struct d3d_kmod_bo
{
   struct pan_kmod_bo base;
   struct d3d_arena *arena;
   uint32_t first_page;
   uint64_t last_seq;
   struct d3d_kmod_bo *next_dead;
};

static inline struct d3d_kmod_dev *
to_d3d_dev(const struct pan_kmod_dev *dev)
{
   return container_of(dev, struct d3d_kmod_dev, base);
}

static inline struct d3d_kmod_bo *
to_d3d_bo(const struct pan_kmod_bo *bo)
{
   return container_of(bo, struct d3d_kmod_bo, base);
}

/* The last job that uses the BO. Imports of one share are several BOs over one dedicated arena. */
static inline uint64_t *
d3d_bo_last_seq(struct d3d_kmod_bo *bo)
{
   return bo->arena->dedicated ? &bo->arena->last_seq : &bo->last_seq;
}

static void
d3d_arena_destroy(struct d3d_kmod_dev *dev, struct d3d_arena *arena)
{
   (void)malikmt_bo_destroy(dev->kmt, &arena->bo);
   (void)d3d_va_insert(&dev->va, arena->va, (uint64_t)arena->pages * D3D_PAGE_SIZE);
   free(arena->page_used);
   free(arena);
}

static bool d3d_kmod_bo_wait(struct pan_kmod_bo *bo, int64_t timeout_ns, bool for_read_only_access);

static void
d3d_bo_release_pages(struct d3d_kmod_bo *bo)
{
   uint32_t pages = (uint32_t)(bo->base.size / D3D_PAGE_SIZE);

   assert(bo->arena->used >= pages);
   assert(bo->first_page + pages <= bo->arena->pages);
   memset(bo->arena->page_used + bo->first_page, 0, pages);
   bo->arena->used -= pages;
}

/* Returns the pages of the dead BOs whose last job is not newer than seq. The caller holds the lock. */
static void
d3d_reap_dead(struct d3d_kmod_dev *dev, uint64_t seq)
{
   struct d3d_kmod_bo **link = &dev->dead;

   while (*link) {
      struct d3d_kmod_bo *bo = *link;

      if (bo->last_seq > seq) {
         link = &bo->next_dead;
         continue;
      }
      *link = bo->next_dead;
      dev->dead_pages -= (uint32_t)(bo->base.size / D3D_PAGE_SIZE);
      d3d_bo_release_pages(bo);
      pan_kmod_dev_free(&dev->base, bo);
   }
}

/* Leaves a freed BO to the queued jobs that use it. Waits only when such BOs hold too much memory. */
static void
d3d_bo_bury(struct d3d_kmod_dev *dev, struct d3d_kmod_bo *bo)
{
   assert(!bo->arena->dedicated);

   simple_mtx_lock(&dev->lock);
   bo->next_dead = dev->dead;
   dev->dead = bo;
   dev->dead_pages += (uint32_t)(bo->base.size / D3D_PAGE_SIZE);
   d3d_reap_dead(dev, dev->retired);

   while (dev->dead_pages > D3D_DEAD_PAGES_MAX) {
      uint64_t oldest = dev->dead->last_seq;

      for (struct d3d_kmod_bo *it = dev->dead; it; it = it->next_dead)
         oldest = MIN2(oldest, it->last_seq);
      simple_mtx_unlock(&dev->lock);
      (void)pan_d3dkmt_kmod_wait_seq(&dev->base, oldest, INT64_MAX);
      simple_mtx_lock(&dev->lock);
      d3d_reap_dead(dev, oldest);
   }
   simple_mtx_unlock(&dev->lock);
}

static inline bool
d3d_share_window_mine(const struct d3d_kmod_dev *dev)
{
   return !dev->runtime && d3d_pending_wants_create(&dev->pending) && dev->share_thread == GetCurrentThreadId();
}

static struct d3d_arena *
d3d_arena_create(struct d3d_kmod_dev *dev, uint64_t size, bool exec, bool cached, bool dedicated, bool shared)
{
   const struct d3d_pending *pending = &dev->pending;
   bool runtime_resource = dev->runtime && d3d_pending_wants_create(pending);
   bool dwm_share = d3d_share_window_mine(dev);

   struct d3d_arena *arena = calloc(1, sizeof(*arena));
   if (!arena)
      return NULL;

   arena->pages = (uint32_t)(size / D3D_PAGE_SIZE);
   arena->page_used = calloc(arena->pages, 1);
   if (!arena->page_used)
      goto fail_free;

   if (!d3d_va_alloc(&dev->va, size, exec, &arena->va)) {
      mesa_loge("out of GPU virtual address space");
      goto fail_free;
   }

   if (runtime_resource) {
      MALIKMT_SURFACE surface = {
         .Width = pending->width,
         .Height = pending->height,
         .Pitch = pending->pitch,
         .BitsPerPixel = pending->bits_per_pixel,
         .D3dFormat = pending->d3d_format,
         .Primary = pending->primary,
         .VidPnSourceId = pending->vidpn_source_id,
      };

      if (!MALIKMT_OK(malikmt_bo_create_runtime(dev->kmt, pending->runtime_resource,
                                                pending->has_surface ? &surface : NULL, (uint32_t)size,
                                                pending->blob_size ? pending->blob : NULL, pending->blob_size,
                                                &arena->bo)))
         goto fail_va;
      d3d_pending_consume(&dev->pending);
   } else if (dwm_share) {
      if (!pending->blob_size ||
          !MALIKMT_OK(malikmt_bo_create_dwm_shared(dev->kmt, (uint32_t)size, pending->width, pending->height,
                                                   pending->blob, pending->blob_size, &arena->bo, &arena->share)))
         goto fail_va;
      d3d_pending_consume(&dev->pending);
   } else if (shared && !dev->runtime) {
      if (!MALIKMT_OK(malikmt_bo_create_shared(dev->kmt, (uint32_t)size, &arena->bo, &arena->share)))
         goto fail_va;
   } else if (!MALIKMT_OK(cached ? malikmt_bo_create(dev->kmt, (uint32_t)size, &arena->bo)
                                 : malikmt_bo_create_uncached(dev->kmt, (uint32_t)size, &arena->bo))) {
      goto fail_va;
   }

   void *cpu;
   if (!MALIKMT_OK(malikmt_bo_map(dev->kmt, &arena->bo, &cpu))) {
      (void)malikmt_bo_destroy(dev->kmt, &arena->bo);
      goto fail_va;
   }

   arena->exec = exec;
   arena->cached = cached;
   arena->dedicated = dedicated;
   arena->refs = 1;
   arena->next = dev->arenas;
   dev->arenas = arena;
   return arena;

fail_va:
   (void)d3d_va_insert(&dev->va, arena->va, size);
fail_free:
   free(arena->page_used);
   free(arena);
   return NULL;
}

static struct d3d_arena *
d3d_arena_import(struct d3d_kmod_dev *dev, uint32_t share)
{
   struct d3d_arena *arena = calloc(1, sizeof(*arena));
   void *cpu;

   if (!arena)
      return NULL;

   if (dev->runtime) {
      if (!d3d_pending_wants_open(&dev->pending) ||
          !MALIKMT_OK(malikmt_bo_adopt_runtime(dev->kmt, dev->pending.runtime_resource, dev->pending.allocation,
                                               dev->pending.size, &arena->bo)))
         goto fail_free;
      d3d_pending_consume(&dev->pending);
   } else if (!MALIKMT_OK(malikmt_bo_open_shared(dev->kmt, share, &arena->bo))) {
      goto fail_free;
   }

   uint64_t size = d3d_align_up(arena->bo.Size, D3D_PAGE_SIZE);
   arena->pages = (uint32_t)(size / D3D_PAGE_SIZE);
   arena->page_used = calloc(arena->pages, 1);
   if (!arena->page_used)
      goto fail_bo;

   if (!d3d_va_alloc(&dev->va, size, false, &arena->va)) {
      mesa_loge("out of GPU virtual address space");
      goto fail_bo;
   }

   if (!MALIKMT_OK(malikmt_bo_map(dev->kmt, &arena->bo, &cpu))) {
      (void)d3d_va_insert(&dev->va, arena->va, size);
      goto fail_bo;
   }

   arena->share = share;
   arena->dedicated = true;
   arena->refs = 1;
   arena->next = dev->arenas;
   dev->arenas = arena;
   return arena;

fail_bo:
   (void)malikmt_bo_destroy(dev->kmt, &arena->bo);
   free(arena->page_used);
fail_free:
   free(arena);
   return NULL;
}

static struct pan_kmod_bo *
d3d_kmod_bo_alloc(struct pan_kmod_dev *pdev, struct pan_kmod_vm *exclusive_vm, uint64_t size, uint32_t flags)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   bool exec = !!(flags & PAN_KMOD_BO_FLAG_EXECUTABLE);
   bool cached = !!(flags & PAN_KMOD_BO_FLAG_WB_MMAP);
   uint64_t aligned = d3d_align_up(size, D3D_PAGE_SIZE);
   uint32_t pages = (uint32_t)(aligned / D3D_PAGE_SIZE);
   struct d3d_arena *arena = NULL;
   uint32_t first = 0;

   if (size == 0 || aligned > UINT32_MAX)
      return NULL;

   struct d3d_kmod_bo *bo = pan_kmod_dev_alloc(pdev, sizeof(*bo));
   if (!bo)
      return NULL;

   simple_mtx_lock(&dev->lock);
   d3d_reap_dead(dev, dev->retired);

   /* No exclusive VM means the BO may be exported, which needs an allocation of its own. */
   bool shareable = !exclusive_vm;

   bool pending_resource = (dev->runtime && d3d_pending_wants_create(&dev->pending)) || d3d_share_window_mine(dev);

   if (aligned < D3D_DEDICATED_MIN && !shareable && !pending_resource) {
      for (struct d3d_arena *it = dev->arenas; it; it = it->next) {
         if (!it->dedicated && it->exec == exec && it->cached == cached &&
             d3d_page_find_run(it->page_used, it->pages, it->used, pages, &first)) {
            arena = it;
            break;
         }
      }
      if (!arena) {
         arena = d3d_arena_create(dev, D3D_ARENA_SIZE, exec, cached, false, false);
         first = 0;
      }
   } else {
      arena = d3d_arena_create(dev, aligned, exec, cached, true, shareable);
      first = 0;
   }

   if (!arena) {
      simple_mtx_unlock(&dev->lock);
      pan_kmod_dev_free(pdev, bo);
      return NULL;
   }

   memset(arena->page_used + first, 1, pages);
   arena->used += pages;
   bo->arena = arena;
   bo->first_page = first;
   pan_kmod_bo_init(&bo->base, pdev, exclusive_vm, aligned, flags, ++dev->next_handle);
   memset((uint8_t *)arena->bo.CpuVa + (uint64_t)first * D3D_PAGE_SIZE, 0, (size_t)aligned);

   simple_mtx_unlock(&dev->lock);
   return &bo->base;
}

static void
d3d_kmod_bo_free(struct pan_kmod_bo *pbo)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pbo->dev);
   struct d3d_kmod_bo *bo = to_d3d_bo(pbo);
   struct d3d_arena *arena = bo->arena;

   pan_kmod_bo_cleanup(pbo);

   if (!arena->dedicated) {
      d3d_bo_bury(dev, bo);
      return;
   }

   (void)d3d_kmod_bo_wait(pbo, INT64_MAX, false);

   simple_mtx_lock(&dev->lock);
   d3d_bo_release_pages(bo);
   assert(arena->refs > 0);
   if (--arena->refs == 0) {
      for (struct d3d_arena **link = &dev->arenas; *link; link = &(*link)->next) {
         if (*link == arena) {
            *link = arena->next;
            break;
         }
      }
      d3d_arena_destroy(dev, arena);
   }
   simple_mtx_unlock(&dev->lock);

   pan_kmod_dev_free(pbo->dev, bo);
}

static struct pan_kmod_bo *
d3d_kmod_bo_import_share(struct pan_kmod_dev *pdev, uint32_t share)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   struct d3d_kmod_bo *bo = pan_kmod_dev_alloc(pdev, sizeof(*bo));

   if (!bo)
      return NULL;

   simple_mtx_lock(&dev->lock);
   struct d3d_arena *arena = NULL;

   if (!dev->runtime && share) {
      for (struct d3d_arena *a = dev->arenas; a; a = a->next) {
         if (a->dedicated && a->share == share) {
            arena = a;
            arena->refs++;
            arena->used += arena->pages;
            break;
         }
      }
   }
   if (!arena)
      arena = d3d_arena_import(dev, share);
   if (!arena) {
      simple_mtx_unlock(&dev->lock);
      pan_kmod_dev_free(pdev, bo);
      return NULL;
   }

   memset(arena->page_used, 1, arena->pages);
   if (arena->refs == 1 && arena->used == 0)
      arena->used = arena->pages;
   bo->arena = arena;
   bo->first_page = 0;
   pan_kmod_bo_init(&bo->base, pdev, NULL, (uint64_t)arena->pages * D3D_PAGE_SIZE, PAN_KMOD_BO_FLAG_IMPORTED,
                    ++dev->next_handle);
   simple_mtx_unlock(&dev->lock);
   return &bo->base;
}

static int
d3d_kmod_bo_export_share(struct pan_kmod_bo *pbo)
{
   struct d3d_arena *arena = to_d3d_bo(pbo)->arena;

   return arena->dedicated && arena->share ? (int)arena->share : -1;
}

static struct pan_kmod_bo *
d3d_kmod_bo_import(UNUSED struct pan_kmod_dev *dev, UNUSED uint32_t handle, UNUSED uint64_t size)
{
   return NULL;
}

static int
d3d_kmod_bo_export(UNUSED struct pan_kmod_bo *bo, UNUSED int dmabuf_fd)
{
   return -1;
}

static off_t
d3d_kmod_bo_get_mmap_offset(UNUSED struct pan_kmod_bo *bo)
{
   return -1;
}

static int
d3d_kmod_flush_bo_map_syncs(UNUSED struct pan_kmod_dev *dev)
{
   return 0;
}

int
pan_d3dkmt_kmod_wait_idle(struct pan_kmod_dev *pdev)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   uint64_t target;

   simple_mtx_lock(&dev->lock);
   target = dev->submitted;
   simple_mtx_unlock(&dev->lock);

   if (!MALIKMT_OK(malikmt_wait_idle(dev->kmt)))
      return -EIO;

   simple_mtx_lock(&dev->lock);
   if (dev->retired < target)
      dev->retired = target;
   simple_mtx_unlock(&dev->lock);
   return 0;
}

/* Completion is in submission order, so waiting on a slot also covers every earlier sequence. */
/* Requests a 1 ms system timer for the life of the process so that short sleeps are short. */
static void
d3d_request_timer_resolution(void)
{
   typedef LONG(NTAPI * set_res_fn)(ULONG, BOOLEAN, PULONG);
   static bool done;
   HMODULE ntdll;
   set_res_fn set_res;
   ULONG actual;

   if (done)
      return;
   done = true;
   ntdll = GetModuleHandleA("ntdll.dll");
   set_res = ntdll ? (set_res_fn)(void *)GetProcAddress(ntdll, "NtSetTimerResolution") : NULL;
   if (set_res)
      (void)set_res(10000, TRUE, &actual); /* 100 ns units: 1 ms */
}

int
pan_d3dkmt_kmod_wait_seq(struct pan_kmod_dev *pdev, uint64_t seq, int64_t timeout_ns)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   MALIKMT_STATUS status;
   bool done;

   simple_mtx_lock(&dev->lock);
   done = dev->retired >= seq;
   simple_mtx_unlock(&dev->lock);
   if (done)
      return 0;

   /*
    * Timed waits poll the fence without blocking: the non-blocking probe is the one known to report completion
    * correctly. Windows sleeps in whole timer ticks (15.6 ms by default, even for Sleep(1)), so a sleeping poll adds up to
    * a tick of latency to every frame: the first part of a wait yields the processor instead, and only a long wait
    * sleeps, at the 1 ms timer resolution requested at device creation. The deadline saturates so an effectively
    * infinite timeout cannot overflow.
    */
   if (timeout_ns > 0) {
      int64_t now = os_time_get_nano();
      int64_t deadline = timeout_ns > INT64_MAX - now ? INT64_MAX : now + timeout_ns;
      int64_t spin_until = now + 3000000; /* 3 ms of yielding */

      for (;;) {
         status = malikmt_bo_wait(dev->kmt, &dev->fences[seq % D3D_FENCE_SLOTS], false);
         if (status != MALIKMT_STATUS_BUSY)
            break;
         now = os_time_get_nano();
         if (now >= deadline)
            break;
         if (now < spin_until)
            SwitchToThread();
         else
            Sleep(1);
      }
   } else {
      status = malikmt_bo_wait(dev->kmt, &dev->fences[seq % D3D_FENCE_SLOTS], timeout_ns != 0);
   }
   if (status == MALIKMT_STATUS_BUSY)
      return ETIMEDOUT;
   if (!MALIKMT_OK(status))
      return EIO;

   simple_mtx_lock(&dev->lock);
   if (dev->retired < seq)
      dev->retired = seq;
   simple_mtx_unlock(&dev->lock);
   return 0;
}

static bool
d3d_kmod_bo_wait(struct pan_kmod_bo *bo, int64_t timeout_ns, UNUSED bool for_read_only_access)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(bo->dev);
   uint64_t seq;

   simple_mtx_lock(&dev->lock);
   seq = *d3d_bo_last_seq(to_d3d_bo(bo));
   simple_mtx_unlock(&dev->lock);

   return pan_d3dkmt_kmod_wait_seq(bo->dev, seq, timeout_ns) == 0;
}

static struct pan_kmod_vm *
d3d_kmod_vm_create(struct pan_kmod_dev *pdev, uint32_t flags, UNUSED uint64_t va_start, UNUSED uint64_t va_range)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);

   if (!(flags & PAN_KMOD_VM_FLAG_AUTO_VA))
      return NULL;

   pan_kmod_vm_init(&dev->vm, pdev, 0, flags);
   return &dev->vm;
}

static void
d3d_kmod_vm_destroy(struct pan_kmod_vm *vm)
{
   pan_kmod_vm_cleanup(vm);
}

static int
d3d_kmod_vm_bind(UNUSED struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode, struct pan_kmod_vm_op *ops,
                 uint32_t op_count)
{
   if (mode != PAN_KMOD_VM_OP_MODE_IMMEDIATE && mode != PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT)
      return -1;

   for (uint32_t i = 0; i < op_count; i++) {
      if (ops[i].type == PAN_KMOD_VM_OP_TYPE_MAP) {
         struct d3d_kmod_bo *bo = to_d3d_bo(ops[i].map.bo);

         if (ops[i].va.start != PAN_KMOD_VM_MAP_AUTO_VA || (ops[i].flags & PAN_KMOD_VM_OP_OP_MAP_SPARSE) ||
             ops[i].map.bo_offset < 0 ||
             (uint64_t)ops[i].map.bo_offset + ops[i].va.size > ops[i].map.bo->size)
            return -1;

         ops[i].va.start = bo->arena->va + (uint64_t)bo->first_page * D3D_PAGE_SIZE + ops[i].map.bo_offset;
      } else if (ops[i].type != PAN_KMOD_VM_OP_TYPE_UNMAP) {
         return -1;
      }
   }

   return 0;
}

static enum pan_kmod_vm_state
d3d_kmod_vm_query_state(UNUSED struct pan_kmod_vm *vm)
{
   return PAN_KMOD_VM_USABLE;
}

/*
 * The job manager's WRITE_VALUE(SYSTEM_TIMESTAMP) job writes the SoC system counter. On this platform that is the same
 * counter the NT kernel exposes as the performance counter, so the CPU-side timestamp and the tick rate come from it.
 */
static uint64_t
d3d_timestamp_frequency(void)
{
   LARGE_INTEGER freq;

   if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
      return 24000000; /* Amlogic system counter */
   return (uint64_t)freq.QuadPart;
}

static uint64_t
d3d_kmod_query_timestamp(UNUSED const struct pan_kmod_dev *dev)
{
   LARGE_INTEGER now;

   if (!QueryPerformanceCounter(&now))
      return 0;
   return (uint64_t)now.QuadPart;
}

static void
d3d_kmod_bo_set_label(UNUSED struct pan_kmod_dev *dev, UNUSED struct pan_kmod_bo *bo, UNUSED const char *label)
{
}

void *
pan_d3dkmt_kmod_bo_cpu(struct pan_kmod_bo *pbo)
{
   struct d3d_kmod_bo *bo = to_d3d_bo(pbo);

   return (uint8_t *)bo->arena->bo.CpuVa + (uint64_t)bo->first_page * D3D_PAGE_SIZE;
}

/*
 * Pages the GPU can reference in an arena: up to the last page a BO occupies. Sub-allocation is first-fit, so a mostly empty
 * 8 MiB arena has a short extent, and the kernel pays for every page it maps and cleans on every job.
 */
static uint64_t
d3d_arena_extent(const struct d3d_arena *arena)
{
   uint32_t pages = arena->pages;

   if (arena->dedicated)
      return (uint64_t)pages * D3D_PAGE_SIZE;
   while (pages && !arena->page_used[pages - 1])
      pages--;
   return (uint64_t)MAX2(pages, 1u) * D3D_PAGE_SIZE;
}

int
pan_d3dkmt_kmod_submit(struct pan_kmod_dev *pdev, uint64_t job_chain, const uint32_t *bo_handles, uint32_t bo_count,
                       uint32_t flags, uint64_t *seq_out)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   MALIKMT_MAP maps[MALIKMT_MAX_MAPPINGS];
   uint32_t map_count = 0;
   MALIKMT_STATUS status;

   simple_mtx_lock(&dev->lock);
   dev->epoch++;

   for (uint32_t i = 0; i < bo_count; i++) {
      struct pan_kmod_bo **slot = util_sparse_array_get(&pdev->handle_to_bo.array, bo_handles[i]);

      if (!slot || !*slot) {
         simple_mtx_unlock(&dev->lock);
         return -EINVAL;
      }

      struct d3d_arena *arena = to_d3d_bo(*slot)->arena;
      if (arena->epoch == dev->epoch)
         continue;

      if (map_count == MALIKMT_MAX_MAPPINGS) {
         simple_mtx_unlock(&dev->lock);
         return -E2BIG;
      }

      arena->epoch = dev->epoch;
      maps[map_count].Bo = &arena->bo;
      maps[map_count].Flags = MALIKMT_MAP_READ | MALIKMT_MAP_WRITE | (arena->exec ? MALIKMT_MAP_EXECUTE : 0);
      maps[map_count].GpuVa = arena->va;
      maps[map_count].Offset = 0;
      maps[map_count].Size = d3d_arena_extent(arena);
      map_count++;
   }

   /* Sequence order must equal kernel submission order, so the lock covers the submit. */
   uint64_t seq = dev->submitted + 1;

   status = malikmt_submit(dev->kmt, (flags & PAN_D3DKMT_SUBMIT_FRAGMENT) ? D3D_SLOT_FRAGMENT : D3D_SLOT_VERTEX_TILER,
                           job_chain, maps, map_count, &dev->fences[seq % D3D_FENCE_SLOTS]);
   if (MALIKMT_OK(status)) {
      dev->submitted = seq;
      for (uint32_t i = 0; i < bo_count; i++) {
         struct pan_kmod_bo **slot = util_sparse_array_get(&pdev->handle_to_bo.array, bo_handles[i]);

         *d3d_bo_last_seq(to_d3d_bo(*slot)) = seq;
      }
      if (seq_out)
         *seq_out = seq;
   }
   simple_mtx_unlock(&dev->lock);
   return MALIKMT_OK(status) ? 0 : -EIO;
}

static void
d3d_kmod_dev_destroy(struct pan_kmod_dev *pdev)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);

   (void)pan_d3dkmt_kmod_wait_idle(pdev);
   d3d_reap_dead(dev, UINT64_MAX);
   assert(dev->dead_pages == 0);

   for (unsigned i = 0; i < D3D_FENCE_SLOTS; i++) {
      if (dev->fences[i].hAllocation)
         (void)malikmt_bo_destroy(dev->kmt, &dev->fences[i]);
   }

   while (dev->arenas) {
      struct d3d_arena *arena = dev->arenas;
      dev->arenas = arena->next;
      d3d_arena_destroy(dev, arena);
   }

   malikmt_close(dev->kmt);
   free(dev->va.free);
   simple_mtx_destroy(&dev->lock);
   pan_kmod_dev_cleanup(pdev);
   pan_kmod_dev_free(pdev, dev);
}

static struct pan_kmod_va_range
d3d_kmod_dev_query_user_va_range(const struct pan_kmod_dev *pdev)
{
   uint64_t limit = 1ull << MMU_FEATURES_VA_BITS(pdev->props.mmu_features);

   if (limit > D3D_VA_HW_LIMIT)
      limit = D3D_VA_HW_LIMIT;

   return (struct pan_kmod_va_range){.start = D3D_VA_LOW_BASE, .size = limit - D3D_VA_LOW_BASE};
}

static void *
d3d_kmod_bo_mmap(struct pan_kmod_bo *bo)
{
   return pan_d3dkmt_kmod_bo_cpu(bo);
}

static void
d3d_kmod_bo_munmap(UNUSED struct pan_kmod_bo *bo, UNUSED void *ptr)
{
}

static int
d3d_kmod_jm_submit(struct pan_kmod_dev *dev, uint64_t jc, const uint32_t *bo_handles, uint32_t bo_count,
                   bool fragment, uint64_t *seq)
{
   int ret = pan_d3dkmt_kmod_submit(dev, jc, bo_handles, bo_count, fragment ? PAN_D3DKMT_SUBMIT_FRAGMENT : 0, seq);

   return ret < 0 ? -ret : ret;
}

struct d3d_perf_session
{
   struct pan_kmod_perf_session base;
   struct pan_kmod_perf_sample_layout layout;
   struct pan_kmod_perf_consolidated_sample consolidated;
   struct pan_kmod_perf_dumped_sample dumped;
   simple_mtx_t lock;
   void *hw_sample;
   uint32_t hw_bytes;
   bool enabled;
};

static uint32_t
d3d_perf_hw_blocks(const struct pan_kmod_dev *pdev)
{
   return 2 + pan_query_core_id_range(&pdev->props) + pan_query_l2_slices(&pdev->props);
}

static int64_t
d3d_perf_get_hw_counter_value(struct mali_perf_backend *backend, struct mali_perf_hw_counter_id id)
{
   struct d3d_perf_session *session = container_of(backend, struct d3d_perf_session, base.mali_perf_backend);
   uint32_t counters_per_block = pan_query_perf_counter_per_block(&session->base.dev->props);
   int64_t *base = session->dumped.data + session->layout.block_type_offset[id.block.type];

   base += counters_per_block * id.block.index;
   return base[id.index];
}

static void
d3d_perf_destroy(struct pan_kmod_perf_session *psession)
{
   struct d3d_perf_session *session = container_of(psession, struct d3d_perf_session, base);
   struct pan_kmod_dev *pdev = psession->dev;

   if (session->enabled)
      (void)malikmt_perf_stop(to_d3d_dev(pdev)->kmt);
   if (session->hw_sample)
      pan_kmod_dev_free(pdev, session->hw_sample);
   pan_kmod_perf_consolidated_sample_cleanup(pdev, &session->consolidated);
   pan_kmod_perf_dumped_sample_cleanup(pdev, &session->dumped);
   pan_kmod_perf_sample_layout_cleanup(pdev, &session->layout);
   simple_mtx_destroy(&session->lock);
   pan_kmod_dev_free(pdev, session);
}

static struct pan_kmod_perf_session *
d3d_perf_create(struct pan_kmod_dev *pdev)
{
   struct pan_kmod_perf_caps caps = {.min_sampling_period_ns = 1000000};
   struct mali_perf_backend backend = {.get_hw_counter_value = d3d_perf_get_hw_counter_value};
   uint32_t hw_blk_cnt = d3d_perf_hw_blocks(pdev);
   uint32_t offset = 0;
   struct d3d_perf_session *session = pan_kmod_dev_alloc(pdev, sizeof(*session));

   if (!session)
      return NULL;

   simple_mtx_init(&session->lock, mtx_plain);
   pan_kmod_perf_session_init(&session->base, pdev, caps, backend);
   session->hw_bytes = hw_blk_cnt * pan_query_perf_counter_per_block(&pdev->props) * sizeof(uint32_t);

   if (pan_kmod_perf_sample_layout_init(pdev, &session->layout, hw_blk_cnt))
      goto err;
   pan_kmod_perf_sample_layout_add_section(pdev, &session->layout, MALI_PERF_BLOCK_GPU_FRONT_END, 0, &offset);
   pan_kmod_perf_sample_layout_add_section(pdev, &session->layout, MALI_PERF_BLOCK_TILER, 0, &offset);
   pan_kmod_perf_sample_layout_add_memsys_sections(pdev, &session->layout, &offset);
   pan_kmod_perf_sample_layout_add_shader_core_sections(pdev, &session->layout, &offset);

   session->hw_sample = pan_kmod_dev_alloc(pdev, session->hw_bytes);
   if (!session->hw_sample || pan_kmod_perf_consolidated_sample_init(pdev, &session->layout, &session->consolidated) ||
       pan_kmod_perf_dumped_sample_init(pdev, &session->layout, &session->dumped))
      goto err;
   return &session->base;

err:
   d3d_perf_destroy(&session->base);
   return NULL;
}

static int
d3d_perf_enable(struct pan_kmod_perf_session *psession, const struct pan_kmod_perf_config *cfg)
{
   struct d3d_perf_session *session = container_of(psession, struct d3d_perf_session, base);
   MALIKMT_STATUS status;

   if (session->enabled)
      return -EBUSY;
   status = malikmt_perf_start(to_d3d_dev(psession->dev)->kmt, cfg->counter_set);
   if (!MALIKMT_OK(status))
      return -EIO;

   psession->config = *cfg;
   session->enabled = true;
   simple_mtx_lock(&session->lock);
   session->consolidated.time_span.start_gpu_ts = os_time_get_nano();
   session->consolidated.time_span.end_gpu_ts = session->consolidated.time_span.start_gpu_ts;
   simple_mtx_unlock(&session->lock);
   return 0;
}

static int
d3d_perf_disable(struct pan_kmod_perf_session *psession)
{
   struct d3d_perf_session *session = container_of(psession, struct d3d_perf_session, base);

   if (!session->enabled)
      return 0;
   session->enabled = false;
   return MALIKMT_OK(malikmt_perf_stop(to_d3d_dev(psession->dev)->kmt)) ? 0 : -EIO;
}

static void
d3d_perf_dump(struct pan_kmod_perf_session *psession, struct mali_perf_dump_info *info)
{
   struct d3d_perf_session *session = container_of(psession, struct d3d_perf_session, base);
   struct pan_kmod_dev *pdev = psession->dev;
   uint32_t written = 0;

   simple_mtx_lock(&session->lock);
   if (session->enabled &&
       MALIKMT_OK(malikmt_perf_dump(to_d3d_dev(pdev)->kmt, session->hw_sample, session->hw_bytes, &written)) &&
       written == session->hw_bytes) {
      uint64_t now = os_time_get_nano();

      for (uint32_t i = 0; i < session->layout.section_count; i++) {
         uint32_t *in = (uint32_t *)((uint8_t *)session->hw_sample + session->layout.sections[i].hw_sample_offset);

         in[0] = (uint32_t)now;
         in[1] = (uint32_t)(now >> 32);
      }
      pan_kmod_perf_consolidate_sample(pdev, &session->layout, session->hw_sample, &session->consolidated);
   }
   *info = pan_kmod_perf_dump_sample(pdev, &session->layout, &session->consolidated, &session->dumped);
   simple_mtx_unlock(&session->lock);
}

static const struct pan_kmod_ops d3d_kmod_ops = {
   .dev_destroy = d3d_kmod_dev_destroy,
   .dev_query_user_va_range = d3d_kmod_dev_query_user_va_range,
   .bo_alloc = d3d_kmod_bo_alloc,
   .bo_free = d3d_kmod_bo_free,
   .bo_import = d3d_kmod_bo_import,
   .bo_export = d3d_kmod_bo_export,
   .bo_import_share = d3d_kmod_bo_import_share,
   .bo_export_share = d3d_kmod_bo_export_share,
   .bo_get_mmap_offset = d3d_kmod_bo_get_mmap_offset,
   .bo_mmap = d3d_kmod_bo_mmap,
   .bo_munmap = d3d_kmod_bo_munmap,
   .jm_submit = d3d_kmod_jm_submit,
   .wait_idle = pan_d3dkmt_kmod_wait_idle,
   .wait_seq = pan_d3dkmt_kmod_wait_seq,
   .flush_bo_map_syncs = d3d_kmod_flush_bo_map_syncs,
   .bo_wait = d3d_kmod_bo_wait,
   .vm_create = d3d_kmod_vm_create,
   .vm_destroy = d3d_kmod_vm_destroy,
   .vm_bind = d3d_kmod_vm_bind,
   .vm_query_state = d3d_kmod_vm_query_state,
   .query_timestamp = d3d_kmod_query_timestamp,
   .bo_set_label = d3d_kmod_bo_set_label,
   .perf_create = d3d_perf_create,
   .perf_destroy = d3d_perf_destroy,
   .perf_enable = d3d_perf_enable,
   .perf_disable = d3d_perf_disable,
   .perf_dump = d3d_perf_dump,
};

static bool
d3d_kmod_query_props(struct pan_kmod_dev_props *props, const MALIKMT_INFO *info)
{
   memset(props, 0, sizeof(*props));

   props->gpu_id = info->GpuId;
   props->shader_present = info->ShaderPresent;
   props->tiler_features = info->TilerFeatures;
   props->mem_features = info->MemFeatures;
   props->mmu_features = info->MmuFeatures;
   props->l2_features = info->L2Features;
   props->afbc_features = info->AfbcFeatures;
   for (unsigned i = 0; i < ARRAY_SIZE(props->texture_features); i++)
      props->texture_features[i] = info->TextureFeatures[i];

   props->max_threads_per_core = info->ThreadMaxThreads;
   props->max_threads_per_wg = info->ThreadMaxWorkgroup;
   props->max_tasks_per_core = MAX2(info->ThreadFeatures >> 24, 1);
   props->num_registers_per_core = info->ThreadFeatures & 0xffff;
   if (!props->max_threads_per_core || !props->max_threads_per_wg || !props->num_registers_per_core)
      return false;

   /* TODO: THREAD_TLS_ALLOC is not exposed by the miniport yet; one TLS instance per thread is the safe upper bound. */
   props->max_tls_instance_per_core = props->max_threads_per_core;

   /*
    * Timestamp and time-elapsed queries use a GPU WRITE_VALUE job, which needs no miniport support. They also make
    * ARB_timer_query available, which Mesa requires for OpenGL 3.3. The buffers are CPU cached and not device coherent,
    * so the realtime shader clock stays off.
    */
   props->gpu_can_query_timestamp = true;
   props->timestamp_device_coherent = false;
   props->timestamp_frequency = d3d_timestamp_frequency();
   props->timestamp_cycles_to_ns_factor = 1000000000.0 / (double)props->timestamp_frequency;
   props->allowed_group_priorities_mask = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
   props->supported_bo_flags = PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP;
   props->is_io_coherent = false;
   props->pgsize_bitmap = PAN_PGSIZE_4K;
   return true;
}

static void *
d3d_default_zalloc(const struct pan_kmod_allocator *allocator, size_t size, bool transient)
{
   (void)allocator;
   (void)transient;
   return os_calloc(1, size);
}

static void
d3d_default_free(const struct pan_kmod_allocator *allocator, void *data)
{
   (void)allocator;
   os_free(data);
}

static const struct pan_kmod_allocator d3d_default_allocator = {
   .zalloc = d3d_default_zalloc,
   .free = d3d_default_free,
};

static struct pan_kmod_dev *
d3d_kmod_dev_create(const struct pan_kmod_allocator *allocator, MALIKMT_DEVICE *kmt, bool runtime)
{
   if (!allocator)
      allocator = &d3d_default_allocator;

   static const struct pan_kmod_driver drv_info = {.version = {.major = 1, .minor = 0}};
   MALIKMT_INFO info;
   uint64_t va_limit;

   struct d3d_kmod_dev *dev = pan_kmod_alloc(allocator, sizeof(*dev));
   if (!dev) {
      malikmt_close(kmt);
      return NULL;
   }

   malikmt_info(kmt, &info);
   dev->kmt = kmt;
   dev->runtime = runtime;
   d3d_request_timer_resolution();
   pan_kmod_dev_init(&dev->base, -1, 0, &drv_info, &d3d_kmod_ops, allocator);
   simple_mtx_init(&dev->lock, mtx_plain);

   if (!d3d_kmod_query_props(&dev->base.props, &info)) {
      mesa_loge("the Mali miniport reported unusable thread limits");
      goto fail;
   }

   va_limit = d3d_kmod_dev_query_user_va_range(&dev->base).start + d3d_kmod_dev_query_user_va_range(&dev->base).size;
   if (!d3d_va_insert(&dev->va, D3D_VA_LOW_BASE, D3D_VA_LOW_END - D3D_VA_LOW_BASE) ||
       (va_limit > D3D_VA_LOW_END && !d3d_va_insert(&dev->va, D3D_VA_LOW_END, va_limit - D3D_VA_LOW_END)))
      goto fail;

   for (unsigned i = 0; i < D3D_FENCE_SLOTS; i++) {
      if (!MALIKMT_OK(malikmt_bo_create(kmt, D3D_FENCE_BYTES, &dev->fences[i])))
         goto fail;
   }

   return &dev->base;

fail:
   for (unsigned i = 0; i < D3D_FENCE_SLOTS; i++) {
      if (dev->fences[i].hAllocation)
         (void)malikmt_bo_destroy(kmt, &dev->fences[i]);
   }
   free(dev->va.free);
   simple_mtx_destroy(&dev->lock);
   pan_kmod_dev_cleanup(&dev->base);
   pan_kmod_dev_free(&dev->base, dev);
   malikmt_close(kmt);
   return NULL;
}

struct pan_kmod_dev *
pan_d3dkmt_kmod_dev_create(const struct pan_kmod_allocator *allocator)
{
   MALIKMT_DEVICE *kmt;

   if (!MALIKMT_OK(malikmt_open(&kmt)))
      return NULL;

   return d3d_kmod_dev_create(allocator, kmt, false);
}

struct pan_kmod_dev *
pan_d3dkmt_kmod_dev_create_umd(void *adapter, void *device, const void *callbacks)
{
   MALIKMT_DEVICE *kmt;

   if (!MALIKMT_OK(malikmt_open_umd(adapter, device, callbacks, &kmt)))
      return NULL;

   return d3d_kmod_dev_create(NULL, kmt, true);
}

bool
pan_d3dkmt_kmod_runtime_begin(struct pan_kmod_dev *pdev, void *runtime_resource,
                              const struct pan_d3dkmt_surface *surface)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   bool ok = false;

   if (!dev->runtime)
      return false;

   struct d3d_pending desc = {0};

   if (surface) {
      desc.width = surface->width;
      desc.height = surface->height;
      desc.pitch = surface->pitch;
      desc.bits_per_pixel = surface->bits_per_pixel;
      desc.d3d_format = surface->d3d_format;
      desc.primary = surface->primary;
      desc.vidpn_source_id = surface->vidpn_source_id;
   }

   simple_mtx_lock(&dev->lock);
   ok = d3d_pending_begin_create(&dev->pending, runtime_resource, surface ? &desc : NULL);
   simple_mtx_unlock(&dev->lock);
   return ok;
}

bool
pan_d3dkmt_kmod_runtime_set_data(struct pan_kmod_dev *pdev, const void *data, uint32_t size)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   bool ok;

   if (!dev->runtime)
      return false;
   simple_mtx_lock(&dev->lock);
   ok = d3d_pending_set_blob(&dev->pending, data, size);
   simple_mtx_unlock(&dev->lock);
   return ok;
}

bool
pan_d3dkmt_kmod_runtime_open_begin(struct pan_kmod_dev *pdev, void *runtime_resource, uint32_t allocation,
                                   uint32_t size)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   bool ok = false;

   if (!dev->runtime)
      return false;

   simple_mtx_lock(&dev->lock);
   ok = d3d_pending_begin_open(&dev->pending, runtime_resource, allocation, size);
   simple_mtx_unlock(&dev->lock);
   return ok;
}

bool
pan_d3dkmt_kmod_runtime_end(struct pan_kmod_dev *pdev)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   bool consumed;

   simple_mtx_lock(&dev->lock);
   assert(dev->pending.active);
   consumed = d3d_pending_end(&dev->pending);
   simple_mtx_unlock(&dev->lock);
   return consumed;
}

/*
 * Non-runtime mode: the next BO allocated between begin and end becomes a shared resource a compositor on another adapter can
 * open by its global share. The blob is the resource-level data the owning D3D10 UMD reads back in OpenResource.
 */
bool
pan_d3dkmt_kmod_share_begin(struct pan_kmod_dev *pdev, uint32_t width, uint32_t height, const void *blob,
                            uint32_t blob_size)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);
   struct d3d_pending desc = {0};
   bool ok;

   if (dev->runtime)
      return false;
   desc.width = width;
   desc.height = height;
   simple_mtx_lock(&dev->lock);
   bool began = d3d_pending_begin_create(&dev->pending, (void *)(uintptr_t)1, &desc);

   ok = began && d3d_pending_set_blob(&dev->pending, blob, blob_size);
   if (began && !ok)
      d3d_pending_end(&dev->pending);
   if (ok)
      dev->share_thread = GetCurrentThreadId();
   simple_mtx_unlock(&dev->lock);
   return ok;
}

uint32_t
pan_d3dkmt_kmod_bo_global_share(struct pan_kmod_bo *pbo)
{
   struct d3d_arena *arena = to_d3d_bo(pbo)->arena;

   return arena->dedicated ? arena->share : 0;
}

bool
pan_d3dkmt_kmod_adapter_luid(struct pan_kmod_dev *pdev, uint32_t *low, int32_t *high)
{
   return malikmt_adapter_luid(to_d3d_dev(pdev)->kmt, low, high) != 0;
}

uint32_t
pan_d3dkmt_kmod_bo_allocation(struct pan_kmod_bo *pbo)
{
   return to_d3d_bo(pbo)->arena->bo.hAllocation;
}

bool
pan_d3dkmt_kmod_rebind(struct pan_kmod_dev *pdev, struct pan_kmod_bo *const *bos, void *const *runtime_resources,
                       unsigned count)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);

   if (!dev->runtime)
      return false;

   simple_mtx_lock(&dev->lock);
   for (unsigned i = 0; i < count; i++)
      malikmt_bo_set_runtime_resource(&to_d3d_bo(bos[i])->arena->bo, runtime_resources[i]);
   simple_mtx_unlock(&dev->lock);
   return true;
}

void *
pan_d3dkmt_kmod_present_context(struct pan_kmod_dev *pdev)
{
   struct d3d_kmod_dev *dev = to_d3d_dev(pdev);

   return dev->runtime ? malikmt_context(dev->kmt) : NULL;
}
