/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test of the runtime-resource pending window
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>

#include "../../umd/pan_d3dkmt_pending.h"

static int failures;

#define CHECK(expr)                                                       \
   do {                                                                   \
      if (!(expr)) {                                                      \
         printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #expr);            \
         failures++;                                                      \
      }                                                                   \
   } while (0)

int
main(void)
{
   struct d3d_pending p = {0};
   struct d3d_pending surface = {.width = 640, .height = 480, .pitch = 2560, .bits_per_pixel = 32, .d3d_format = 21};
   int rt1, rt2;

   CHECK(!d3d_pending_begin_create(&p, NULL, NULL));
   CHECK(!d3d_pending_wants_create(&p));

   CHECK(d3d_pending_begin_create(&p, &rt1, &surface));
   CHECK(d3d_pending_wants_create(&p));
   CHECK(!d3d_pending_wants_open(&p));
   CHECK(p.has_surface && p.pitch == 2560 && p.runtime_resource == &rt1);
   CHECK(!d3d_pending_begin_create(&p, &rt2, NULL));
   CHECK(!d3d_pending_begin_open(&p, &rt2, 7, 4096));
   d3d_pending_consume(&p);
   CHECK(!d3d_pending_wants_create(&p));
   CHECK(d3d_pending_end(&p));
   CHECK(!p.active);

   CHECK(d3d_pending_begin_create(&p, &rt2, NULL));
   CHECK(!p.has_surface);
   CHECK(!d3d_pending_end(&p));

   CHECK(!d3d_pending_begin_open(&p, &rt1, 0, 4096));
   CHECK(!d3d_pending_begin_open(&p, &rt1, 7, 0));
   CHECK(d3d_pending_begin_open(&p, &rt1, 7, 4096));
   CHECK(d3d_pending_wants_open(&p) && !d3d_pending_wants_create(&p));
   CHECK(p.allocation == 7 && p.size == 4096);
   d3d_pending_consume(&p);
   CHECK(!d3d_pending_wants_open(&p));
   CHECK(d3d_pending_end(&p));

   CHECK(!d3d_pending_end(&p));

   {
      uint8_t data[D3D_PENDING_BLOB_MAX + 1] = {1, 2, 3};

      CHECK(!d3d_pending_set_blob(&p, data, 3));
      CHECK(d3d_pending_begin_create(&p, &rt1, NULL));
      CHECK(!d3d_pending_set_blob(&p, NULL, 3));
      CHECK(!d3d_pending_set_blob(&p, data, 0));
      CHECK(!d3d_pending_set_blob(&p, data, D3D_PENDING_BLOB_MAX + 1));
      CHECK(d3d_pending_set_blob(&p, data, 3));
      CHECK(p.blob_size == 3 && p.blob[2] == 3);
      d3d_pending_consume(&p);
      CHECK(!d3d_pending_set_blob(&p, data, 3));
      CHECK(d3d_pending_end(&p));
      CHECK(p.blob_size == 0 && p.blob[2] == 0);
      CHECK(d3d_pending_begin_open(&p, &rt1, 7, 4096));
      CHECK(!d3d_pending_set_blob(&p, data, 3));
      CHECK(!d3d_pending_end(&p));
   }

   printf(failures ? "pending_test: %d failures\n" : "pending_test: OK\n", failures);
   return failures != 0;
}
