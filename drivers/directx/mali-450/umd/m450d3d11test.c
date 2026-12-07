/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Direct3D 11 device creation probe: which driver types and feature levels D3D11CreateDevice accepts
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <stdio.h>
#include <d3dkmthk.h>

typedef HRESULT(WINAPI *D3D11CreateDeviceFn)(void *Adapter, UINT DriverType, HMODULE Software, UINT Flags,
                                             const UINT *Levels, UINT NumLevels, UINT SdkVersion, void **Device,
                                             UINT *OutLevel, void **Context);

typedef HRESULT(WINAPI *CreateFactoryFn)(const GUID *, void **);
typedef struct { void **vtbl; } Com;

static void
ListAdapters(D3D11CreateDeviceFn Create)
{
    /* IDXGIFactory1 {770aae78-f26f-4dba-a829-253c83d1b387}; vtable: 0-2 IUnknown, 3-6 object, 7 EnumAdapters, ... */
    static const GUID IidFactory1 = {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
    static const UINT All[] = {0xb100, 0xb000, 0xa100, 0xa000, 0x9300, 0x9200, 0x9100};
    HMODULE Dxgi = LoadLibraryA("dxgi.dll");
    CreateFactoryFn CreateFactory = Dxgi ? (CreateFactoryFn)GetProcAddress(Dxgi, "CreateDXGIFactory1") : NULL;
    Com *Factory = NULL;
    HRESULT Hr;
    UINT I;

    printf("dxgi.dll %p CreateDXGIFactory1 %p\n", (void *)Dxgi, (void *)CreateFactory);
    if (!CreateFactory)
        return;
    Hr = CreateFactory(&IidFactory1, (void **)&Factory);
    printf("CreateDXGIFactory1: 0x%08lx %p\n", (unsigned long)Hr, (void *)Factory);
    if (FAILED(Hr))
        return;
    for (I = 0; I < 8; I++)
    {
        Com *Adapter = NULL;
        WCHAR Desc[512] = {0};
        HRESULT (WINAPI *Enum)(Com *, UINT, Com **) = (void *)Factory->vtbl[7];
        HRESULT (WINAPI *GetDesc)(Com *, void *) = NULL;
        void *Device = NULL, *Ctx = NULL;
        UINT Out = 0;

        printf("EnumAdapters(%u)...\n", I);
        Hr = Enum(Factory, I, &Adapter);
        printf("  -> 0x%08lx %p\n", (unsigned long)Hr, (void *)Adapter);
        if (FAILED(Hr))
        {
            printf("EnumAdapters(%u): 0x%08lx\n", I, (unsigned long)Hr);
            break;
        }
        GetDesc = (void *)Adapter->vtbl[8];   /* IDXGIAdapter::GetDesc */
        Hr = GetDesc(Adapter, Desc);
        printf("adapter %u: GetDesc 0x%08lx, description %ls\n", I, (unsigned long)Hr, Desc);
        Hr = Create(Adapter, 0, NULL, 0, All, 7, 7, &Device, &Out, &Ctx);
        printf("  D3D11CreateDevice(adapter %u, UNKNOWN): 0x%08lx level 0x%04x device %p\n", I, (unsigned long)Hr, Out, Device);
    }
}

static void
ListDisplays(void)
{
    DISPLAY_DEVICEW Dev;
    DWORD I;

    for (I = 0;; I++)
    {
        D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME Open;
        LONG St;

        memset(&Dev, 0, sizeof(Dev));
        Dev.cb = sizeof(Dev);
        if (!EnumDisplayDevicesW(NULL, I, &Dev, 0))
            break;
        memset(&Open, 0, sizeof(Open));
        lstrcpynW(Open.DeviceName, Dev.DeviceName, 32);
        St = D3DKMTOpenAdapterFromGdiDisplayName(&Open);
        printf("display %lu: %ls (%ls) flags 0x%08lx; D3DKMTOpenAdapterFromGdiDisplayName 0x%08lx luid %lx:%lx\n", I,
               Dev.DeviceName, Dev.DeviceString, Dev.StateFlags, (unsigned long)St, Open.AdapterLuid.HighPart,
               Open.AdapterLuid.LowPart);
    }
}

int
main(void)
{
    ListDisplays();
    static const UINT All[] = {0xb100, 0xb000, 0xa100, 0xa000, 0x9300, 0x9200, 0x9100};
    static const char *Names[] = {"11_1", "11_0", "10_1", "10_0", "9_3", "9_2", "9_1"};
    static const struct { UINT Type; const char *Name; } Types[] = {{1, "HARDWARE"}, {5, "WARP"}, {2, "REFERENCE"}};
    D3D11CreateDeviceFn Create;
    HMODULE Mod;
    unsigned T, L;

    setvbuf(stdout, NULL, _IONBF, 0);
    Mod = LoadLibraryA("d3d11.dll");
    printf("d3d11.dll %p\n", (void *)Mod);
    if (!Mod)
        return 1;
    Create = (D3D11CreateDeviceFn)GetProcAddress(Mod, "D3D11CreateDevice");
    printf("D3D11CreateDevice %p\n", (void *)Create);
    if (!Create)
        return 2;
    ListAdapters(Create);
    for (T = 0; T < 3; T++)
    {
        void *Device = NULL, *Ctx = NULL;
        UINT Out = 0;
        HRESULT Hr;

        Hr = Create(NULL, Types[T].Type, NULL, 0, All, 7, 7, &Device, &Out, &Ctx);
        printf("%-9s all levels: 0x%08lx, level 0x%04x, device %p\n", Types[T].Name, (unsigned long)Hr, Out, Device);
        for (L = 0; L < 7; L++)
        {
            Device = Ctx = NULL;
            Out = 0;
            Hr = Create(NULL, Types[T].Type, NULL, 0, &All[L], 1, 7, &Device, &Out, &Ctx);
            printf("  %-9s only %s: 0x%08lx, level 0x%04x\n", Types[T].Name, Names[L], (unsigned long)Hr, Out);
        }
    }
    return 0;
}
