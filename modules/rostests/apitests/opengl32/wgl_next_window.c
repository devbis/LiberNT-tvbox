/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Every OpenGL window that a process opens after another one reaches the screen
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <windows.h>
#include <dwmapi.h>
#include <GL/gl.h>
#include <wine/test.h>

#define WINDOW_LEFT 64
#define WINDOW_TOP 64
#define WINDOW_SIZE 256
#define MAX_FRAMES 60

static COLORREF ScreenPixel(void)
{
    HDC hdc = GetDC(NULL);
    COLORREF Color = GetPixel(hdc, WINDOW_LEFT + WINDOW_SIZE / 2, WINDOW_TOP + WINDOW_SIZE / 2);

    ReleaseDC(NULL, hdc);
    return Color;
}

static void DrawFrames(HDC hdc, UINT Index, COLORREF Expected)
{
    GLubyte Pixel[4] = { 0 };
    COLORREF Color = CLR_INVALID;
    UINT Frame;
    MSG Msg;

    glClearColor(GetRValue(Expected) / 255.0f, GetGValue(Expected) / 255.0f, GetBValue(Expected) / 255.0f, 1.0f);
    for (Frame = 0; Frame < MAX_FRAMES && Color != Expected; Frame++)
    {
        while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&Msg);
        glClear(GL_COLOR_BUFFER_BIT);
        if (Frame == 0)
        {
            glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, Pixel);
            ok(RGB(Pixel[0], Pixel[1], Pixel[2]) == Expected, "window %u: drew %02x%02x%02x\n", Index, Pixel[0], Pixel[1], Pixel[2]);
        }
        ok(SwapBuffers(hdc), "window %u: SwapBuffers failed: %lu\n", Index, GetLastError());
        DwmFlush();
        Color = ScreenPixel();
    }
    ok(Color == Expected, "window %u: the screen shows %06lx after %u frames, expected %06lx\n", Index, Color, Frame, Expected);
}

static void TestWindow(UINT Index, COLORREF Expected)
{
    PIXELFORMATDESCRIPTOR Format = { sizeof(Format), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    HGLRC Context;
    HWND hWnd;
    HDC hdc;

    hWnd = CreateWindowExW(WS_EX_TOPMOST, L"static", NULL, WS_POPUP | WS_VISIBLE, WINDOW_LEFT, WINDOW_TOP, WINDOW_SIZE, WINDOW_SIZE, NULL, NULL, NULL, NULL);
    ok(hWnd != NULL, "window %u: CreateWindowEx failed: %lu\n", Index, GetLastError());
    if (!hWnd)
        return;
    hdc = GetDC(hWnd);
    ok(SetPixelFormat(hdc, ChoosePixelFormat(hdc, &Format), &Format), "window %u: SetPixelFormat failed: %lu\n", Index, GetLastError());
    Context = wglCreateContext(hdc);
    ok(Context != NULL, "window %u: wglCreateContext failed: %lu\n", Index, GetLastError());
    if (Context && wglMakeCurrent(hdc, Context))
    {
        if (Index == 0)
            trace("renderer %s\n", (const char *)glGetString(GL_RENDERER));
        DrawFrames(hdc, Index, Expected);
        wglMakeCurrent(NULL, NULL);
    }
    if (Context)
        wglDeleteContext(Context);
    ReleaseDC(hWnd, hdc);
    DestroyWindow(hWnd);
}

START_TEST(wgl_next_window)
{
    static const COLORREF Colors[] = { RGB(255, 0, 0), RGB(0, 255, 0), RGB(0, 0, 255) };
    BOOL Composed = FALSE;
    UINT Index;

    if (FAILED(DwmIsCompositionEnabled(&Composed)) || !Composed)
    {
        skip("the desktop is not composed\n");
        return;
    }
    for (Index = 0; Index < ARRAYSIZE(Colors); Index++)
        TestWindow(Index, Colors[Index]);
}
