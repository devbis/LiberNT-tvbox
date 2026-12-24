/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Entropy given to ksecdd changes the random numbers and keeps the old key in them
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int64_t LONGLONG;
typedef int32_t NTSTATUS;
typedef size_t SIZE_T;
typedef uint8_t UCHAR, *PUCHAR, KIRQL, BOOLEAN;
typedef void VOID, *PVOID;
typedef int KSPIN_LOCK;
typedef union { struct { ULONG LowPart; int32_t HighPart; }; LONGLONG QuadPart; } LARGE_INTEGER, *PLARGE_INTEGER;
#define NTAPI
#define _In_
#define _Inout_
#define _In_reads_(Count)
#define _In_reads_bytes_(Length)
#define _Out_writes_(Count)
#define _Inout_updates_(Count)
#define TRUE 1
#define FALSE 0
#define DISPATCH_LEVEL 2
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define ASSERT assert
#define RTL_NUMBER_OF(Array) (sizeof(Array) / sizeof((Array)[0]))
#define RtlCopyMemory memcpy
#define RtlZeroMemory(Destination, Length) memset(Destination, 0, Length)
#define RtlSecureZeroMemory(Destination, Length) memset(Destination, 0, Length)
#define min(a, b) ((a) < (b) ? (a) : (b))
static int LockHeld;
static KIRQL KeGetCurrentIrql(VOID) { return 0; }
static LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER Frequency) { LARGE_INTEGER Value = { .QuadPart = 1 }; return Value; }
#define KeAcquireSpinLock(Lock, Irql) (assert(!LockHeld), (void)(Lock), LockHeld = 1, *(Irql) = 0)
#define KeReleaseSpinLock(Lock, Irql) (assert(LockHeld), LockHeld = 0, (void)(Irql))
#include "add_entropy.h"
#include "health.h"

typedef struct { UCHAR Bytes[64]; } OUTPUT;

static OUTPUT Generate(ULONG Seed, const char *First, const char *Second)
{
    OUTPUT Output;

    memset(KsecRandomKey, 0, sizeof(KsecRandomKey));
    KsecRandomKey[0] = Seed;
    KsecRandomBlockCounter = 0;
    if (First)
        KsecAddEntropy(First, strlen(First));
    if (Second)
        KsecAddEntropy(Second, strlen(Second));
    assert(KsecGenRandom(&Output, sizeof(Output)) == STATUS_SUCCESS && !LockHeld);
    return Output;
}

static int Same(OUTPUT A, OUTPUT B) { return memcmp(&A, &B, sizeof(A)) == 0; }

int main(void)
{
    static const char Long[] = "a string of more than thirty-two bytes, so that it takes two permutations";
    ULONG Words[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

    assert(Same(Generate(1, NULL, NULL), Generate(1, NULL, NULL)));
    assert(!Same(Generate(1, "x", NULL), Generate(1, NULL, NULL)));
    assert(Same(Generate(1, "x", NULL), Generate(1, "x", NULL)));
    assert(!Same(Generate(1, "x", NULL), Generate(1, "y", NULL)));
    assert(!Same(Generate(1, "x", "y"), Generate(1, "y", "x")));
    assert(!Same(Generate(1, "x", "y"), Generate(1, "y", NULL)));
    assert(!Same(Generate(1, Long, NULL), Generate(1, Long + 1, NULL)));
    /* Known data must not replace the secret key */
    assert(!Same(Generate(1, Long, NULL), Generate(2, Long, NULL)));

    assert(MesonRngIsHealthy(Words, 8));
    Words[4] = 4;
    assert(MesonRngIsHealthy(Words, 8));
    Words[5] = 4;
    assert(!MesonRngIsHealthy(Words, 8));
    memset(Words, 0, sizeof(Words));
    assert(!MesonRngIsHealthy(Words, 8));
    memset(Words, 0xFF, sizeof(Words));
    assert(!MesonRngIsHealthy(Words, 8));
    assert(!MesonRngIsHealthy(Words, 1));
    return 0;
}
