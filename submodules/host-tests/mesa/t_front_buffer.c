/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows that draw to their front buffer hand DWM shared buffers
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *HANDLE, *HWND, *HDC;
typedef int BOOL;
typedef uint32_t DWORD;
typedef struct { int left, top, right, bottom; } RECT;
#define TRUE 1
#define FALSE 0
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define PFD_DOUBLEBUFFER 0x1
#define PFD_SUPPORT_GDI 0x10
#define PFD_SWAP_COPY 0x400
#define PIPE_TEXTURE_2D 2
#define PIPE_BIND_DEPTH_STENCIL 0x1
#define PIPE_BIND_RENDER_TARGET 0x2
#define PIPE_BIND_SAMPLER_VIEW 0x8
#define PIPE_BIND_DISPLAY_TARGET 0x80
#define PIPE_BIND_SCANOUT 0x4000
#define PIPE_BIND_LINEAR 0x8000

enum pipe_format { PIPE_FORMAT_NONE, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_B8G8R8X8_UNORM };
enum st_attachment_type
{
    ST_ATTACHMENT_FRONT_LEFT, ST_ATTACHMENT_BACK_LEFT, ST_ATTACHMENT_FRONT_RIGHT, ST_ATTACHMENT_BACK_RIGHT,
    ST_ATTACHMENT_DEPTH_STENCIL, ST_ATTACHMENT_ACCUM, ST_ATTACHMENT_COUNT
};
#define ST_ATTACHMENT_FRONT_LEFT_MASK (1 << ST_ATTACHMENT_FRONT_LEFT)
#define ST_ATTACHMENT_BACK_LEFT_MASK (1 << ST_ATTACHMENT_BACK_LEFT)

struct pipe_resource
{
    unsigned width0, height0, depth0, array_size, last_level, nr_samples, nr_storage_samples, bind;
    int target;
    enum pipe_format format;
    int refs, colour;
};
struct pipe_context
{
    void (*flush_resource)(struct pipe_context *, struct pipe_resource *);
    void (*flush)(struct pipe_context *, void *, unsigned);
};
struct pipe_screen { struct pipe_resource *(*resource_create)(struct pipe_screen *, const struct pipe_resource *); };
struct pipe_frontend_drawable { int stamp; };
struct st_visual { unsigned buffer_mask, samples; enum pipe_format color_format, depth_stencil_format; };
struct st_context { struct pipe_context *pipe; };
struct stw_winsys_framebuffer
{
    void (*resize)(struct stw_winsys_framebuffer *, struct pipe_context *, struct pipe_resource *);
    void (*flush_frontbuffer)(struct stw_winsys_framebuffer *, struct pipe_context *);
    struct pipe_resource *(*get_resource)(struct stw_winsys_framebuffer *, unsigned);
};
enum stw_framebuffer_owner { STW_FRAMEBUFFER_WGL_WINDOW, STW_FRAMEBUFFER_PBUFFER, STW_FRAMEBUFFER_EGL_WINDOW };
struct stw_framebuffer { HWND hWnd; enum stw_framebuffer_owner owner; int mutex; bool swap_hint_valid; struct stw_winsys_framebuffer *winsys_framebuffer; };
struct stw_winsys
{
    bool (*can_compose)(void);
    struct pipe_resource *(*shared_texture_create)(struct pipe_screen *, const struct pipe_resource *, bool, HANDLE *);
    bool (*signal_completion)(void);
};
static struct
{
    const struct stw_winsys *stw_winsys;
    struct pipe_screen *screen;
    struct { void *pfnPresentBuffers; } callbacks;
} Device, *stw_dev = &Device;

struct EVENT { bool Set; };
static int Failures;

#define CHECK(Condition) \
    do { if (!(Condition)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #Condition); ++Failures; } } while (0)

#define stw_st_framebuffer(Drawable) ((struct stw_st_framebuffer *)(Drawable))
#define p_atomic_inc(Value) (++*(Value))
#define stw_own_mutex(Mutex) (*(Mutex) != 0)
#define stw_framebuffer_lock(Framebuffer) ((Framebuffer)->mutex = 1)
#define stw_framebuffer_unlock(Framebuffer) ((Framebuffer)->mutex = 0)
#define GetDC(Window) (Window)
#define ReleaseDC(Window, Dc) ((void)(Dc))

static HANDLE CreateEventW(void *Security, BOOL Manual, BOOL Initial, void *Name)
{
    struct EVENT *Event = malloc(sizeof(*Event));

    Event->Set = Initial;
    return Event;
}

static void CloseHandle(HANDLE Event) { free(Event); }

static DWORD WaitForMultipleObjects(DWORD Count, const HANDLE *Events, BOOL All, DWORD Timeout)
{
    for (DWORD i = 0; i < Count; i++)
        if (((struct EVENT *)Events[i])->Set)
            return WAIT_OBJECT_0 + i;
    return WAIT_TIMEOUT;
}

static DWORD WaitForSingleObject(HANDLE Event, DWORD Timeout) { return WaitForMultipleObjects(1, &Event, FALSE, Timeout); }

static void pipe_resource_reference(struct pipe_resource **Slot, struct pipe_resource *Resource)
{
    if (Resource)
        Resource->refs++;
    if (*Slot && --(*Slot)->refs == 0)
        free(*Slot);
    *Slot = Resource;
}

static void stw_pipe_blit(struct pipe_context *Pipe, struct pipe_resource *To, struct pipe_resource *From)
{
    if (To && From)
        To->colour = From->colour;
}

static struct pipe_resource *Create(struct pipe_screen *Screen, const struct pipe_resource *Template)
{
    struct pipe_resource *Resource = malloc(sizeof(*Resource));

    *Resource = *Template;
    Resource->refs = 1;
    Resource->colour = 0;
    return Resource;
}

static struct pipe_resource *CreateShared(struct pipe_screen *Screen, const struct pipe_resource *Template, bool Scanout, HANDLE *Share)
{
    *Share = Device.screen;
    return Create(Screen, Template);
}

static bool Yes(void) { return true; }
static void FlushResource(struct pipe_context *Pipe, struct pipe_resource *Resource) { }
static void Flush(struct pipe_context *Pipe, void *Fence, unsigned Flags) { }

static bool stw_framebuffer_present_locked(HDC Dc, struct stw_framebuffer *Framebuffer, struct pipe_resource *Resource, bool Swapping);
bool stw_st_shared_buffer_scanout(struct pipe_frontend_drawable *, struct pipe_resource *, HANDLE *, HANDLE *, HANDLE *, bool *);

#include "stw_buffers.h"
static void
#include "stw_validate.h"

static struct stw_st_framebuffer *Presenting;
static int Screen, SharedFrames, PrivateFrames, TornFrames;
static HANDLE Shown;

/* DWM takes shared buffers only, and keeps one until it has the next. */
static bool stw_framebuffer_present_locked(HDC Dc, struct stw_framebuffer *Framebuffer, struct pipe_resource *Resource, bool Swapping)
{
    HANDLE Share, Release, Completion;

    if (stw_st_shared_buffer_scanout(&Presenting->base, Resource, &Share, &Release, &Completion, NULL))
    {
        SharedFrames++;
        TornFrames += Release == Shown;
        if (Shown)
            ((struct EVENT *)Shown)->Set = true;
        ((struct EVENT *)Release)->Set = false;
        Shown = Release;
        Screen = Resource->colour;
    }
    else
    {
        PrivateFrames++;
    }
    stw_framebuffer_unlock(Framebuffer);
    return true;
}

static const struct stw_winsys Winsys = { Yes, CreateShared, Yes };
static struct pipe_context Pipe = { FlushResource, Flush };
static struct st_context Context = { &Pipe };

static void Draw(struct stw_st_framebuffer *Window, enum st_attachment_type Buffer, int Colour)
{
    stw_framebuffer_lock(Window->fb);
    stw_st_framebuffer_validate_locked(&Context, &Window->base, 800, 600, 1 << Buffer);
    stw_framebuffer_unlock(Window->fb);
    CHECK(Window->textures[Buffer] != NULL);
    if (Window->textures[Buffer])
        Window->textures[Buffer]->colour = Colour;
}

static void Swap(struct stw_st_framebuffer *Window)
{
    stw_framebuffer_lock(Window->fb);
    CHECK(stw_st_swap_framebuffer_locked(&Context, NULL, &Window->base));
}

static void Run(unsigned Flags, int SwapsFirst)
{
    struct stw_framebuffer Framebuffer = { .hWnd = &Framebuffer };
    struct stw_st_framebuffer Window = { .fb = &Framebuffer, .pfd_flags = Flags };
    int Frame;

    Window.stvis.samples = 1;
    Window.stvis.color_format = PIPE_FORMAT_B8G8R8A8_UNORM;
    Window.stvis.buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK | ST_ATTACHMENT_BACK_LEFT_MASK;
    Presenting = &Window;
    Screen = SharedFrames = PrivateFrames = TornFrames = 0;
    Shown = NULL;
    for (Frame = 1; Frame <= SwapsFirst; Frame++)
    {
        Draw(&Window, ST_ATTACHMENT_BACK_LEFT, Frame);
        Swap(&Window);
        CHECK(Screen == Frame);
    }
    for (; Frame <= SwapsFirst + 20; Frame++)
    {
        Draw(&Window, ST_ATTACHMENT_FRONT_LEFT, Frame);
        CHECK(stw_st_framebuffer_flush_front(&Context, &Window.base, ST_ATTACHMENT_FRONT_LEFT));
        CHECK(Screen == Frame);
    }
    for (; Frame <= SwapsFirst + 30; Frame++)
    {
        Draw(&Window, ST_ATTACHMENT_BACK_LEFT, Frame);
        Swap(&Window);
        CHECK(Screen == Frame);
    }
    CHECK(PrivateFrames == 0);
    CHECK(TornFrames == 0);
    CHECK(SharedFrames == SwapsFirst + 30);
    for (int i = 0; i < ST_ATTACHMENT_COUNT; i++)
        pipe_resource_reference(&Window.textures[i], NULL);
    stw_st_shared_reset(&Window);
}

static void RunSingleBuffered(unsigned Flags, enum stw_framebuffer_owner Owner, bool Shared)
{
    struct stw_framebuffer Framebuffer = { .hWnd = &Framebuffer, .owner = Owner };
    struct stw_st_framebuffer Window = { .fb = &Framebuffer, .pfd_flags = Flags };

    Window.stvis.samples = 1;
    Window.stvis.color_format = PIPE_FORMAT_B8G8R8A8_UNORM;
    Window.stvis.buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK;
    Presenting = &Window;
    Screen = SharedFrames = PrivateFrames = TornFrames = 0;
    Shown = NULL;
    for (int Frame = 1; Frame <= 20; Frame++)
    {
        Draw(&Window, ST_ATTACHMENT_FRONT_LEFT, Frame);
        CHECK(stw_st_framebuffer_flush_front(&Context, &Window.base, ST_ATTACHMENT_FRONT_LEFT));
        CHECK(!Shared || Screen == Frame);
    }
    CHECK(SharedFrames == (Shared ? 20 : 0));
    CHECK(PrivateFrames == (Shared ? 0 : 20));
    CHECK(TornFrames == 0);
    CHECK(Window.textures[ST_ATTACHMENT_BACK_LEFT] == NULL);
    pipe_resource_reference(&Window.textures[ST_ATTACHMENT_FRONT_LEFT], NULL);
    stw_st_shared_reset(&Window);
}

int main(void)
{
    static struct pipe_screen ScreenObject = { Create };

    Device.stw_winsys = &Winsys;
    Device.screen = &ScreenObject;
    Device.callbacks.pfnPresentBuffers = &Device;
    Run(PFD_DOUBLEBUFFER, 0);
    Run(PFD_DOUBLEBUFFER, 1);
    Run(PFD_DOUBLEBUFFER, 7);
    Run(PFD_DOUBLEBUFFER | PFD_SWAP_COPY, 0);
    Run(PFD_DOUBLEBUFFER | PFD_SWAP_COPY, 3);
    RunSingleBuffered(0, STW_FRAMEBUFFER_WGL_WINDOW, true);
    RunSingleBuffered(PFD_SUPPORT_GDI, STW_FRAMEBUFFER_WGL_WINDOW, false);
    RunSingleBuffered(0, STW_FRAMEBUFFER_PBUFFER, false);
    printf("%d failures\n", Failures);
    return Failures != 0;
}
