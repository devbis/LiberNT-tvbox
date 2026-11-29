/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     GPU virtual address range set and page-run search for the pan_kmod D3DKMT backend
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef PAN_D3DKMT_VA_H
#define PAN_D3DKMT_VA_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define D3D_VA_LOW_END 0x100000000ull

struct d3d_va_range
{
   uint64_t start;
   uint64_t size;
};

struct d3d_va_set
{
   struct d3d_va_range *free;
   unsigned count;
   unsigned cap;
};

static inline uint64_t
d3d_align_up(uint64_t value, uint64_t align)
{
   return (value + align - 1) & ~(align - 1);
}

/* Free ranges never merge across the 4 GiB line so no allocation can straddle it. */
static inline bool
d3d_va_insert(struct d3d_va_set *set, uint64_t start, uint64_t size)
{
   unsigned pos = 0;

   while (pos < set->count && set->free[pos].start < start)
      pos++;

   if (pos > 0) {
      struct d3d_va_range *prev = &set->free[pos - 1];
      if (prev->start + prev->size == start && start != D3D_VA_LOW_END) {
         prev->size += size;
         if (pos < set->count && prev->start + prev->size == set->free[pos].start &&
             set->free[pos].start != D3D_VA_LOW_END) {
            prev->size += set->free[pos].size;
            memmove(&set->free[pos], &set->free[pos + 1], (set->count - pos - 1) * sizeof(*set->free));
            set->count--;
         }
         return true;
      }
   }

   if (pos < set->count && start + size == set->free[pos].start && set->free[pos].start != D3D_VA_LOW_END) {
      set->free[pos].start = start;
      set->free[pos].size += size;
      return true;
   }

   if (set->count == set->cap) {
      unsigned cap = set->cap ? set->cap * 2 : 16;
      struct d3d_va_range *grown = realloc(set->free, cap * sizeof(*grown));
      if (!grown)
         return false;
      set->free = grown;
      set->cap = cap;
   }

   memmove(&set->free[pos + 1], &set->free[pos], (set->count - pos) * sizeof(*set->free));
   set->free[pos].start = start;
   set->free[pos].size = size;
   set->count++;
   return true;
}

static inline bool
d3d_va_alloc(struct d3d_va_set *set, uint64_t size, bool low_only, uint64_t *start_out)
{
   for (unsigned i = 0; i < set->count; i++) {
      struct d3d_va_range *range = &set->free[i];

      if (range->size < size)
         continue;
      if (low_only && range->start >= D3D_VA_LOW_END)
         continue;

      *start_out = range->start;
      range->start += size;
      range->size -= size;
      if (range->size == 0) {
         memmove(range, range + 1, (set->count - i - 1) * sizeof(*range));
         set->count--;
      }
      return true;
   }

   return false;
}

static inline bool
d3d_page_find_run(const uint8_t *page_used, uint32_t total, uint32_t used, uint32_t pages, uint32_t *first)
{
   uint32_t run = 0;

   if (total - used < pages)
      return false;

   for (uint32_t i = 0; i < total; i++) {
      run = page_used[i] ? 0 : run + 1;
      if (run == pages) {
         *first = i + 1 - pages;
         return true;
      }
   }
   return false;
}

#endif
