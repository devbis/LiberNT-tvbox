/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Scanout flip test without lima: two full-screen buffers filled by the CPU are flipped to the display
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 *   m450flipraw.exe [seconds]   flips between a red and a blue screen, then restores the desktop
 *   m450flipraw.exe restore     only gives the display back to the desktop (use this over telnet after a crash)
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m450kmt.h"

static void
Fill(uint32_t *Px, uint32_t Width, uint32_t Height, uint32_t Pitch, uint32_t Color, uint32_t Marker)
{
    uint32_t X, Y;

    for (Y = 0; Y < Height; Y++)
    {
        uint32_t *Row = (uint32_t *)((uint8_t *)Px + (size_t)Y * Pitch);

        for (X = 0; X < Width; X++)
            Row[X] = (X < 160 && Y < 90) ? Marker : Color;   /* a white corner marks the buffer */
    }
}

int
main(int argc, char **argv)
{
    M450KMT_DEVICE *Dev;
    M450KMT_BO Bo[2];
    M450KMT_STATUS Status;
    void *Cpu[2];
    uint32_t Width = (uint32_t)GetSystemMetrics(SM_CXSCREEN);
    uint32_t Height = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
    uint32_t Pitch = Width * 4;
    uint32_t Size = (Pitch * Height + 0xFFF) & ~0xFFFu;
    int Seconds = 6, I, Frames = 0;
    DWORD Start;

    setvbuf(stdout, NULL, _IONBF, 0);
    Status = m450kmt_open(&Dev);
    printf("open 0x%08x, screen %ux%u pitch %u\n", (unsigned)Status, Width, Height, Pitch);
    if (!M450KMT_OK(Status))
        return 1;
    Status = m450kmt_bo_create(Dev, Size, &Bo[0]);
    if (M450KMT_OK(Status))
        Status = m450kmt_bo_create(Dev, Size, &Bo[1]);
    printf("create 2 x %u bytes: 0x%08x\n", Size, (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 2;
    if (argc > 1 && strcmp(argv[1], "restore") == 0)
    {
        Status = m450kmt_flip_restore(Dev, &Bo[0]);
        printf("restore: 0x%08x\n", (unsigned)Status);
        Status = m450kmt_wait_idle(Dev);
        return 0;
    }
    if (argc > 1)
        Seconds = atoi(argv[1]);

    Status = m450kmt_bo_map(Dev, &Bo[0], &Cpu[0]);
    if (M450KMT_OK(Status))
        Status = m450kmt_bo_map(Dev, &Bo[1], &Cpu[1]);
    printf("map: 0x%08x\n", (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 3;
    Fill(Cpu[0], Width, Height, Pitch, 0xFFFF0000, 0xFFFFFFFF);   /* red */
    Fill(Cpu[1], Width, Height, Pitch, 0xFF0000FF, 0xFFFFFF00);   /* blue */

    Start = GetTickCount();
    for (I = 0; GetTickCount() - Start < (DWORD)Seconds * 1000; I++)
    {
        Status = m450kmt_flip(Dev, &Bo[I & 1], Pitch, Width, Height);
        if (I == 0 || !M450KMT_OK(Status))
            printf("flip %d: 0x%08x\n", I, (unsigned)Status);
        if (!M450KMT_OK(Status))
            break;
        Status = m450kmt_wait_idle(Dev);
        Frames++;
        Sleep(500);   /* a slow toggle so it can be watched; the flip itself takes one frame */
    }
    printf("%d flips in %lu ms\n", Frames, (unsigned long)(GetTickCount() - Start));

    /* Throughput of back-to-back flips (no sleep): one per frame period at 60 Hz */
    Start = GetTickCount();
    for (I = 0; I < 120; I++)
    {
        Status = m450kmt_flip(Dev, &Bo[I & 1], Pitch, Width, Height);
        if (!M450KMT_OK(Status))
            break;
        (void)m450kmt_wait_idle(Dev);
    }
    printf("120 back-to-back flips: %lu ms (%.1f per second), status 0x%08x\n", (unsigned long)(GetTickCount() - Start),
           120 * 1000.0 / (GetTickCount() - Start), (unsigned)Status);

    Status = m450kmt_flip_restore(Dev, &Bo[0]);
    printf("restore: 0x%08x\n", (unsigned)Status);
    (void)m450kmt_wait_idle(Dev);
    m450kmt_close(Dev);
    return 0;
}
