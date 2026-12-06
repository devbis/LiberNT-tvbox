/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     On-screen OpenGL demo for the lima ICD: a spinning cube and triangle for a few seconds, reports FPS
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int WIDTH = 640;
static int HEIGHT = 480;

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

/* GLSL entry points (loaded through wglGetProcAddress), for the ALU-heavy test modes. */
typedef unsigned int GLuintX;
typedef char GLcharX;
typedef GLuintX (APIENTRY *PFN_CreateShader)(unsigned int);
typedef void (APIENTRY *PFN_ShaderSource)(GLuintX, int, const GLcharX *const *, const int *);
typedef void (APIENTRY *PFN_CompileShader)(GLuintX);
typedef GLuintX (APIENTRY *PFN_CreateProgram)(void);
typedef void (APIENTRY *PFN_AttachShader)(GLuintX, GLuintX);
typedef void (APIENTRY *PFN_LinkProgram)(GLuintX);
typedef void (APIENTRY *PFN_UseProgram)(GLuintX);
typedef void (APIENTRY *PFN_GetShaderiv)(GLuintX, unsigned int, int *);
typedef void (APIENTRY *PFN_GetShaderInfoLog)(GLuintX, int, int *, GLcharX *);
typedef int (APIENTRY *PFN_GetUniformLocation)(GLuintX, const GLcharX *);
typedef void (APIENTRY *PFN_Uniform1f)(int, float);

static int
BuildHeavyProgram(int Iterations)
{
    PFN_CreateShader CreateShader = (PFN_CreateShader)wglGetProcAddress("glCreateShader");
    PFN_ShaderSource ShaderSource = (PFN_ShaderSource)wglGetProcAddress("glShaderSource");
    PFN_CompileShader CompileShader = (PFN_CompileShader)wglGetProcAddress("glCompileShader");
    PFN_CreateProgram CreateProgram = (PFN_CreateProgram)wglGetProcAddress("glCreateProgram");
    PFN_AttachShader AttachShader = (PFN_AttachShader)wglGetProcAddress("glAttachShader");
    PFN_LinkProgram LinkProgram = (PFN_LinkProgram)wglGetProcAddress("glLinkProgram");
    PFN_UseProgram UseProgram = (PFN_UseProgram)wglGetProcAddress("glUseProgram");
    PFN_GetShaderiv GetShaderiv = (PFN_GetShaderiv)wglGetProcAddress("glGetShaderiv");
    PFN_GetShaderInfoLog GetShaderInfoLog = (PFN_GetShaderInfoLog)wglGetProcAddress("glGetShaderInfoLog");
    static char Fs[1024];
    const char *Vs = "void main(){ gl_Position = gl_Vertex; gl_TexCoord[0] = gl_Vertex * 0.5 + 0.5; }";
    const char *FsPtr = Fs, *VsPtr = Vs;
    GLuintX V, F, P;
    int Ok = 0;
    char Log[512];

    if (!CreateShader || !ShaderSource || !CompileShader || !CreateProgram || !AttachShader || !LinkProgram || !UseProgram)
        return 0;
    /* Dependent sin/cos chain: Iterations x (2 transcendental + a few mul/add) per pixel, no texture reads. */
    _snprintf(Fs, sizeof(Fs),
              "void main(){ vec2 p = gl_TexCoord[0].xy; float a = p.x; float b = p.y;"
              " for (int i = 0; i < %d; i++) { a = sin(a * 1.7 + b) * 0.5 + 0.5; b = cos(b * 1.3 + a) * 0.5 + 0.5; }"
              " gl_FragColor = vec4(a, b, a * b, 1.0); }", Iterations);
    V = CreateShader(0x8B31);   /* GL_VERTEX_SHADER */
    F = CreateShader(0x8B30);   /* GL_FRAGMENT_SHADER */
    ShaderSource(V, 1, &VsPtr, NULL);
    CompileShader(V);
    ShaderSource(F, 1, &FsPtr, NULL);
    CompileShader(F);
    GetShaderiv(F, 0x8B81, &Ok);   /* GL_COMPILE_STATUS */
    if (!Ok)
    {
        Log[0] = 0;
        GetShaderInfoLog(F, sizeof(Log), NULL, Log);
        printf("fragment shader failed: %s\n", Log);
        return 0;
    }
    P = CreateProgram();
    AttachShader(P, V);
    AttachShader(P, F);
    LinkProgram(P);
    UseProgram(P);
    return 1;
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

    SetProcessDPIAware(); /* a fullscreen frame must be as large as the real desktop, not the DPI-scaled one */
    LARGE_INTEGER Freq, T0, T1, T2;
    double RenderMs = 0.0, SwapMs = 0.0;

    if (argc > 1)
        freopen(argv[1], "w", stdout);
    if (argc > 2)
        Seconds = (DWORD)atoi(argv[2]);
    if (argc > 3)
        Mode = atoi(argv[3]); /* 0 normal, 1 no SwapBuffers (render only), 2 clear + SwapBuffers only, 3 clear only */
    if (argc > 4 && atoi(argv[4]) == 1)
    {
        WIDTH = GetSystemMetrics(SM_CXSCREEN); /* fullscreen: the frame is as large as the desktop, so it can be flipped */
        HEIGHT = GetSystemMetrics(SM_CYSCREEN);
    }
    else if (argc > 4 && atoi(argv[4]) > 1)
    {
        WIDTH = atoi(argv[4]); /* a 16:9 window of this width (scaling test) */
        HEIGHT = WIDTH * 9 / 16;
    }
    QueryPerformanceFrequency(&Freq);
    setvbuf(stdout, NULL, _IONBF, 0);

    memset(&Class, 0, sizeof(Class));
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "m450gldemo";
    Class.hCursor = LoadCursorA(NULL, IDC_ARROW);
    RegisterClassA(&Class);
    Window = CreateWindowExA(0, "m450gldemo", "Mali-450 OpenGL", WS_POPUP | WS_VISIBLE, WIDTH == 640 ? 100 : 0, WIDTH == 640 ? 100 : 0, WIDTH, HEIGHT, NULL, NULL,
                             Class.hInstance, NULL);
    printf("window %p\n", (void *)Window);
    Dc = GetDC(Window);
    memset(&Pfd, 0, sizeof(Pfd));
    Pfd.nSize = sizeof(Pfd);
    Pfd.nVersion = 1;
    Pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Pfd.iPixelType = PFD_TYPE_RGBA;
    Pfd.cColorBits = 32;
    Pfd.cDepthBits = getenv("M450_NODEPTH") ? 0 : 24;
    Format = ChoosePixelFormat(Dc, &Pfd);
    SetPixelFormat(Dc, Format, &Pfd);
    Rc = wglCreateContext(Dc);
    printf("wglCreateContext %p, MakeCurrent %d\n", (void *)Rc, Rc ? wglMakeCurrent(Dc, Rc) : 0);
    if (Rc == NULL)
        return 1;
    printf("GL_RENDERER: %s\nGL_VERSION: %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));

    if (getenv("M450_NOVSYNC"))
    {
        typedef BOOL(WINAPI * SwapIntervalFn)(int);
        SwapIntervalFn SwapInterval = (SwapIntervalFn)wglGetProcAddress("wglSwapIntervalEXT");

        printf("wglSwapIntervalEXT %p -> %d\n", (void *)SwapInterval, SwapInterval ? SwapInterval(0) : -1);
    }
    glViewport(0, 0, WIDTH, HEIGHT);
    if (!getenv("M450_NODEPTH"))
        glEnable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.6 * WIDTH / HEIGHT, 0.6 * WIDTH / HEIGHT, -0.6, 0.6, 1.5, 20.0);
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
        if (Mode == 2 || Mode == 3)
            goto Present;
        if (Mode == 6 || Mode == 7)
        {
            static int Ready;

            if (!Ready)
            {
                Ready = BuildHeavyProgram(Mode == 6 ? 12 : 4);
                printf("heavy shader (%d iterations): %s\n", Mode == 6 ? 12 : 4, Ready ? "ok" : "FAILED");
                if (!Ready)
                    return 3;
            }
            glDisable(GL_DEPTH_TEST);
            glBegin(GL_TRIANGLES);
            glVertex2f(-1.0f, -1.0f);
            glVertex2f(1.0f, -1.0f);
            glVertex2f(-1.0f, 1.0f);
            glVertex2f(1.0f, -1.0f);
            glVertex2f(1.0f, 1.0f);
            glVertex2f(-1.0f, 1.0f);
            glEnd();
            goto Present;
        }
        if (Mode == 4 || Mode == 5)
        {
            /* 4: clear and one tiny triangle (a job with almost no pixels); 5: a full-screen quad, depth test off */
            glDisable(GL_DEPTH_TEST);
            glMatrixMode(GL_PROJECTION);
            glLoadIdentity();
            glMatrixMode(GL_MODELVIEW);
            glLoadIdentity();
            glBegin(GL_TRIANGLES);
            glColor3f(1.0f, 0.2f, 0.2f);
            if (Mode == 4)
            {
                glVertex2f(-0.99f, -0.99f);
                glVertex2f(-0.98f, -0.99f);
                glVertex2f(-0.99f, -0.98f);
            }
            else
            {
                glVertex2f(-1.0f, -1.0f);
                glVertex2f(1.0f, -1.0f);
                glVertex2f(-1.0f, 1.0f);
                glVertex2f(1.0f, -1.0f);
                glVertex2f(1.0f, 1.0f);
                glVertex2f(-1.0f, 1.0f);
            }
            glEnd();
            goto Present;
        }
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
        if (!getenv("M450_NOFINISH"))
            glFinish();
        QueryPerformanceCounter(&T1);
        if (Mode != 1 && Mode != 3 && Mode != 4 && Mode != 5 && Mode != 6 && Mode != 7)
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
