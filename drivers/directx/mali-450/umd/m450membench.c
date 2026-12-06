/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     CPU memory bandwidth (memset, memcpy, read) on cached memory, to judge the DDR speed
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#define SIZE (64u * 1024 * 1024)

static double
Now(void)
{
    LARGE_INTEGER C, F;

    QueryPerformanceCounter(&C);
    QueryPerformanceFrequency(&F);
    return C.QuadPart * 1000.0 / F.QuadPart;
}

int
main(void)
{
    uint8_t *A = VirtualAlloc(NULL, SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint8_t *B = VirtualAlloc(NULL, SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    volatile uint64_t Sum = 0;
    double T;
    int I;
    size_t J;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!A || !B)
        return 1;
    memset(A, 1, SIZE);
    memset(B, 2, SIZE);
    T = Now();
    for (I = 0; I < 5; I++)
        memset(A, I, SIZE);
    T = Now() - T;
    printf("memset: %.0f MB/s\n", 5.0 * SIZE / 1048576.0 / (T / 1000.0));
    T = Now();
    for (I = 0; I < 5; I++)
        memcpy(B, A, SIZE);
    T = Now() - T;
    printf("memcpy: %.0f MB/s (read + write)\n", 5.0 * SIZE / 1048576.0 / (T / 1000.0));
    T = Now();
    for (I = 0; I < 5; I++)
    {
        const uint64_t *P = (const uint64_t *)A;
        uint64_t S = 0;

        for (J = 0; J < SIZE / 8; J++)
            S += P[J];
        Sum += S;
    }
    T = Now() - T;
    printf("read:   %.0f MB/s\n", 5.0 * SIZE / 1048576.0 / (T / 1000.0));
    return 0;
}
