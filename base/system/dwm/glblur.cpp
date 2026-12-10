/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Backdrop blur on an OpenGL GPU for a compositor that renders in software
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * The software Direct3D renderer pays for a blur with CPU time. A Mali GPU has no Direct3D
 * driver but runs OpenGL 2.1, so a separate thread blurs captured texels there. The thread
 * owns the only OpenGL context, handles one blur at a time and hands the result back later;
 * the compositor shows the previous result until the new one arrives.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glblur.h"

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_BGRA_EXT 0x80E1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_LINEAR 0x2601
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_PROJECTION 0x1701
#define GL_MODELVIEW 0x1700
#define GL_QUADS 0x0007
#define GL_BLEND 0x0BE2
#define GL_RENDERER 0x1F01
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_UNPACK_ALIGNMENT 0x0CF5

#define GLB_MAX_KEYS        8
#define GLB_MAX_RADIUS      24
#define GLB_MAX_PROGRAMS    8

typedef unsigned int GLuint;
typedef unsigned int GLenum;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef double GLdouble;
typedef unsigned char GLubyte;
typedef char GLchar;

typedef HGLRC (WINAPI *WglCreateContextProc)(HDC);
typedef BOOL (WINAPI *WglMakeCurrentProc)(HDC, HGLRC);
typedef BOOL (WINAPI *WglDeleteContextProc)(HGLRC);
typedef PROC (WINAPI *WglGetProcAddressProc)(LPCSTR);

typedef const GLubyte *(WINAPI *GlGetStringProc)(GLenum);
typedef void (WINAPI *GlGenTexturesProc)(GLsizei, GLuint *);
typedef void (WINAPI *GlBindTextureProc)(GLenum, GLuint);
typedef void (WINAPI *GlTexParameteriProc)(GLenum, GLenum, GLint);
typedef void (WINAPI *GlTexImage2DProc)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
typedef void (WINAPI *GlTexSubImage2DProc)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
typedef void (WINAPI *GlCopyTexSubImage2DProc)(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
typedef void (WINAPI *GlReadPixelsProc)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
typedef void (WINAPI *GlViewportProc)(GLint, GLint, GLsizei, GLsizei);
typedef void (WINAPI *GlMatrixModeProc)(GLenum);
typedef void (WINAPI *GlLoadIdentityProc)(void);
typedef void (WINAPI *GlOrthoProc)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
typedef void (WINAPI *GlEnableProc)(GLenum);
typedef void (WINAPI *GlBeginProc)(GLenum);
typedef void (WINAPI *GlEndProc)(void);
typedef void (WINAPI *GlTexCoord2fProc)(GLfloat, GLfloat);
typedef void (WINAPI *GlVertex2fProc)(GLfloat, GLfloat);
typedef void (WINAPI *GlFinishProc)(void);
typedef void (WINAPI *GlPixelStoreiProc)(GLenum, GLint);

typedef GLuint (WINAPI *GlCreateShaderProc)(GLenum);
typedef void (WINAPI *GlShaderSourceProc)(GLuint, GLsizei, const GLchar **, const GLint *);
typedef void (WINAPI *GlCompileShaderProc)(GLuint);
typedef void (WINAPI *GlGetShaderivProc)(GLuint, GLenum, GLint *);
typedef GLuint (WINAPI *GlCreateProgramProc)(void);
typedef void (WINAPI *GlAttachShaderProc)(GLuint, GLuint);
typedef void (WINAPI *GlLinkProgramProc)(GLuint);
typedef void (WINAPI *GlGetProgramivProc)(GLuint, GLenum, GLint *);
typedef void (WINAPI *GlUseProgramProc)(GLuint);
typedef GLint (WINAPI *GlGetUniformLocationProc)(GLuint, const GLchar *);
typedef void (WINAPI *GlUniform1iProc)(GLint, GLint);
typedef void (WINAPI *GlUniform2fProc)(GLint, GLfloat, GLfloat);
typedef void (WINAPI *GlDeleteShaderProc)(GLuint);

struct GlFunctions
{
    WglCreateContextProc wglCreateContext;
    WglMakeCurrentProc wglMakeCurrent;
    WglDeleteContextProc wglDeleteContext;
    WglGetProcAddressProc wglGetProcAddress;
    GlGetStringProc glGetString;
    GlGenTexturesProc glGenTextures;
    GlBindTextureProc glBindTexture;
    GlTexParameteriProc glTexParameteri;
    GlTexImage2DProc glTexImage2D;
    GlTexSubImage2DProc glTexSubImage2D;
    GlCopyTexSubImage2DProc glCopyTexSubImage2D;
    GlReadPixelsProc glReadPixels;
    GlViewportProc glViewport;
    GlMatrixModeProc glMatrixMode;
    GlLoadIdentityProc glLoadIdentity;
    GlOrthoProc glOrtho;
    GlEnableProc glEnable;
    GlEnableProc glDisable;
    GlBeginProc glBegin;
    GlEndProc glEnd;
    GlTexCoord2fProc glTexCoord2f;
    GlVertex2fProc glVertex2f;
    GlFinishProc glFinish;
    GlPixelStoreiProc glPixelStorei;
    GlCreateShaderProc glCreateShader;
    GlShaderSourceProc glShaderSource;
    GlCompileShaderProc glCompileShader;
    GlGetShaderivProc glGetShaderiv;
    GlCreateProgramProc glCreateProgram;
    GlAttachShaderProc glAttachShader;
    GlLinkProgramProc glLinkProgram;
    GlGetProgramivProc glGetProgramiv;
    GlUseProgramProc glUseProgram;
    GlGetUniformLocationProc glGetUniformLocation;
    GlUniform1iProc glUniform1i;
    GlUniform2fProc glUniform2f;
    GlDeleteShaderProc glDeleteShader;
};

struct BlurProgram
{
    ULONG Radius;
    GLuint Program;
    GLint StepLocation;
};

struct BlurResult
{
    BOOL Ready;
    LONG Width, Height;
    ULONG *Pixels;
    SIZE_T Capacity;
};

enum WorkerState
{
    WorkerIdle,
    WorkerStarting,
    WorkerReady,
    WorkerFailed
};

static CRITICAL_SECTION g_Lock;
static LONG g_LockState; /* 0 unset, 1 being set, 2 set */
static volatile LONG g_State = WorkerIdle;
static HANDLE g_Wake;
static HANDLE g_StopEvent;
static HANDLE g_Thread;

/* guarded by g_Lock */
static BOOL g_JobPending;
static BOOL g_JobRunning;
static ULONG g_JobKey;
static LONG g_JobWidth, g_JobHeight;
static ULONG g_JobRadius;
static ULONG *g_JobPixels;
static SIZE_T g_JobCapacity;
static BlurResult g_Results[GLB_MAX_KEYS];

static void
EnsureLock(void)
{
    if (g_LockState == 2)
        return;
    if (InterlockedCompareExchange(&g_LockState, 1, 0) == 0)
    {
        InitializeCriticalSection(&g_Lock);
        InterlockedExchange(&g_LockState, 2);
        return;
    }
    while (g_LockState != 2)
        Sleep(1);
}

static BOOL
GlBlurEnabled(void)
{
    WCHAR Text[8];
    HKEY Key;

    if (GetEnvironmentVariableW(L"DWM_GL_BLUR", Text, ARRAYSIZE(Text)) != 0)
        return Text[0] != L'0';
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ReactOS\\DWM", 0, KEY_QUERY_VALUE, &Key) == ERROR_SUCCESS)
    {
        DWORD Value = 1, Type = 0, Size = sizeof(Value);
        LONG Error = RegQueryValueExW(Key, L"GlBlur", NULL, &Type, (BYTE *)&Value, &Size);

        RegCloseKey(Key);
        if (Error == ERROR_SUCCESS && Type == REG_DWORD)
            return Value != 0;
    }
    return TRUE;
}

static GlFunctions Gl;

static BOOL
LoadOpenGl(void)
{
    HMODULE Library = LoadLibraryW(L"opengl32.dll");

    if (Library == NULL)
        return FALSE;
#define W(Name, Type) do { Gl.Name = (Type)GetProcAddress(Library, #Name); if (Gl.Name == NULL) return FALSE; } while (0)
    W(wglCreateContext, WglCreateContextProc);
    W(wglMakeCurrent, WglMakeCurrentProc);
    W(wglDeleteContext, WglDeleteContextProc);
    W(wglGetProcAddress, WglGetProcAddressProc);
    W(glGetString, GlGetStringProc);
    W(glGenTextures, GlGenTexturesProc);
    W(glBindTexture, GlBindTextureProc);
    W(glTexParameteri, GlTexParameteriProc);
    W(glTexImage2D, GlTexImage2DProc);
    W(glTexSubImage2D, GlTexSubImage2DProc);
    W(glCopyTexSubImage2D, GlCopyTexSubImage2DProc);
    W(glReadPixels, GlReadPixelsProc);
    W(glViewport, GlViewportProc);
    W(glMatrixMode, GlMatrixModeProc);
    W(glLoadIdentity, GlLoadIdentityProc);
    W(glOrtho, GlOrthoProc);
    W(glEnable, GlEnableProc);
    W(glDisable, GlEnableProc);
    W(glBegin, GlBeginProc);
    W(glEnd, GlEndProc);
    W(glTexCoord2f, GlTexCoord2fProc);
    W(glVertex2f, GlVertex2fProc);
    W(glFinish, GlFinishProc);
    W(glPixelStorei, GlPixelStoreiProc);
#undef W
    return TRUE;
}

static BOOL
LoadShaderFunctions(void)
{
#define E(Name, Type) do { Gl.Name = (Type)Gl.wglGetProcAddress(#Name); if (Gl.Name == NULL) return FALSE; } while (0)
    E(glCreateShader, GlCreateShaderProc);
    E(glShaderSource, GlShaderSourceProc);
    E(glCompileShader, GlCompileShaderProc);
    E(glGetShaderiv, GlGetShaderivProc);
    E(glCreateProgram, GlCreateProgramProc);
    E(glAttachShader, GlAttachShaderProc);
    E(glLinkProgram, GlLinkProgramProc);
    E(glGetProgramiv, GlGetProgramivProc);
    E(glUseProgram, GlUseProgramProc);
    E(glGetUniformLocation, GlGetUniformLocationProc);
    E(glUniform1i, GlUniform1iProc);
    E(glUniform2f, GlUniform2fProc);
    E(glDeleteShader, GlDeleteShaderProc);
#undef E
    return TRUE;
}

static const char g_VertexSource[] =
    "void main() { gl_TexCoord[0] = gl_MultiTexCoord0; gl_Position = ftransform(); }\n";

static GLuint
CompileShader(GLenum Type, const char *Source)
{
    GLuint Shader = Gl.glCreateShader(Type);
    GLint Status = 0;

    Gl.glShaderSource(Shader, 1, &Source, NULL);
    Gl.glCompileShader(Shader);
    Gl.glGetShaderiv(Shader, GL_COMPILE_STATUS, &Status);
    if (!Status)
    {
        Gl.glDeleteShader(Shader);
        return 0;
    }
    return Shader;
}

/* A triangle kernel of 2 * Radius + 1 taps: two boxes in a row, which a GLES2-class fragment
 * unit runs without dynamic loops because Radius is a constant of each program. */
static BOOL
BuildProgram(ULONG Radius, BlurProgram *Out)
{
    char Source[640];
    GLuint Vertex, Fragment, Program;
    GLint Status = 0;
    int Length;

    Length = _snprintf(Source, sizeof(Source),
        "uniform sampler2D Tex;\n"
        "uniform vec2 Step;\n"
        "void main() {\n"
        "  vec4 Sum = vec4(0.0);\n"
        "  for (int I = -%u; I <= %u; I++) {\n"
        "    float W = %u.0 - abs(float(I));\n"
        "    Sum += texture2D(Tex, gl_TexCoord[0].xy + Step * float(I)) * W;\n"
        "  }\n"
        "  gl_FragColor = Sum / %u.0;\n"
        "}\n",
        Radius, Radius, Radius + 1, (Radius + 1) * (Radius + 1));
    if (Length <= 0 || Length >= (int)sizeof(Source))
        return FALSE;

    Vertex = CompileShader(GL_VERTEX_SHADER, g_VertexSource);
    Fragment = CompileShader(GL_FRAGMENT_SHADER, Source);
    if (Vertex == 0 || Fragment == 0)
        return FALSE;
    Program = Gl.glCreateProgram();
    Gl.glAttachShader(Program, Vertex);
    Gl.glAttachShader(Program, Fragment);
    Gl.glLinkProgram(Program);
    Gl.glGetProgramiv(Program, GL_LINK_STATUS, &Status);
    if (!Status)
        return FALSE;
    Out->Radius = Radius;
    Out->Program = Program;
    Out->StepLocation = Gl.glGetUniformLocation(Program, "Step");
    return TRUE;
}

static LRESULT CALLBACK
GlWindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    return DefWindowProcW(Window, Message, WParam, LParam);
}

static BOOL
SetUpContext(HDC *DcOut, HWND *WindowOut, HGLRC *ContextOut)
{
    WNDCLASSW Class = {};
    PIXELFORMATDESCRIPTOR Format = {};
    HWND Window;
    HDC Dc;
    HGLRC Context;
    int Index, Width = GetSystemMetrics(SM_CXSCREEN), Height = GetSystemMetrics(SM_CYSCREEN);
    const char *Renderer;

    if (Width <= 0 || Height <= 0)
        return FALSE;
    Class.lpfnWndProc = GlWindowProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"DwmGlBlur";
    if (!RegisterClassW(&Class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return FALSE;
    /* Never shown: the window only gives the OpenGL surface a size. */
    Window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"DwmGlBlur", L"", WS_POPUP,
                             0, 0, Width, Height, NULL, NULL, Class.hInstance, NULL);
    if (Window == NULL)
        return FALSE;
    Dc = GetDC(Window);
    Format.nSize = sizeof(Format);
    Format.nVersion = 1;
    Format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Format.iPixelType = PFD_TYPE_RGBA;
    Format.cColorBits = 32;
    Index = ChoosePixelFormat(Dc, &Format);
    if (Index == 0 || !SetPixelFormat(Dc, Index, &Format))
        return FALSE;
    Context = Gl.wglCreateContext(Dc);
    if (Context == NULL || !Gl.wglMakeCurrent(Dc, Context))
        return FALSE;
    Renderer = (const char *)Gl.glGetString(GL_RENDERER);
    if (Renderer == NULL || strstr(Renderer, "Mali") == NULL)
    {
        OutputDebugStringA("DWM: GL blur disabled, the OpenGL renderer is not a Mali GPU\n");
        return FALSE;
    }
    if (!LoadShaderFunctions())
        return FALSE;
    *DcOut = Dc;
    *WindowOut = Window;
    *ContextOut = Context;
    return TRUE;
}

struct GlState
{
    GLuint Source, Middle;
    LONG Width, Height;
    BlurProgram Programs[GLB_MAX_PROGRAMS];
    ULONG ProgramCount;
    ULONG Next;
};

static void
SetUpTexture(GLuint Texture, LONG Width, LONG Height)
{
    Gl.glBindTexture(GL_TEXTURE_2D, Texture);
    Gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    Gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    Gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    Gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, Width, Height, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, NULL);
}

static BlurProgram *
FindProgram(GlState *State, ULONG Radius)
{
    ULONG Index;

    for (Index = 0; Index < State->ProgramCount; ++Index)
        if (State->Programs[Index].Radius == Radius)
            return &State->Programs[Index];
    /* Past the cache size a radius replaces the oldest program, which is only leaked in the driver. */
    Index = State->ProgramCount < GLB_MAX_PROGRAMS ? State->ProgramCount++ : State->Next++ % GLB_MAX_PROGRAMS;
    if (!BuildProgram(Radius, &State->Programs[Index]))
    {
        if (Index == State->ProgramCount - 1)
            --State->ProgramCount;
        return NULL;
    }
    return &State->Programs[Index];
}

static void
RunJob(GlState *State, ULONG Key, const ULONG *Source, LONG Width, LONG Height, ULONG Radius, ULONG *Out)
{
    BlurProgram *Program = FindProgram(State, Radius);

    if (Program == NULL)
        return;
    /* The textures match the capture exactly so the clamp at their edges is the blur's edge. */
    if (State->Width != Width || State->Height != Height)
    {
        State->Width = Width;
        State->Height = Height;
        SetUpTexture(State->Source, Width, Height);
        SetUpTexture(State->Middle, Width, Height);
    }

    Gl.glUseProgram(Program->Program);
    Gl.glViewport(0, 0, Width, Height);
    Gl.glMatrixMode(GL_PROJECTION);
    Gl.glLoadIdentity();
    Gl.glOrtho(0, 1, 0, 1, -1, 1);
    Gl.glMatrixMode(GL_MODELVIEW);
    Gl.glLoadIdentity();

    Gl.glBindTexture(GL_TEXTURE_2D, State->Source);
    Gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, Width, Height, GL_BGRA_EXT, GL_UNSIGNED_BYTE, Source);
    Gl.glUniform2f(Program->StepLocation, 1.0f / State->Width, 0.0f);
    Gl.glBegin(GL_QUADS);
    Gl.glTexCoord2f(0, 0); Gl.glVertex2f(0, 0);
    Gl.glTexCoord2f(1, 0); Gl.glVertex2f(1, 0);
    Gl.glTexCoord2f(1, 1); Gl.glVertex2f(1, 1);
    Gl.glTexCoord2f(0, 1); Gl.glVertex2f(0, 1);
    Gl.glEnd();
    Gl.glBindTexture(GL_TEXTURE_2D, State->Middle);
    Gl.glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, Width, Height);

    Gl.glUniform2f(Program->StepLocation, 0.0f, 1.0f / State->Height);
    Gl.glBegin(GL_QUADS);
    Gl.glTexCoord2f(0, 0); Gl.glVertex2f(0, 0);
    Gl.glTexCoord2f(1, 0); Gl.glVertex2f(1, 0);
    Gl.glTexCoord2f(1, 1); Gl.glVertex2f(1, 1);
    Gl.glTexCoord2f(0, 1); Gl.glVertex2f(0, 1);
    Gl.glEnd();
    Gl.glReadPixels(0, 0, Width, Height, GL_BGRA_EXT, GL_UNSIGNED_BYTE, Out);
    (void)Key;
}

static DWORD WINAPI
GlWorker(LPVOID Parameter)
{
    GlState State = {};
    HDC Dc = NULL;
    HWND Window = NULL;
    HGLRC Context = NULL;
    ULONG *Local = NULL, *Output = NULL;
    SIZE_T LocalCapacity = 0, OutputCapacity = 0;

    (void)Parameter;
    if (!LoadOpenGl() || !SetUpContext(&Dc, &Window, &Context))
    {
        OutputDebugStringA("DWM: GL blur disabled, no usable OpenGL context\n");
        InterlockedExchange(&g_State, WorkerFailed);
        return 0;
    }
    Gl.glGenTextures(1, &State.Source);
    Gl.glGenTextures(1, &State.Middle);
    Gl.glPixelStorei(GL_PACK_ALIGNMENT, 4);
    Gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    Gl.glEnable(GL_TEXTURE_2D);
    Gl.glDisable(GL_BLEND);
    OutputDebugStringA("DWM: GL blur running on the Mali GPU\n");
    InterlockedExchange(&g_State, WorkerReady);

    for (;;)
    {
        ULONG Key, Radius;
        LONG Width, Height;
        SIZE_T Pixels;

        HANDLE Handles[2] = {g_Wake, g_StopEvent};

        if (WaitForMultipleObjects(2, Handles, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
            break;
        EnterCriticalSection(&g_Lock);
        if (!g_JobPending)
        {
            LeaveCriticalSection(&g_Lock);
            continue;
        }
        Key = g_JobKey;
        Width = g_JobWidth;
        Height = g_JobHeight;
        Radius = g_JobRadius;
        Pixels = (SIZE_T)Width * Height;
        if (Pixels > LocalCapacity)
        {
            ULONG *Grown = (ULONG *)realloc(Local, Pixels * sizeof(ULONG));

            if (Grown != NULL)
            {
                Local = Grown;
                LocalCapacity = Pixels;
            }
        }
        if (Pixels <= LocalCapacity)
            memcpy(Local, g_JobPixels, Pixels * sizeof(ULONG));
        g_JobPending = FALSE;
        g_JobRunning = TRUE;
        LeaveCriticalSection(&g_Lock);

        if (Pixels > OutputCapacity)
        {
            ULONG *Grown = (ULONG *)realloc(Output, Pixels * sizeof(ULONG));

            if (Grown != NULL)
            {
                Output = Grown;
                OutputCapacity = Pixels;
            }
        }
        if (Pixels <= LocalCapacity && Pixels <= OutputCapacity)
        {
            RunJob(&State, Key, Local, Width, Height, Radius, Output);

            EnterCriticalSection(&g_Lock);
            {
                BlurResult *Result = &g_Results[Key % GLB_MAX_KEYS];

                if (Pixels > Result->Capacity)
                {
                    ULONG *Grown = (ULONG *)realloc(Result->Pixels, Pixels * sizeof(ULONG));

                    if (Grown != NULL)
                    {
                        Result->Pixels = Grown;
                        Result->Capacity = Pixels;
                    }
                }
                if (Pixels <= Result->Capacity)
                {
                    memcpy(Result->Pixels, Output, Pixels * sizeof(ULONG));
                    Result->Width = Width;
                    Result->Height = Height;
                    Result->Ready = TRUE;
                }
            }
            LeaveCriticalSection(&g_Lock);
        }
        EnterCriticalSection(&g_Lock);
        g_JobRunning = FALSE;
        LeaveCriticalSection(&g_Lock);
    }

    /* The Mali holds its context until it is deleted, and a system shutdown waits for that. */
    Gl.glFinish();
    Gl.wglMakeCurrent(NULL, NULL);
    Gl.wglDeleteContext(Context);
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    free(Local);
    free(Output);
    EnterCriticalSection(&g_Lock);
    g_JobPending = FALSE;
    g_JobRunning = FALSE;
    {
        ULONG Index;

        for (Index = 0; Index < GLB_MAX_KEYS; ++Index)
            g_Results[Index].Ready = FALSE;
    }
    LeaveCriticalSection(&g_Lock);
    OutputDebugStringA("DWM: GL blur stopped\n");
    return 0;
}

extern "C" BOOL
DwmGlBlurAvailable(void)
{
    LONG State = g_State;

    if (State == WorkerReady)
        return TRUE;
    if (State != WorkerIdle)
        return FALSE;
    if (InterlockedCompareExchange(&g_State, WorkerStarting, WorkerIdle) != WorkerIdle)
        return FALSE;
    if (!GlBlurEnabled())
    {
        InterlockedExchange(&g_State, WorkerFailed);
        return FALSE;
    }
    EnsureLock();
    g_Wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_Thread = (g_Wake != NULL && g_StopEvent != NULL) ? CreateThread(NULL, 0, GlWorker, NULL, 0, NULL) : NULL;
    if (g_Thread == NULL)
        InterlockedExchange(&g_State, WorkerFailed);
    return FALSE;
}

extern "C" BOOL
DwmGlBlurBusy(void)
{
    BOOL Busy;

    if (g_State != WorkerReady)
        return TRUE;
    EnterCriticalSection(&g_Lock);
    Busy = g_JobPending || g_JobRunning;
    LeaveCriticalSection(&g_Lock);
    return Busy;
}

extern "C" BOOL
DwmGlBlurSubmit(ULONG Key, const ULONG *Pixels, LONG Width, LONG Height, ULONG Radius)
{
    SIZE_T Count;
    BOOL Accepted = FALSE;

    if (g_State != WorkerReady || Pixels == NULL || Width <= 0 || Height <= 0 || Radius == 0)
        return FALSE;
    if (Radius > GLB_MAX_RADIUS)
        Radius = GLB_MAX_RADIUS;
    Count = (SIZE_T)Width * Height;
    EnterCriticalSection(&g_Lock);
    if (!g_JobPending && !g_JobRunning)
    {
        if (Count > g_JobCapacity)
        {
            ULONG *Grown = (ULONG *)realloc(g_JobPixels, Count * sizeof(ULONG));

            if (Grown != NULL)
            {
                g_JobPixels = Grown;
                g_JobCapacity = Count;
            }
        }
        if (Count <= g_JobCapacity)
        {
            memcpy(g_JobPixels, Pixels, Count * sizeof(ULONG));
            g_JobKey = Key;
            g_JobWidth = Width;
            g_JobHeight = Height;
            g_JobRadius = Radius;
            g_JobPending = TRUE;
            Accepted = TRUE;
        }
    }
    LeaveCriticalSection(&g_Lock);
    if (Accepted)
        SetEvent(g_Wake);
    return Accepted;
}

extern "C" BOOL
DwmGlBlurTake(ULONG Key, ULONG *Pixels, SIZE_T MaxPixels, LONG *Width, LONG *Height)
{
    BOOL Taken = FALSE;
    BlurResult *Result;

    if (g_State != WorkerReady || Pixels == NULL || Width == NULL || Height == NULL)
        return FALSE;
    Result = &g_Results[Key % GLB_MAX_KEYS];
    EnterCriticalSection(&g_Lock);
    if (Result->Ready && (SIZE_T)Result->Width * Result->Height <= MaxPixels)
    {
        memcpy(Pixels, Result->Pixels, (SIZE_T)Result->Width * Result->Height * sizeof(ULONG));
        *Width = Result->Width;
        *Height = Result->Height;
        Result->Ready = FALSE;
        Taken = TRUE;
    }
    LeaveCriticalSection(&g_Lock);
    return Taken;
}

extern "C" void
DwmGlBlurShutdown(void)
{
    HANDLE Thread;

    if (g_State != WorkerReady && g_State != WorkerStarting)
        return;
    Thread = (HANDLE)InterlockedExchangePointer((PVOID *)&g_Thread, NULL);
    if (Thread == NULL)
        return;
    SetEvent(g_StopEvent);
    WaitForSingleObject(Thread, 5000);
    CloseHandle(Thread);
    CloseHandle(g_Wake);
    CloseHandle(g_StopEvent);
    g_Wake = g_StopEvent = NULL;
    /* A compositor that comes back starts a new worker. */
    InterlockedExchange(&g_State, WorkerIdle);
}
