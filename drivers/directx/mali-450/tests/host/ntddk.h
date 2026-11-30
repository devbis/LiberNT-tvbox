/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Minimal ntddk.h shim so the page-table code builds as a host test
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#define _In_
#define _Out_
#define _Inout_
#define _In_reads_(x)
#define VOID void
#define TRUE 1
#define FALSE 0
#define NULL_PTR ((void *)0)
#define APC_LEVEL 1
#define ASSERT(x) assert(x)

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef ULONGLONG *PULONGLONG;
typedef ULONG *PULONG;
typedef unsigned char UCHAR, *PUCHAR;
typedef int BOOLEAN;
typedef int32_t NTSTATUS;
typedef size_t SIZE_T;
typedef union _PHYSICAL_ADDRESS { int64_t QuadPart; } PHYSICAL_ADDRESS;

#define STATUS_SUCCESS                  ((NTSTATUS)0)
#define STATUS_INVALID_PARAMETER        ((NTSTATUS)0xC000000D)
#define STATUS_INSUFFICIENT_RESOURCES   ((NTSTATUS)0xC000009A)
#define STATUS_OBJECT_NAME_COLLISION    ((NTSTATUS)0xC0000035)
#define STATUS_DEVICE_BUSY              ((NTSTATUS)0x80000011)
#define STATUS_DEVICE_NOT_READY         ((NTSTATUS)0xC00000A3)
#define STATUS_INVALID_DEVICE_STATE     ((NTSTATUS)0xC0000184)

typedef enum { MmNonCached } MEMORY_CACHING_TYPE;

#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define KeMemoryBarrier() __sync_synchronize()

static inline int KeGetCurrentIrql(void) { return 0; }

/* Fake physical addresses live in 32 bits: they are offsets into a static pool plus a fixed base. */
#define HOST_PHYS_BASE 0x10000000ULL
static unsigned char host_pool[1 << 20] __attribute__((aligned(4096)));
static size_t host_pool_used;

static inline void *
MmAllocateContiguousMemorySpecifyCache(SIZE_T size, PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high,
                                       PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache)
{
    void *p;
    (void)low; (void)high; (void)boundary; (void)cache;
    if (host_pool_used + size > sizeof(host_pool))
        return NULL;
    p = host_pool + host_pool_used;
    host_pool_used += size;
    return p;
}

static inline void
MmFreeContiguousMemorySpecifyCache(void *base, SIZE_T size, MEMORY_CACHING_TYPE cache)
{
    (void)base; (void)size; (void)cache;
    host_pool_used = 0;
}

static inline PHYSICAL_ADDRESS
MmGetPhysicalAddress(void *base)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (int64_t)(HOST_PHYS_BASE + ((unsigned char *)base - host_pool));
    return pa;
}
