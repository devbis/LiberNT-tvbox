/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Binary contract between the Mali user-mode driver and the miniport
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#define MALI_SUBMIT_MAGIC           0x494C414DUL    /* 'MALI' */
#define MALI_SUBMIT_VERSION         1UL
#define MALI_DMA_PACKET_MAGIC       0x504C414DUL    /* 'MALP' */
#define MALI_ESCAPE_MAGIC           0x454C414DUL    /* 'MALE' */
#define MALI_ESCAPE_ABI_VERSION     4UL
#define MALI_ESCAPE_OP_QUERY_INFO   1UL
#define MALI_ESCAPE_OP_PERF         2UL

#define MALI_PERF_CMD_START         1UL
#define MALI_PERF_CMD_DUMP          2UL
#define MALI_PERF_CMD_STOP          3UL
#define MALI_PERF_AS                3UL
#define MALI_PERF_FLAG_MASKS        0x1UL
#define MALI_PERF_MASK_JM           0
#define MALI_PERF_MASK_SHADER       1
#define MALI_PERF_MASK_TILER        2
#define MALI_PERF_MASK_L2           3
#define MALI_PERF_MASK_COUNT        4
#define MALI_PERF_GPU_VA            0x100000ULL

#define MALI_SHARE_MAGIC            0x534C414DUL    /* 'MALS' */

#define MALI_MAX_MAPPINGS           128UL
#define MALI_GPU_VA_BITS            33 /* Mali-G31 (MMU_FEATURES 0x2821) has a 33-bit GPU VA space */
#define MALI_GPU_VA_LIMIT           (1ULL << MALI_GPU_VA_BITS)
#define MALI_JOB_SLOT_COUNT         3UL

#define MALI_MAP_READ               0x1UL
#define MALI_MAP_WRITE              0x2UL
#define MALI_MAP_EXECUTE            0x4UL
#define MALI_MAP_ALL                (MALI_MAP_READ | MALI_MAP_WRITE | MALI_MAP_EXECUTE)

#define MALI_CAP_HARDWARE_READY     0x1UL
#define MALI_CAP_JOB_SUBMIT         0x2UL
#define MALI_CAP_PER_SUBMIT_MMU     0x4UL
#define MALI_CAP_PERFCNT            0x8UL

/*
 * One GPU virtual window onto part of an allocation named in the Render
 * allocation list. The miniport builds a private page table from these and
 * nothing outside them is reachable by the job chain.
 */
typedef struct _MALI_SUBMIT_MAPPING
{
    ULONG AllocationIndex;
    ULONG Flags;
    ULONGLONG GpuVa;
    ULONGLONG Offset;
    ULONGLONG Size;
} MALI_SUBMIT_MAPPING, *PMALI_SUBMIT_MAPPING;

typedef struct _MALI_SUBMIT
{
    ULONG Magic;
    ULONG Version;
    ULONG Size;
    ULONG JobSlot;
    ULONG Flags;
    ULONG MappingCount;
    ULONGLONG JobChain;
    MALI_SUBMIT_MAPPING Mappings[1];
} MALI_SUBMIT, *PMALI_SUBMIT;

typedef struct _MALI_DMA_MAPPING
{
    ULONGLONG GpuVa;
    ULONGLONG Physical;
    ULONGLONG Size;
    ULONG Flags;
    ULONG Reserved;
} MALI_DMA_MAPPING, *PMALI_DMA_MAPPING;

typedef struct _MALI_DMA_PACKET
{
    ULONG Magic;
    ULONG Size;
    ULONG JobSlot;
    ULONG MappingCount;
    ULONGLONG JobChain;
    MALI_DMA_MAPPING Mappings[MALI_MAX_MAPPINGS];
} MALI_DMA_PACKET, *PMALI_DMA_PACKET;

typedef struct _MALI_ESCAPE_INFO
{
    ULONG Magic;
    ULONG Op;
    ULONG Size;
    ULONG AbiVersion;
    LONG InitializationStatus;
    ULONG Caps;
    ULONG GpuId;
    ULONG L2Features;
    ULONG CoreFeatures;
    ULONG TilerFeatures;
    ULONG MemFeatures;
    ULONG MmuFeatures;
    ULONG AsPresent;
    ULONG JsPresent;
    ULONG ThreadMaxThreads;
    ULONG ThreadFeatures;
    ULONG ThreadMaxWorkgroup;
    ULONG ThreadMaxBarrier;
    ULONG TextureFeatures[4];
    ULONG AfbcFeatures;
    ULONG ShaderPresent;
    ULONG TilerPresent;
    ULONG L2Present;
    ULONG ScreenWidth;
    ULONG ScreenHeight;
    ULONG ScreenPitch;
} MALI_ESCAPE_INFO, *PMALI_ESCAPE_INFO;

/* Perf counter session control; Data receives DataBytes of counter blocks on a dump. */
typedef struct _MALI_ESCAPE_PERF
{
    ULONG Magic;
    ULONG Op;
    ULONG Size;
    ULONG AbiVersion;
    LONG Status;
    ULONG Cmd;
    ULONG SetSel;
    ULONG Flags;
    ULONG Masks[MALI_PERF_MASK_COUNT];
    ULONG DataBytes;
    UCHAR Data[1];
} MALI_ESCAPE_PERF, *PMALI_ESCAPE_PERF;

/* Runtime data attached to a shared buffer so the opening process learns its size. */
typedef struct _MALI_SHARE_RUNTIME
{
    ULONG Magic;
    ULONG Size;
} MALI_SHARE_RUNTIME, *PMALI_SHARE_RUNTIME;
