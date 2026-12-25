/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host test of the BO waits of the pan_kmod backend, on a model of the miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include <stdlib.h>

#include "pan_d3dkmt_kmod.c"

static int failures;

#define CHECK(expr)                                                       \
   do {                                                                   \
      if (!(expr)) {                                                      \
         printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #expr);            \
         failures++;                                                      \
      }                                                                   \
   } while (0)

/* The model GPU: jobs retire in order, and a blocked CPU lets them retire one at a time. */
static uint64_t gpu_submitted, gpu_retired;
static unsigned idle_waits;
static uint32_t next_allocation = 1;
static uint64_t last_job[4096];
static bool fail_submit;
static bool uncached[4096];

static MALIKMT_STATUS
model_wait(uint32_t allocation, int block)
{
   if (last_job[allocation] > gpu_retired) {
      if (!block) {
         gpu_retired++;
         return MALIKMT_STATUS_BUSY;
      }
      gpu_retired = last_job[allocation];
   }
   return 0;
}

MALIKMT_STATUS
malikmt_bo_create(MALIKMT_DEVICE *dev, uint32_t size, MALIKMT_BO *bo)
{
   (void)dev;
   memset(bo, 0, sizeof(*bo));
   bo->hAllocation = next_allocation++;
   bo->Size = size;
   assert(next_allocation < ARRAY_SIZE(last_job));
   return 0;
}

MALIKMT_STATUS
malikmt_bo_create_uncached(MALIKMT_DEVICE *dev, uint32_t size, MALIKMT_BO *bo)
{
   malikmt_bo_create(dev, size, bo);
   uncached[bo->hAllocation] = true;
   return 0;
}

MALIKMT_STATUS
malikmt_bo_create_shared(MALIKMT_DEVICE *dev, uint32_t size, MALIKMT_BO *bo, uint32_t *share)
{
   malikmt_bo_create(dev, size, bo);
   *share = bo->hAllocation;
   return 0;
}

MALIKMT_STATUS
malikmt_bo_map(MALIKMT_DEVICE *dev, MALIKMT_BO *bo, void **cpu)
{
   (void)dev;
   if (!bo->CpuVa)
      bo->CpuVa = calloc(1, bo->Size);
   *cpu = bo->CpuVa;
   return 0;
}

MALIKMT_STATUS
malikmt_bo_destroy(MALIKMT_DEVICE *dev, MALIKMT_BO *bo)
{
   (void)dev;
   CHECK(last_job[bo->hAllocation] <= gpu_retired);
   free(bo->CpuVa);
   memset(bo, 0, sizeof(*bo));
   return 0;
}

MALIKMT_STATUS
malikmt_submit(MALIKMT_DEVICE *dev, uint32_t slot, uint64_t chain, const MALIKMT_MAP *maps, uint32_t count,
               const MALIKMT_BO *fence)
{
   (void)dev, (void)slot, (void)chain;
   if (fail_submit)
      return (MALIKMT_STATUS)0xC0000001;
   gpu_submitted++;
   for (uint32_t i = 0; i < count; i++)
      last_job[maps[i].Bo->hAllocation] = gpu_submitted;
   last_job[fence->hAllocation] = gpu_submitted;
   return 0;
}

MALIKMT_STATUS
malikmt_bo_wait(MALIKMT_DEVICE *dev, MALIKMT_BO *bo, int block)
{
   (void)dev;
   return model_wait(bo->hAllocation, block);
}

MALIKMT_STATUS
malikmt_wait_idle(MALIKMT_DEVICE *dev)
{
   (void)dev;
   idle_waits++;
   gpu_retired = gpu_submitted;
   return 0;
}

void
malikmt_info(const MALIKMT_DEVICE *dev, MALIKMT_INFO *info)
{
   (void)dev;
   memset(info, 0, sizeof(*info));
   info->MmuFeatures = 0x2821;
   info->ThreadMaxThreads = 512;
   info->ThreadMaxWorkgroup = 256;
   info->ThreadFeatures = 0x2000400;
}

void
malikmt_close(MALIKMT_DEVICE *dev)
{
   (void)dev;
}

static uint64_t
submit(struct pan_kmod_dev *dev, struct pan_kmod_bo *a, struct pan_kmod_bo *b)
{
   uint32_t handles[2] = {a->handle, b ? b->handle : 0};
   uint64_t seq = 0;

   CHECK(pan_d3dkmt_kmod_submit(dev, 0x1000, handles, b ? 2 : 1, 0, &seq) == 0);
   return seq;
}

int
main(void)
{
   struct pan_kmod_dev *dev = d3d_kmod_dev_create(NULL, (MALIKMT_DEVICE *)&gpu_submitted, false);
   struct pan_kmod_vm *vm;
   struct pan_kmod_bo *a, *b, *c, *big, *again;
   uint64_t seq;

   if (!dev) {
      printf("no device\n");
      return 1;
   }
   vm = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_AUTO_VA, 0, 0);
   a = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   b = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   c = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   big = pan_kmod_bo_alloc(dev, vm, 2 << 20, 0);
   CHECK(a && b && c && big);
   CHECK(to_d3d_bo(a)->arena == to_d3d_bo(b)->arena);

   /* A BO no job uses is idle while the GPU runs others from the same arena. */
   seq = submit(dev, a, NULL);
   for (int i = 0; i < 3; i++)
      submit(dev, b, NULL);
   CHECK(pan_kmod_bo_wait(c, 0, false));
   CHECK(pan_kmod_bo_wait(big, 0, false));
   CHECK(gpu_retired == 0);

   /* A wait returns after the last job of that BO, not after the whole queue. */
   CHECK(!pan_kmod_bo_wait(a, 0, false));
   CHECK(pan_kmod_bo_wait(a, INT64_MAX, false));
   CHECK(gpu_retired >= seq && gpu_retired < gpu_submitted);
   CHECK(pan_kmod_bo_wait(a, 0, false));
   CHECK(pan_kmod_bo_wait(b, INT64_MAX, false));
   CHECK(gpu_retired == gpu_submitted);

   /* Every BO of a job counts, also when they share an arena, and the last job counts. */
   submit(dev, a, b);
   submit(dev, big, a);
   CHECK(pan_kmod_bo_wait(b, INT64_MAX, false));
   CHECK(gpu_retired == gpu_submitted - 1);
   CHECK(!pan_kmod_bo_wait(a, 0, false));
   gpu_retired = gpu_submitted - 1;
   CHECK(pan_kmod_bo_wait(big, INT64_MAX, false));
   CHECK(gpu_retired == gpu_submitted);

   /* More jobs than fence slots: the slot of an old job names a newer one, which is still late enough. */
   seq = submit(dev, a, NULL);
   for (unsigned i = 0; i < 2 * D3D_FENCE_SLOTS; i++)
      submit(dev, b, NULL);
   CHECK(pan_kmod_bo_wait(a, INT64_MAX, false));
   CHECK(gpu_retired >= seq);

   /* A refused job leaves the BO idle. */
   CHECK(pan_kmod_bo_wait(b, INT64_MAX, false));
   fail_submit = true;
   CHECK(pan_d3dkmt_kmod_submit(dev, 0x1000, &c->handle, 1, 0, &seq) != 0);
   fail_submit = false;
   submit(dev, a, NULL);
   CHECK(pan_kmod_bo_wait(c, 0, false));

   /* Freeing does not wait, and nobody else gets the pages before the job that uses them is over. */
   seq = submit(dev, c, NULL);
   for (int i = 0; i < 3; i++)
      submit(dev, b, NULL);
   idle_waits = 0;
   {
      uint64_t retired = gpu_retired;
      void *cpu = pan_d3dkmt_kmod_bo_cpu(c);

      pan_kmod_bo_put(c);
      CHECK(gpu_retired == retired && idle_waits == 0);
      again = pan_kmod_bo_alloc(dev, vm, 4096, 0);
      CHECK(pan_d3dkmt_kmod_bo_cpu(again) != cpu);
      CHECK(pan_kmod_bo_wait(again, 0, false));
      pan_kmod_bo_put(again);
      CHECK(pan_d3dkmt_kmod_wait_seq(dev, seq, INT64_MAX) == 0);
      CHECK(gpu_retired < gpu_submitted);
      again = pan_kmod_bo_alloc(dev, vm, 4096, 0);
      CHECK(pan_d3dkmt_kmod_bo_cpu(again) == cpu);
   }

   /* Memory that waits for the GPU is bounded: the oldest job is waited for, not the whole queue. */
   {
      uint32_t before = next_allocation;

      CHECK(pan_kmod_bo_wait(b, INT64_MAX, false));
      for (int i = 0; i < 200; i++) {
         struct pan_kmod_bo *dead = pan_kmod_bo_alloc(dev, vm, 255 << 12, 0);

         submit(dev, dead, NULL);
         pan_kmod_bo_put(dead);
      }
      CHECK(gpu_retired < gpu_submitted - 4);
      CHECK(next_allocation - before <= 3);
   }

   /* Two BOs opened from one share are one buffer. */
   {
      struct pan_kmod_bo *shared = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
      struct pan_kmod_bo *opened = d3d_kmod_bo_import_share(dev, to_d3d_bo(shared)->arena->share);

      CHECK(to_d3d_bo(shared)->arena == to_d3d_bo(opened)->arena);
      *(struct pan_kmod_bo **)util_sparse_array_get(&dev->handle_to_bo.array, opened->handle) = opened;
      seq = submit(dev, opened, NULL);
      CHECK(!pan_kmod_bo_wait(shared, 0, false));
      CHECK(pan_kmod_bo_wait(shared, INT64_MAX, false));
      CHECK(gpu_retired >= seq);
      submit(dev, opened, NULL);
      d3d_kmod_bo_free(opened);
      pan_kmod_bo_put(shared);
   }

   /* Only a BO the CPU reads back, and one another process may map, pays for cache cleaning. */
   {
      struct pan_kmod_bo *read = pan_kmod_bo_alloc(dev, vm, 4096, PAN_KMOD_BO_FLAG_WB_MMAP);
      struct pan_kmod_bo *read_big = pan_kmod_bo_alloc(dev, vm, 2 << 20, PAN_KMOD_BO_FLAG_WB_MMAP);
      struct pan_kmod_bo *shared = pan_kmod_bo_alloc(dev, NULL, 4096, 0);

      CHECK(uncached[to_d3d_bo(a)->arena->bo.hAllocation]);
      CHECK(uncached[to_d3d_bo(big)->arena->bo.hAllocation]);
      CHECK(!uncached[to_d3d_bo(read)->arena->bo.hAllocation]);
      CHECK(!uncached[to_d3d_bo(read_big)->arena->bo.hAllocation]);
      CHECK(!uncached[to_d3d_bo(shared)->arena->bo.hAllocation]);
      pan_kmod_bo_put(read);
      pan_kmod_bo_put(read_big);
      pan_kmod_bo_put(shared);
   }

   submit(dev, big, NULL);
   pan_kmod_bo_put(big);
   pan_kmod_bo_put(again);
   pan_kmod_bo_put(a);
   pan_kmod_bo_put(b);

   /* The device goes away with a job queued and its BO already freed. */
   a = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   submit(dev, a, NULL);
   pan_kmod_bo_put(a);
   pan_kmod_vm_destroy(vm);
   pan_kmod_dev_destroy(dev);

   printf(failures ? "kmod_wait_test: %d failures\n" : "kmod_wait_test: OK\n", failures);
   return failures != 0;
}
