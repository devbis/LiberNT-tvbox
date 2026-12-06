/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Builds and validates M450_SUBMIT command buffers; no OS dependencies
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#ifndef _LIBERNT_M450_PACK_H_
#define _LIBERNT_M450_PACK_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define M450PACK_OK                 0
#define M450PACK_ERR_PARAM          (-1)
#define M450PACK_ERR_RANGE          (-2)
#define M450PACK_ERR_OVERLAP        (-3)
#define M450PACK_ERR_SPACE          (-4)

#define M450PACK_PAGE_SIZE          4096u

/* Indices into the six GP frame registers, in register order. */
enum
{
    M450PACK_GP_VS_START,
    M450PACK_GP_VS_END,
    M450PACK_GP_PLBU_START,
    M450PACK_GP_PLBU_END,
    M450PACK_GP_HEAP_START,
    M450PACK_GP_HEAP_END,
    M450PACK_GP_REG_COUNT
};

#define M450PACK_PP_FRAME_REGS      23u
#define M450PACK_PP_WB_UNITS        3u
#define M450PACK_PP_WB_REGS         12u
#define M450PACK_MAX_PP             4u
#define M450PACK_MAX_MAPPINGS       64u

#define M450PACK_MAP_READ           0x1u
#define M450PACK_MAP_WRITE          0x2u

typedef struct _M450PACK_MAP
{
    uint32_t AllocationIndex;
    uint32_t Flags;
    uint64_t GpuVa;
    uint64_t Offset;
    uint64_t Size;
    uint64_t BoSize;
} M450PACK_MAP;

typedef struct _M450PACK_GP_JOB
{
    uint32_t Regs[M450PACK_GP_REG_COUNT];
    int RunVs;
    int RunPlbu;
} M450PACK_GP_JOB;

typedef struct _M450PACK_PP_JOB
{
    uint32_t PpCount;
    uint32_t Frame[M450PACK_PP_FRAME_REGS];
    uint32_t Wb[M450PACK_PP_WB_UNITS][M450PACK_PP_WB_REGS];
    uint32_t PlbuArray[M450PACK_MAX_PP];
    uint32_t Stack[M450PACK_MAX_PP];
} M450PACK_PP_JOB;

typedef struct _M450PACK_FLIP_JOB
{
    uint32_t Restore;   /* nonzero: give the display back to the desktop */
    uint32_t Pitch;     /* bytes */
    uint32_t Width;
    uint32_t Height;
    uint32_t Overlay;   /* nonzero: show the buffer on the second display layer at X, Y; Restore then switches it off */
    uint32_t X, Y;
} M450PACK_FLIP_JOB;

size_t m450pack_size(uint32_t MapCount);

/* Buffer must hold m450pack_size(MapCount) bytes; MaxPp is the PP count the miniport reported. */
int m450pack_gp(void *Buffer, size_t Capacity, const M450PACK_GP_JOB *Job, const M450PACK_MAP *Maps, uint32_t MapCount);
int m450pack_flip(void *Buffer, size_t Capacity, const M450PACK_FLIP_JOB *Job, const M450PACK_MAP *Maps, uint32_t MapCount);
int m450pack_pp(void *Buffer, size_t Capacity, uint32_t MaxPp, const M450PACK_PP_JOB *Job, const M450PACK_MAP *Maps, uint32_t MapCount);

#ifdef __cplusplus
}
#endif

#endif
