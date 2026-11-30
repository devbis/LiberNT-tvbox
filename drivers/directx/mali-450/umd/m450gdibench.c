/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     GDI blit micro benchmark: how long one SetDIBitsToDevice / BitBlt of a given size takes on this desktop
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>

static double
Ms(LARGE_INTEGER A, LARGE_INTEGER B, LARGE_INTEGER F)
{
    return (B.QuadPart - A.QuadPart) * 1000.0 / F.QuadPart;
}

int
main(int argc, char **argv)
{
    static const int Sizes[][2] = {{64, 64}, {160, 120}, {320, 240}, {640, 480}, {1280, 720}};
    WNDCLASSA Class;
    HWND Window;
    HDC Dc, Mem;
    HBITMAP Dib, Old;
    BITMAPINFO Bmi;
    void *Bits = NULL;
    static unsigned char Buf[1280 * 720 * 4];
    LARGE_INTEGER F, T0, T1;
    int S, I, N = 20;

    if (argc > 1)
        freopen(argv[1], "w", stdout);
    setvbuf(stdout, NULL, _IONBF, 0);
    QueryPerformanceFrequency(&F);
    memset(&Class, 0, sizeof(Class));
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "m450gdibench";
    RegisterClassA(&Class);
    Window = CreateWindowExA(0, "m450gdibench", "gdi", WS_POPUP | WS_VISIBLE, 0, 0, 1280, 720, NULL, NULL,
                             Class.hInstance, NULL);
    Dc = GetDC(Window);
    printf("window %p, DC %p, desktop %dx%d, %d bpp\n", (void *)Window, (void *)Dc, GetSystemMetrics(SM_CXSCREEN),
           GetSystemMetrics(SM_CYSCREEN), GetDeviceCaps(Dc, BITSPIXEL));
    memset(&Bmi, 0, sizeof(Bmi));
    Bmi.bmiHeader.biSize = sizeof(Bmi.bmiHeader);
    Bmi.bmiHeader.biWidth = 1280;
    Bmi.bmiHeader.biHeight = -720;
    Bmi.bmiHeader.biPlanes = 1;
    Bmi.bmiHeader.biBitCount = 32;
    Bmi.bmiHeader.biCompression = BI_RGB;
    memset(Buf, 0x80, sizeof(Buf));
    Dib = CreateDIBSection(Dc, &Bmi, DIB_RGB_COLORS, &Bits, NULL, 0);
    Mem = CreateCompatibleDC(Dc);
    Old = SelectObject(Mem, Dib);
    if (Bits)
        memset(Bits, 0x40, 1280 * 720 * 4);

    for (S = 0; S < (int)(sizeof(Sizes) / sizeof(Sizes[0])); S++)
    {
        int W = Sizes[S][0], H = Sizes[S][1];
        double A, B;

        QueryPerformanceCounter(&T0);
        for (I = 0; I < N; I++)
            SetDIBitsToDevice(Dc, 0, 0, W, H, 0, 0, 0, H, Buf, &Bmi, DIB_RGB_COLORS);
        GdiFlush();
        QueryPerformanceCounter(&T1);
        A = Ms(T0, T1, F) / N;
        QueryPerformanceCounter(&T0);
        for (I = 0; I < N; I++)
            BitBlt(Dc, 0, 0, W, H, Mem, 0, 0, SRCCOPY);
        GdiFlush();
        QueryPerformanceCounter(&T1);
        B = Ms(T0, T1, F) / N;
        printf("%4dx%-4d  SetDIBitsToDevice %7.2f ms (%6.1f MB/s)   BitBlt %7.2f ms (%6.1f MB/s)\n", W, H, A,
               W * H * 4 / 1048576.0 / (A / 1000.0), B, W * H * 4 / 1048576.0 / (B / 1000.0));
    }
    SelectObject(Mem, Old);
    DeleteObject(Dib);
    DeleteDC(Mem);
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    return 0;
}
