/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Prints what the lima OpenGL ICD offers and which framebuffer object layouts are complete
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_DEPTH_COMPONENT16 0x81A5
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_BGRA 0x80E1
#define GL_DEPTH_TEST_UNUSED 0
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#define GL_MAX_COLOR_ATTACHMENTS 0x8CDF
#define GL_MAX_DRAW_BUFFERS 0x8824

typedef void(WINAPI *PGEN)(GLsizei, GLuint *);
typedef void(WINAPI *PBIND)(GLenum, GLuint);
typedef void(WINAPI *PTEX2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void(WINAPI *PRBS)(GLenum, GLenum, GLsizei, GLsizei);
typedef void(WINAPI *PRBA)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum(WINAPI *PSTATUS)(GLenum);

static PGEN GenFb, GenRb;
static PBIND BindFb, BindRb;
static PTEX2D FbTex;
static PRBS RbStorage;
static PRBA FbRb;
static PSTATUS Status;

static void
Try(const char *Name, GLenum Internal, GLenum Format, GLenum Type, GLenum DepthFormat)
{
    GLuint Fb = 0, Tex = 0, Rb = 0;
    GLenum St;

    glGetError();
    glGenTextures(1, &Tex);
    glBindTexture(GL_TEXTURE_2D, Tex);
    glTexImage2D(GL_TEXTURE_2D, 0, Internal, 64, 64, 0, Format, Type, NULL);
    printf("  %-34s teximage error %04x", Name, glGetError());
    GenFb(1, &Fb);
    BindFb(GL_FRAMEBUFFER, Fb);
    FbTex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Tex, 0);
    if (DepthFormat)
    {
        GenRb(1, &Rb);
        BindRb(GL_RENDERBUFFER, Rb);
        RbStorage(GL_RENDERBUFFER, DepthFormat, 64, 64);
        FbRb(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, Rb);
    }
    St = Status(GL_FRAMEBUFFER);
    printf(", fbo status %04x (%s)\n", St, St == GL_FRAMEBUFFER_COMPLETE ? "complete" : "NOT complete");
    BindFb(GL_FRAMEBUFFER, 0);
}

int
main(void)
{
    WNDCLASSA Class;
    HWND Window;
    HDC Dc;
    HGLRC Rc;
    PIXELFORMATDESCRIPTOR Pfd;
    const char *Ext, *P;
    GLint Value;
    int Format, Count = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    memset(&Class, 0, sizeof(Class));
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "m450glcaps";
    RegisterClassA(&Class);
    Window = CreateWindowExA(0, "m450glcaps", "caps", WS_POPUP, 0, 0, 64, 64, NULL, NULL, Class.hInstance, NULL);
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
    if (Rc == NULL || !wglMakeCurrent(Dc, Rc))
        return 1;
    printf("GL_RENDERER: %s\nGL_VERSION: %s\nGLSL: ", (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));
    printf("%s\n", (const char *)glGetString(0x8B8C));
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &Value);
    printf("max color attachments %d", Value);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &Value);
    printf(", max draw buffers %d, error %04x\n", Value, glGetError());

    Ext = (const char *)glGetString(GL_EXTENSIONS);
    printf("extensions:");
    for (P = Ext; *P;)
    {
        const char *E = strchr(P, ' ');
        size_t Len = E ? (size_t)(E - P) : strlen(P);

        if ((Count++ % 4) == 0)
            printf("\n  ");
        printf("%.*s ", (int)Len, P);
        P += Len;
        while (*P == ' ')
            P++;
    }
    printf("\n(%d extensions)\n", Count);

    GenFb = (PGEN)wglGetProcAddress("glGenFramebuffers");
    BindFb = (PBIND)wglGetProcAddress("glBindFramebuffer");
    FbTex = (PTEX2D)wglGetProcAddress("glFramebufferTexture2D");
    Status = (PSTATUS)wglGetProcAddress("glCheckFramebufferStatus");
    GenRb = (PGEN)wglGetProcAddress("glGenRenderbuffers");
    BindRb = (PBIND)wglGetProcAddress("glBindRenderbuffer");
    RbStorage = (PRBS)wglGetProcAddress("glRenderbufferStorage");
    FbRb = (PRBA)wglGetProcAddress("glFramebufferRenderbuffer");
    if (GenFb == NULL || BindFb == NULL || FbTex == NULL || Status == NULL)
    {
        GenFb = (PGEN)wglGetProcAddress("glGenFramebuffersEXT");
        BindFb = (PBIND)wglGetProcAddress("glBindFramebufferEXT");
        FbTex = (PTEX2D)wglGetProcAddress("glFramebufferTexture2DEXT");
        Status = (PSTATUS)wglGetProcAddress("glCheckFramebufferStatusEXT");
        GenRb = (PGEN)wglGetProcAddress("glGenRenderbuffersEXT");
        BindRb = (PBIND)wglGetProcAddress("glBindRenderbufferEXT");
        RbStorage = (PRBS)wglGetProcAddress("glRenderbufferStorageEXT");
        FbRb = (PRBA)wglGetProcAddress("glFramebufferRenderbufferEXT");
        printf("using the EXT framebuffer entry points\n");
    }
    printf("fbo entry points: %p %p %p %p\n", (void *)GenFb, (void *)BindFb, (void *)FbTex, (void *)Status);
    if (GenFb && BindFb && FbTex && Status && GenRb && BindRb && RbStorage && FbRb)
    {
        printf("framebuffer objects (64x64):\n");
        Try("RGBA8 texture", GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        Try("RGBA8 texture + D24", GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_DEPTH_COMPONENT24);
        Try("RGBA8 texture + D16", GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_DEPTH_COMPONENT16);
        Try("RGBA8 via BGRA upload", GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 0);
        Try("RGB8 texture", GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE, 0);
        Try("RGBA (unsized) texture", GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        Try("BGRA internal format", GL_BGRA, GL_BGRA, GL_UNSIGNED_BYTE, 0);
    }
    {
        typedef void(WINAPI * PQUERY)(GLenum, GLenum, GLenum, GLsizei, GLint *);
        PQUERY Query = (PQUERY)wglGetProcAddress("glGetInternalformativ");
        static const struct { GLenum Format; const char *Name; } Formats[] = {
            {GL_RGBA8, "GL_RGBA8"}, {GL_RGB8, "GL_RGB8"}, {GL_RGBA, "GL_RGBA"}, {0x8C43, "GL_SRGB8_ALPHA8"},
            {0x8D62, "GL_RGB565"}, {0x8058, "GL_RGBA8 (alt)"}, {0x81A6, "GL_DEPTH_COMPONENT24"}, {0x88F0, "GL_DEPTH24_STENCIL8"},
            {0x8058, "GL_RGBA8"},
        };
        static const struct { GLenum Pname; const char *Name; } Pnames[] = {
            {0x826F, "INTERNALFORMAT_SUPPORTED"}, {0x8289, "FRAMEBUFFER_RENDERABLE"}, {0x828B, "FRAMEBUFFER_BLEND"},
            {0x8282, "RENDERBUFFER?"},
        };
        unsigned F, N;

        printf("glGetInternalformativ (GL_TEXTURE_2D) %p; FULL_SUPPORT=82b7 CAVEAT=82b8 NONE=0:\n", (void *)Query);
        if (Query)
        {
            for (F = 0; F < sizeof(Formats) / sizeof(Formats[0]) - 1; F++)
            {
                printf("  %-22s", Formats[F].Name);
                for (N = 0; N < 3; N++)
                {
                    GLint V = -1;

                    glGetError();
                    Query(GL_TEXTURE_2D, Formats[F].Format, Pnames[N].Pname, 1, &V);
                    printf(" %s=%x(err %x)", Pnames[N].Name, V, glGetError());
                }
                printf("\n");
            }
        }
    }
    if (GenFb && BindFb && FbTex && Status && GenRb && BindRb && RbStorage && FbRb)
    {
        GLuint Fb = 0, Tex = 0, Rb = 0;
        static unsigned char Px[64 * 64 * 4];
        unsigned Same = 0, I;

        printf("render into an FBO texture and read it back:\n");
        glGenTextures(1, &Tex);
        glBindTexture(GL_TEXTURE_2D, Tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        GenFb(1, &Fb);
        BindFb(GL_FRAMEBUFFER, Fb);
        FbTex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Tex, 0);
        GenRb(1, &Rb);
        BindRb(GL_RENDERBUFFER, Rb);
        RbStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 64, 64);
        FbRb(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, Rb);
        printf("  status %04x\n", Status(GL_FRAMEBUFFER));
        glViewport(0, 0, 64, 64);
        glClearColor(0.2f, 0.6f, 0.8f, 1.0f);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        memset(Px, 0, sizeof(Px));
        glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, Px);
        for (I = 0; I < 64 * 64; I++)
            Same += memcmp(Px + I * 4, Px, 4) == 0;
        printf("  after clear : pixel0 %02x %02x %02x %02x, %u of 4096 equal (expect 33 99 cc ff), error %04x\n", Px[0], Px[1],
               Px[2], Px[3], Same, glGetError());

        /* two overlapping quads with the depth test: the nearer one (green) must win where they overlap */
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glColor3f(1.0f, 0.0f, 0.0f);
        glBegin(GL_QUADS);
        glVertex3f(-0.8f, -0.8f, 0.5f);
        glVertex3f(0.4f, -0.8f, 0.5f);
        glVertex3f(0.4f, 0.4f, 0.5f);
        glVertex3f(-0.8f, 0.4f, 0.5f);
        glEnd();
        glColor3f(0.0f, 1.0f, 0.0f);
        glBegin(GL_QUADS);
        glVertex3f(-0.4f, -0.4f, 0.1f);
        glVertex3f(0.8f, -0.4f, 0.1f);
        glVertex3f(0.8f, 0.8f, 0.1f);
        glVertex3f(-0.4f, 0.8f, 0.1f);
        glEnd();
        glFinish();
        memset(Px, 0, sizeof(Px));
        glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, Px);
        printf("  red only    (16,16): %02x %02x %02x %02x (expect ff 00 00 ff)\n", Px[(16 * 64 + 16) * 4], Px[(16 * 64 + 16) * 4 + 1],
               Px[(16 * 64 + 16) * 4 + 2], Px[(16 * 64 + 16) * 4 + 3]);
        printf("  overlap     (32,32): %02x %02x %02x %02x (expect 00 ff 00 ff: depth test)\n", Px[(32 * 64 + 32) * 4],
               Px[(32 * 64 + 32) * 4 + 1], Px[(32 * 64 + 32) * 4 + 2], Px[(32 * 64 + 32) * 4 + 3]);
        printf("  green only  (48,48): %02x %02x %02x %02x (expect 00 ff 00 ff)\n", Px[(48 * 64 + 48) * 4], Px[(48 * 64 + 48) * 4 + 1],
               Px[(48 * 64 + 48) * 4 + 2], Px[(48 * 64 + 48) * 4 + 3]);
        printf("  background  ( 2,60): %02x %02x %02x %02x (expect 33 99 cc ff), error %04x\n", Px[(60 * 64 + 2) * 4],
               Px[(60 * 64 + 2) * 4 + 1], Px[(60 * 64 + 2) * 4 + 2], Px[(60 * 64 + 2) * 4 + 3], glGetError());
        BindFb(GL_FRAMEBUFFER, 0);
    }
    wglMakeCurrent(NULL, NULL);
    return 0;
}
