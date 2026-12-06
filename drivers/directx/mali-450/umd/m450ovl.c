/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Display overlay test: a CPU-drawn buffer on VOP WIN1 moves over the desktop, then goes away
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 *   m450ovl.exe [seconds] [width height]   shows a moving gradient window; m450ovl.exe off  switches the overlay off
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m450kmt.h"

int
main(int argc, char **argv)
{
    M450KMT_DEVICE *Dev;
    M450KMT_BO Bo;
    M450KMT_STATUS Status;
    uint32_t *Px;
    uint32_t Width = 640, Height = 360, Pitch, Size, Frame = 0;
    int Seconds = 6;
    DWORD Start;
    int ScreenW = GetSystemMetrics(SM_CXSCREEN), ScreenH = GetSystemMetrics(SM_CYSCREEN);

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && strcmp(argv[1], "off") != 0)
        Seconds = atoi(argv[1]);
    if (argc > 3)
    {
        Width = (uint32_t)atoi(argv[2]);
        Height = (uint32_t)atoi(argv[3]);
    }
    Pitch = Width * 4;
    Size = (Pitch * Height + 0xFFF) & ~0xFFFu;
    Status = m450kmt_open(&Dev);
    printf("open 0x%08x, screen %dx%d\n", (unsigned)Status, ScreenW, ScreenH);
    if (!M450KMT_OK(Status))
        return 1;
    Status = m450kmt_bo_create(Dev, Size, &Bo);
    printf("bo %u bytes: 0x%08x\n", Size, (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 2;
    if (argc > 1 && strcmp(argv[1], "off") == 0)
    {
        Status = m450kmt_overlay_off(Dev, &Bo);
        printf("overlay off: 0x%08x\n", (unsigned)Status);
        m450kmt_wait_idle(Dev);
        return 0;
    }
    Status = m450kmt_bo_map(Dev, &Bo, (void **)&Px);
    printf("map %p: 0x%08x\n", (void *)Px, (unsigned)Status);
    if (Px == NULL)
        return 3;
    Start = GetTickCount();
    while (GetTickCount() - Start < (DWORD)Seconds * 1000)
    {
        uint32_t X, Y;
        uint32_t Ox = (Frame * 6) % (ScreenW - Width), Oy = (Frame * 3) % (ScreenH - Height);

        if (getenv("M450OVL_STATIC"))
            Ox = Oy = 100;

        for (Y = 0; Y < Height; Y++)
            for (X = 0; X < Width; X++)
                Px[Y * Width + X] = (X < 24 || Y < 24 || X >= Width - 24 || Y >= Height - 24) ? 0xFFFFFFFF
                                                                                           : ((((X + Frame * 4) & 0xFF) << 16) | ((Y & 0xFF) << 8) | 0xFF000040);
        Status = m450kmt_overlay(Dev, &Bo, Pitch, Width, Height, Ox, Oy);
        if (!M450KMT_OK(Status) && Frame == 0)
            printf("overlay: 0x%08x\n", (unsigned)Status);
        Frame++;
        Sleep(30);
    }
    Status = m450kmt_overlay_off(Dev, &Bo);
    printf("overlay off: 0x%08x after %u frames\n", (unsigned)Status, Frame);
    m450kmt_wait_idle(Dev);
    return 0;
}
