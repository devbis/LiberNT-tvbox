/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     One-shot window tying the next BO created or imported to a D3D runtime resource
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef PAN_D3DKMT_PENDING_H
#define PAN_D3DKMT_PENDING_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define D3D_PENDING_BLOB_MAX 64

struct d3d_pending
{
   bool active;
   bool open;
   bool consumed;
   bool has_surface;
   void *runtime_resource;
   uint32_t width;
   uint32_t height;
   uint32_t pitch;
   uint32_t bits_per_pixel;
   uint32_t d3d_format;
   bool primary;
   uint32_t vidpn_source_id;
   uint32_t allocation;
   uint32_t size;
   uint32_t blob_size;
   uint8_t blob[D3D_PENDING_BLOB_MAX];
};

static inline bool
d3d_pending_wants_create(const struct d3d_pending *p)
{
   return p->active && !p->open && !p->consumed;
}

/* The caller serializes access. */
static inline bool
d3d_pending_begin_create(struct d3d_pending *p, void *runtime_resource, const struct d3d_pending *surface)
{
   if (p->active || !runtime_resource)
      return false;
   memset(p, 0, sizeof(*p));
   p->active = true;
   p->runtime_resource = runtime_resource;
   if (surface) {
      p->has_surface = true;
      p->width = surface->width;
      p->height = surface->height;
      p->pitch = surface->pitch;
      p->bits_per_pixel = surface->bits_per_pixel;
      p->d3d_format = surface->d3d_format;
      p->primary = surface->primary;
      p->vidpn_source_id = surface->vidpn_source_id;
   }
   return true;
}

/* Resource-level data a later OpenResource in another process reads back. */
static inline bool
d3d_pending_set_blob(struct d3d_pending *p, const void *data, uint32_t size)
{
   if (!d3d_pending_wants_create(p) || !data || !size || size > D3D_PENDING_BLOB_MAX)
      return false;
   memcpy(p->blob, data, size);
   p->blob_size = size;
   return true;
}

static inline bool
d3d_pending_begin_open(struct d3d_pending *p, void *runtime_resource, uint32_t allocation, uint32_t size)
{
   if (p->active || !runtime_resource || !allocation || !size)
      return false;
   memset(p, 0, sizeof(*p));
   p->active = true;
   p->open = true;
   p->runtime_resource = runtime_resource;
   p->allocation = allocation;
   p->size = size;
   return true;
}


static inline bool
d3d_pending_wants_open(const struct d3d_pending *p)
{
   return p->active && p->open && !p->consumed;
}

static inline void
d3d_pending_consume(struct d3d_pending *p)
{
   p->consumed = true;
}

/* Returns whether a BO consumed the window. */
static inline bool
d3d_pending_end(struct d3d_pending *p)
{
   bool consumed = p->active && p->consumed;

   memset(p, 0, sizeof(*p));
   return consumed;
}

#endif
