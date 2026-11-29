/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the GPU VA range set and page-run search
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>

#include "../../umd/pan_d3dkmt_va.h"

#define CHECK(c)                                                          \
   do {                                                                   \
      if (!(c)) {                                                         \
         fprintf(stderr, "va_test: %s:%d: %s\n", __FILE__, __LINE__, #c); \
         return 1;                                                        \
      }                                                                   \
   } while (0)

#define LOW_BASE 0x01000000ull
#define HW_LIMIT (1ull << 39)

int
main(void)
{
   struct d3d_va_set set = {0};
   uint64_t a, b, c;
   uint8_t pages[8] = {0};
   uint32_t first;

   CHECK(d3d_va_insert(&set, LOW_BASE, D3D_VA_LOW_END - LOW_BASE));
   CHECK(d3d_va_insert(&set, D3D_VA_LOW_END, HW_LIMIT - D3D_VA_LOW_END));
   CHECK(set.count == 2);

   CHECK(d3d_va_alloc(&set, 0x1000, true, &a) && a == LOW_BASE);
   CHECK(d3d_va_alloc(&set, 0x2000, true, &b) && b == LOW_BASE + 0x1000);

   /* Without low_only the first range that fits is used. */
   CHECK(d3d_va_alloc(&set, 0x1000, false, &c) && c == LOW_BASE + 0x3000);

   CHECK(d3d_va_insert(&set, a, 0x1000));
   CHECK(d3d_va_insert(&set, b, 0x2000));
   CHECK(d3d_va_insert(&set, c, 0x1000));
   CHECK(set.count == 2);
   CHECK(set.free[0].start == LOW_BASE && set.free[0].size == D3D_VA_LOW_END - LOW_BASE);
   CHECK(set.free[1].start == D3D_VA_LOW_END);

   /* Exhausting the low range must not spill into the high range for low-only requests. */
   CHECK(d3d_va_alloc(&set, D3D_VA_LOW_END - LOW_BASE, true, &a));
   CHECK(!d3d_va_alloc(&set, 0x1000, true, &b));
   CHECK(d3d_va_alloc(&set, 0x1000, false, &b) && b == D3D_VA_LOW_END);

   /* Freed ranges adjacent across the 4 GiB line stay separate. */
   CHECK(d3d_va_insert(&set, D3D_VA_LOW_END - 0x1000, 0x1000));
   CHECK(d3d_va_insert(&set, b, 0x1000));
   CHECK(set.count == 2);

   CHECK(!d3d_va_alloc(&set, HW_LIMIT, false, &a));
   free(set.free);

   CHECK(d3d_align_up(1, 0x1000) == 0x1000);
   CHECK(d3d_align_up(0x1000, 0x1000) == 0x1000);
   CHECK(d3d_align_up(0x1001, 0x1000) == 0x2000);

   pages[0] = pages[1] = 1;
   pages[4] = 1;
   CHECK(d3d_page_find_run(pages, 8, 3, 2, &first) && first == 2);
   CHECK(d3d_page_find_run(pages, 8, 3, 3, &first) && first == 5);
   CHECK(!d3d_page_find_run(pages, 8, 3, 4, &first));
   CHECK(!d3d_page_find_run(pages, 8, 3, 6, &first));

   puts("va_test: ok");
   return 0;
}
