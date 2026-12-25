/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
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
#define VOID void
typedef void *PVOID;
#define TRUE 1
#define FALSE 0
#define NULL_PTR ((void *)0)
#define APC_LEVEL 1
#define ASSERT(x) assert(x)

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef ULONGLONG *PULONGLONG;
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

typedef enum { MmNonCached, MmCached } MEMORY_CACHING_TYPE;

#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define KeMemoryBarrier() __sync_synchronize()

static inline int KeGetCurrentIrql(void) { return 0; }

/* The fake physical address of an allocation is its pointer value. */
static inline void *
MmAllocateContiguousMemorySpecifyCache(SIZE_T size, PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high,
                                       PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache)
{
    (void)low; (void)high; (void)boundary; (void)cache;
    return aligned_alloc(4096, size);
}

static inline void
MmFreeContiguousMemorySpecifyCache(void *base, SIZE_T size, MEMORY_CACHING_TYPE cache)
{
    (void)size; (void)cache;
    free(base);
}

static inline PHYSICAL_ADDRESS
MmGetPhysicalAddress(void *base)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (int64_t)(uintptr_t)base;
    return pa;
}
