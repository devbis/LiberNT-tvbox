/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     OpenGL smoke test for the Mesa lima ICD: clear and a triangle, read back with glReadPixels
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

#define SIZE 64

static LONG WINAPI
CrashFilter(EXCEPTION_POINTERS *Info)
{
    HMODULE Icd = GetModuleHandleA("mesa_gallium.dll");
    unsigned long long Pc = (unsigned long long)(ULONG_PTR)Info->ExceptionRecord->ExceptionAddress;

    printf("CRASH: code %08lx at %p (mesa_gallium base %p, rva 0x%llx), info %p %p\n",
           Info->ExceptionRecord->ExceptionCode, Info->ExceptionRecord->ExceptionAddress, (void *)Icd,
           Icd ? Pc - (unsigned long long)(ULONG_PTR)Icd : 0ULL,
           (void *)Info->ExceptionRecord->ExceptionInformation[0], (void *)Info->ExceptionRecord->ExceptionInformation[1]);
#if defined(_M_ARM64) || defined(__aarch64__)
    printf("  lr %p  sp %p  x0 %p x1 %p\n", (void *)Info->ContextRecord->Lr, (void *)Info->ContextRecord->Sp,
           (void *)Info->ContextRecord->X[0], (void *)Info->ContextRecord->X[1]);
    printf("  lr rva 0x%llx\n", Icd ? (unsigned long long)Info->ContextRecord->Lr - (unsigned long long)(ULONG_PTR)Icd : 0ULL);
#endif
    ExitProcess(99);
    return EXCEPTION_EXECUTE_HANDLER;
}

static void
Pixel(const unsigned char *Rgba, int X, int Y, unsigned char *Out)
{
    memcpy(Out, Rgba + (Y * SIZE + X) * 4, 4);
}

int
main(void)
{
    WNDCLASSA Class;
    HWND Window;
    HDC Dc;
    HGLRC Rc;
    PIXELFORMATDESCRIPTOR Pfd;
    int Format;
    static unsigned char Buffer[SIZE * SIZE * 4];
    unsigned char C[4], T[4];
    unsigned Match = 0, I;

    setvbuf(stdout, NULL, _IONBF, 0);
    SetUnhandledExceptionFilter(CrashFilter);
    printf("start\n");
    memset(&Class, 0, sizeof(Class));
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "m450gltest";
    RegisterClassA(&Class);
    Window = CreateWindowExA(0, "m450gltest", "m450", WS_POPUP, 0, 0, SIZE, SIZE, NULL, NULL, Class.hInstance, NULL);
    printf("window: %p\n", (void *)Window);
    if (Window == NULL)
        return 1;
    Dc = GetDC(Window);

    memset(&Pfd, 0, sizeof(Pfd));
    Pfd.nSize = sizeof(Pfd);
    Pfd.nVersion = 1;
    Pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Pfd.iPixelType = PFD_TYPE_RGBA;
    Pfd.cColorBits = 32;
    Pfd.cDepthBits = 24;
    Format = ChoosePixelFormat(Dc, &Pfd);
    printf("ChoosePixelFormat: %d, SetPixelFormat: %d\n", Format, SetPixelFormat(Dc, Format, &Pfd));
    Rc = wglCreateContext(Dc);
    printf("wglCreateContext: %p, MakeCurrent: %d\n", (void *)Rc, Rc ? wglMakeCurrent(Dc, Rc) : 0);
    if (Rc == NULL)
        return 2;
    printf("GL_VENDOR   : %s\n", (const char *)glGetString(GL_VENDOR));
    printf("GL_RENDERER : %s\n", (const char *)glGetString(GL_RENDERER));
    printf("GL_VERSION  : %s\n", (const char *)glGetString(GL_VERSION));

    printf("glViewport\n");
    glViewport(0, 0, SIZE, SIZE);
    printf("glClearColor\n");
    glClearColor(0.2f, 0.6f, 0.8f, 1.0f);
    printf("glClear\n");
    glClear(GL_COLOR_BUFFER_BIT);
    printf("glFinish\n");
    glFinish();
    printf("glFinish done\n");
    memset(Buffer, 0, sizeof(Buffer));
    printf("glReadPixels (error %x)\n", glGetError());
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, Buffer);
    printf("glReadPixels done (error %x)\n", glGetError());
    for (I = 0; I < SIZE * SIZE; I++)
    {
        if (memcmp(Buffer + I * 4, Buffer, 4) == 0)
            Match++;
    }
    Pixel(Buffer, 32, 32, C);
    printf("clear: pixel(32,32) = %02x %02x %02x %02x; %u of %u pixels equal pixel(0,0)\n", C[0], C[1], C[2], C[3], Match,
           SIZE * SIZE);
    printf("CLEAR: %s\n", (C[0] == 0x33 && C[1] == 0x99 && C[2] == 0xcc && Match == SIZE * SIZE) ? "PASS" : "FAIL");

    /* A red triangle over the clear colour: needs the GP vertex path and the PP fragment path. */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(1.0f, 0.0f, 0.0f);
    glBegin(GL_TRIANGLES);
    glVertex2f(-0.8f, -0.8f);
    glVertex2f(0.8f, -0.8f);
    glVertex2f(0.0f, 0.8f);
    glEnd();
    glFinish();
    memset(Buffer, 0, sizeof(Buffer));
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, Buffer);
    Pixel(Buffer, 32, 24, T);
    Pixel(Buffer, 2, 62, C);
    printf("triangle: pixel(32,24) = %02x %02x %02x %02x (expect ff 00 00 ff); corner = %02x %02x %02x %02x (expect 33 99 cc ff)\n",
           T[0], T[1], T[2], T[3], C[0], C[1], C[2], C[3]);
    printf("TRIANGLE: %s\n", (T[0] == 0xff && T[1] == 0 && T[2] == 0 && C[0] == 0x33 && C[1] == 0x99) ? "PASS" : "FAIL");

    SwapBuffers(Dc);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(Rc);
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    return 0;
}
