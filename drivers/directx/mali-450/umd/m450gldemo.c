/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     On-screen OpenGL demo for the lima ICD: a spinning cube and triangle for a few seconds, reports FPS
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

#define WIDTH 640
#define HEIGHT 480

static void
Cube(void)
{
    static const float V[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                  {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}};
    static const int F[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {2, 3, 7, 6}, {1, 2, 6, 5}, {0, 3, 7, 4}};
    static const float C[6][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, 0, 1}, {0, 1, 1}};
    int Face, Vertex;

    glBegin(GL_QUADS);
    for (Face = 0; Face < 6; Face++)
    {
        glColor3fv(C[Face]);
        for (Vertex = 0; Vertex < 4; Vertex++)
            glVertex3fv(V[F[Face][Vertex]]);
    }
    glEnd();
}

int
main(int argc, char **argv)
{
    WNDCLASSA Class;
    HWND Window;
    HDC Dc;
    HGLRC Rc;
    PIXELFORMATDESCRIPTOR Pfd;
    DWORD Start, Now, Frames = 0, Seconds = 10;
    int Format, Mode = 0;
    float Angle = 0.0f;
    LARGE_INTEGER Freq, T0, T1, T2;
    double RenderMs = 0.0, SwapMs = 0.0;

    if (argc > 1)
        freopen(argv[1], "w", stdout);
    if (argc > 2)
        Seconds = (DWORD)atoi(argv[2]);
    if (argc > 3)
        Mode = atoi(argv[3]); /* 0 normal, 1 no SwapBuffers (render only), 2 clear + SwapBuffers only */
    QueryPerformanceFrequency(&Freq);
    setvbuf(stdout, NULL, _IONBF, 0);

    memset(&Class, 0, sizeof(Class));
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "m450gldemo";
    Class.hCursor = LoadCursorA(NULL, IDC_ARROW);
    RegisterClassA(&Class);
    Window = CreateWindowExA(0, "m450gldemo", "Mali-450 OpenGL", WS_POPUP | WS_VISIBLE, 100, 100, WIDTH, HEIGHT, NULL, NULL,
                             Class.hInstance, NULL);
    printf("window %p\n", (void *)Window);
    Dc = GetDC(Window);
    memset(&Pfd, 0, sizeof(Pfd));
    Pfd.nSize = sizeof(Pfd);
    Pfd.nVersion = 1;
    Pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Pfd.iPixelType = PFD_TYPE_RGBA;
    Pfd.cColorBits = 32;
    Pfd.cDepthBits = 24;
    Format = ChoosePixelFormat(Dc, &Pfd);
    SetPixelFormat(Dc, Format, &Pfd);
    Rc = wglCreateContext(Dc);
    printf("wglCreateContext %p, MakeCurrent %d\n", (void *)Rc, Rc ? wglMakeCurrent(Dc, Rc) : 0);
    if (Rc == NULL)
        return 1;
    printf("GL_RENDERER: %s\nGL_VERSION: %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));

    glViewport(0, 0, WIDTH, HEIGHT);
    glEnable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.8, 0.8, -0.6, 0.6, 1.5, 20.0);
    glMatrixMode(GL_MODELVIEW);

    Start = GetTickCount();
    do
    {
        MSG Msg;

        while (PeekMessageA(&Msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageA(&Msg);
        QueryPerformanceCounter(&T0);
        glClearColor(0.10f, 0.15f, 0.30f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (Mode == 2)
            goto Present;
        glLoadIdentity();
        glTranslatef(-1.3f, 0.0f, -6.0f);
        glRotatef(Angle, 0.3f, 1.0f, 0.2f);
        Cube();
        glLoadIdentity();
        glTranslatef(1.6f, 0.0f, -6.0f);
        glRotatef(-Angle * 1.5f, 0.0f, 0.0f, 1.0f);
        glBegin(GL_TRIANGLES);
        glColor3f(1.0f, 0.2f, 0.2f);
        glVertex2f(-1.0f, -0.8f);
        glColor3f(0.2f, 1.0f, 0.2f);
        glVertex2f(1.0f, -0.8f);
        glColor3f(0.2f, 0.4f, 1.0f);
        glVertex2f(0.0f, 1.0f);
        glEnd();
Present:
        glFinish();
        QueryPerformanceCounter(&T1);
        if (Mode != 1)
            SwapBuffers(Dc);
        QueryPerformanceCounter(&T2);
        RenderMs += (T1.QuadPart - T0.QuadPart) * 1000.0 / Freq.QuadPart;
        SwapMs += (T2.QuadPart - T1.QuadPart) * 1000.0 / Freq.QuadPart;
        Angle += 2.0f;
        Frames++;
        Now = GetTickCount();
    } while (Now - Start < Seconds * 1000);

    printf("mode %d: %lu frames in %lu ms: %.1f fps (GL error %x)\n", Mode, Frames, Now - Start,
           Frames * 1000.0 / (Now - Start), glGetError());
    printf("  per frame: render + glFinish %.1f ms, SwapBuffers %.1f ms\n", RenderMs / Frames, SwapMs / Frames);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(Rc);
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    return 0;
}
