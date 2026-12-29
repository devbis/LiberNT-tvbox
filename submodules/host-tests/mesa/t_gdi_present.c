/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An OpenGL window that GDI draws into too gets no DWM layer over it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void *HANDLE, *HDC;
typedef int BOOL;
typedef struct { int left, top, right, bottom; } RECT;
typedef struct { uint32_t LowPart; int32_t HighPart; } LUID;
#define APIENTRY
#define PFD_DOUBLEBUFFER 0x1
#define PFD_SUPPORT_GDI 0x10
#define PRESCB_SYNCTYPE_NONE 0
#define PRESENTBUFFERSCB_RETAINED_VERSION 0x100
#define PRESENTBUFFERSCB_SCANOUT 1
#define STW_TRACE_BEGIN(Name, Stage)
#define STW_TRACE_END(Name, Result)

typedef struct { int nVersion, syncType; LUID luidAdapter; RECT updateRect; void *pPrivData; } PRESENTBUFFERSCB;
typedef struct
{
    PRESENTBUFFERSCB Base;
    HANDLE hSharedSurface, hReleaseEvent, hCompletionEvent;
    unsigned uWidth, uHeight, uFlags;
} PRESENTBUFFERSCB_RETAINED;
struct pipe_context { int Unused; };
struct pipe_screen { int Unused; };
struct pipe_resource { unsigned width0, height0; };
struct st_context { struct pipe_context *pipe; };
struct stw_context { struct st_context *st; };
struct stw_winsys_framebuffer { BOOL (*present)(struct stw_winsys_framebuffer *, int); };
struct stw_pixelformat_info { struct { unsigned dwFlags; } pfd; };
struct stw_framebuffer
{
    const struct stw_pixelformat_info *pfi;
    void *drawable;
    RECT client_rect, swap_hint;
    bool swap_hint_valid, must_resize;
    int swap_interval;
    struct stw_winsys_framebuffer *winsys_framebuffer;
};
struct stw_present_private { struct pipe_resource *resource; RECT damage; bool has_damage; };
struct stw_winsys
{
    bool (*can_compose)(void);
    bool (*compose)(void);
    bool (*signal_completion)(struct pipe_screen *, struct pipe_context *, HANDLE);
};
static struct
{
    const struct stw_winsys *stw_winsys;
    struct pipe_screen *screen;
    LUID AdapterLuid;
    int swap_interval;
    struct { BOOL (*pfnPresentBuffers)(HDC, PRESENTBUFFERSCB *); } callbacks;
} Device, *stw_dev = &Device;

static int Failures, Layers, Direct;
static bool Shared;

#define CHECK(Condition) \
    do { if (!(Condition)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #Condition); ++Failures; } } while (0)

static bool Yes(void) { return true; }
static bool Signal(struct pipe_screen *Screen, struct pipe_context *Pipe, HANDLE Event) { return true; }
static BOOL PresentBuffers(HDC Dc, PRESENTBUFFERSCB *Data) { return ++Layers != 0; }
static void ResetEvent(HANDLE Event) { }
static void SetEvent(HANDLE Event) { }
static void stw_framebuffer_update(struct stw_framebuffer *Window) { }
static void stw_notify_current_locked(struct stw_framebuffer *Window) { }
static void stw_framebuffer_unlock(struct stw_framebuffer *Window) { }

static struct stw_context *stw_current_context(void)
{
    static struct pipe_context Pipe;
    static struct st_context St = { &Pipe };
    static struct stw_context Context = { &St };

    return &Context;
}

static bool stw_st_shared_buffer_scanout(void *Drawable, struct pipe_resource *Resource, HANDLE *Share, HANDLE *Release,
                                         HANDLE *Completion, bool *Scanout)
{
    *Share = *Release = *Completion = &Device;
    return Shared;
}

static bool stw_present_region(struct pipe_screen *Screen, struct pipe_context *Pipe, struct pipe_resource *Resource, HDC Dc,
                               const RECT *Damage)
{
    return ++Direct != 0;
}

#include "stw_present.h"

static void Present(unsigned Flags, bool SharedBuffer, int WantLayers, int WantDirect)
{
    static const struct stw_winsys Winsys = { Yes, Yes, Signal };
    struct stw_pixelformat_info Format = { { Flags } };
    struct stw_framebuffer Window = { .pfi = &Format };
    struct pipe_resource Frame = { 800, 600 };

    Device.stw_winsys = &Winsys;
    Device.callbacks.pfnPresentBuffers = PresentBuffers;
    Shared = SharedBuffer;
    Layers = Direct = 0;
    CHECK(stw_framebuffer_present_locked(&Device, &Window, &Frame, false));
    CHECK(Layers == WantLayers);
    CHECK(Direct == WantDirect);
}

int main(void)
{
    Present(PFD_DOUBLEBUFFER, true, 1, 0);
    Present(PFD_DOUBLEBUFFER, false, 1, 0);
    Present(0, false, 1, 0);
    Present(PFD_SUPPORT_GDI, false, 0, 1);
    printf("%d failures\n", Failures);
    return Failures != 0;
}
