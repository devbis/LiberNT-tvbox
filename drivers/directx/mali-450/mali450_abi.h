/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Binary contract between a Mali-450 user-mode driver and the miniport
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include "mali450_regs.h"

#define M450_SUBMIT_MAGIC           0x3035344DUL    /* 'M450' */
#define M450_SUBMIT_VERSION         1UL
#define M450_DMA_PACKET_MAGIC       0x5035344DUL    /* 'M45P' */
#define M450_ESCAPE_MAGIC           0x4535344DUL    /* 'M45E' */
#define M450_ESCAPE_ABI_VERSION     1UL

#define M450_KIND_GP                1UL
#define M450_KIND_PP                2UL

#define M450_MAX_MAPPINGS           64UL
#define M450_GPU_VA_LIMIT           0xFFF00000ULL

#define M450_MAP_READ               0x1UL
#define M450_MAP_WRITE              0x2UL
#define M450_MAP_ALL                (M450_MAP_READ | M450_MAP_WRITE)

#define M450_CAP_HARDWARE_READY     0x1UL
#define M450_CAP_JOB_SUBMIT         0x2UL

#define M450_GP_FLAG_VS             0x1UL
#define M450_GP_FLAG_PLBU           0x2UL

typedef struct _M450_SUBMIT_MAPPING
{
    ULONG AllocationIndex;
    ULONG Flags;
    ULONGLONG GpuVa;
    ULONGLONG Offset;
    ULONGLONG Size;
} M450_SUBMIT_MAPPING, *PM450_SUBMIT_MAPPING;

/*
 * One GP or PP job. The GP frame carries the VS and PLBU command list
 * bounds and the PLBU heap; the PP frame is the raw frame register file.
 */
typedef struct _M450_JOB
{
    ULONG Kind;
    ULONG Flags;
    ULONG GpFrame[M450_GP_FRAME_REG_COUNT];
    ULONG PpCount;
    ULONG PpFrame[M450_PP_FRAME_REG_COUNT];
    ULONG PpWb[M450_PP_WB_COUNT][M450_PP_WB_REG_COUNT];
    ULONG PpPlbuArray[M450_MAX_PP];
    ULONG PpStack[M450_MAX_PP];
} M450_JOB, *PM450_JOB;

typedef struct _M450_SUBMIT
{
    ULONG Magic;
    ULONG Version;
    ULONG Size;
    ULONG MappingCount;
    M450_JOB Job;
    M450_SUBMIT_MAPPING Mappings[1];
} M450_SUBMIT, *PM450_SUBMIT;

typedef struct _M450_DMA_MAPPING
{
    ULONGLONG GpuVa;
    ULONGLONG Physical;
    ULONGLONG Size;
    ULONG Flags;
    ULONG Reserved;
} M450_DMA_MAPPING, *PM450_DMA_MAPPING;

typedef struct _M450_DMA_PACKET
{
    ULONG Magic;
    ULONG Size;
    ULONG MappingCount;
    ULONG Reserved;
    M450_JOB Job;
    M450_DMA_MAPPING Mappings[M450_MAX_MAPPINGS];
} M450_DMA_PACKET, *PM450_DMA_PACKET;

typedef struct _M450_ESCAPE_INFO
{
    ULONG Magic;
    ULONG Size;
    ULONG AbiVersion;
    LONG InitializationStatus;
    ULONG Caps;
    ULONG GpVersion;
    ULONG PpVersion;
    ULONG PpCount;
    ULONG L2Size;
    ULONG ScreenWidth;
    ULONG ScreenHeight;
    ULONG ScreenPitch;
} M450_ESCAPE_INFO, *PM450_ESCAPE_INFO;
