/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     GDI 2D speed on the screen DC: fill, blit, scroll, text, DIB read/write
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <stdio.h>

static double
Now(void)
{
    LARGE_INTEGER C, F;

    QueryPerformanceCounter(&C);
    QueryPerformanceFrequency(&F);
    return C.QuadPart * 1000.0 / F.QuadPart;
}

#define RUN(name, N, stmt) do { double T = Now(); int I; for (I = 0; I < (N); I++) { stmt; } GdiFlush(); \
    T = (Now() - T) / (N); printf("%-34s %8.2f ms  (%.1f MB/s)\n", name, T, W * H * 4 / T / 1000.0); } while (0)

int
main(void)
{
    HDC Scr = GetDC(NULL), Mem;
    int W = GetSystemMetrics(SM_CXSCREEN), H = GetSystemMetrics(SM_CYSCREEN);
    BITMAPINFO Bi = { { sizeof(BITMAPINFOHEADER), 0, 0, 1, 32, BI_RGB } };
    void *Bits = NULL;
    HBITMAP Dib, Compat;
    HDC MemC;
    HBRUSH Br = CreateSolidBrush(RGB(10, 120, 200));
    RECT R;

    setvbuf(stdout, NULL, _IONBF, 0);
    Bi.bmiHeader.biWidth = W;
    Bi.bmiHeader.biHeight = -H;
    Dib = CreateDIBSection(Scr, &Bi, DIB_RGB_COLORS, &Bits, NULL, 0);
    Mem = CreateCompatibleDC(Scr);
    SelectObject(Mem, Dib);
    Compat = CreateCompatibleBitmap(Scr, W, H);
    MemC = CreateCompatibleDC(Scr);
    SelectObject(MemC, Compat);
    printf("screen %dx%d, bpp %d\n", W, H, GetDeviceCaps(Scr, BITSPIXEL));
    R.left = 0; R.top = 0; R.right = W; R.bottom = H;

    RUN("memset DIB (CPU, cached)", 20, memset(Bits, I, (size_t)W * H * 4));
    RUN("FillRect to screen", 20, FillRect(Scr, &R, Br));
    RUN("FillRect to memory DIB", 20, FillRect(Mem, &R, Br));
    RUN("BitBlt DIB -> screen (SRCCOPY)", 20, BitBlt(Scr, 0, 0, W, H, Mem, 0, 0, SRCCOPY));
    RUN("BitBlt screen -> DIB (read FB)", 10, BitBlt(Mem, 0, 0, W, H, Scr, 0, 0, SRCCOPY));
    RUN("BitBlt screen -> screen (scroll)", 10, BitBlt(Scr, 0, 0, W, H - 100, Scr, 0, 100, SRCCOPY));
    RUN("BitBlt compat -> screen", 20, BitBlt(Scr, 0, 0, W, H, MemC, 0, 0, SRCCOPY));
    RUN("BitBlt 1/4 screen overlap", 20, BitBlt(Scr, 0, 0, W / 2, H / 2, Scr, 5, 5, SRCCOPY));
    {
        RECT Sm = { 100, 100, 116, 116 };
        double T;
        int I;

        T = Now(); for (I = 0; I < 500; I++) FillRect(Scr, &Sm, Br); GdiFlush();
        printf("%-34s %8.3f ms/op\n", "FillRect 16x16 to screen x500", (Now() - T) / 500);
        T = Now(); for (I = 0; I < 500; I++) FillRect(Mem, &Sm, Br); GdiFlush();
        printf("%-34s %8.3f ms/op\n", "FillRect 16x16 to memory x500", (Now() - T) / 500);
        T = Now(); for (I = 0; I < 200; I++) TextOutA(Mem, 10, (I * 5) % (H - 20), "Hello LiberNT 2D text", 21); GdiFlush();
        printf("%-34s %8.3f ms/op\n", "TextOut to memory x200", (Now() - T) / 200);
        T = Now(); for (I = 0; I < 500; I++) SetPixel(Scr, 50 + I % 100, 50, RGB(255, 0, 0)); GdiFlush();
        printf("%-34s %8.3f ms/op\n", "SetPixel to screen x500", (Now() - T) / 500);
    }
    RUN("TextOut x200", 5, { int K; for (K = 0; K < 200; K++) TextOutA(Scr, 10, (K * 5) % (H - 20), "Hello LiberNT 2D text", 21); });
    return 0;
}
