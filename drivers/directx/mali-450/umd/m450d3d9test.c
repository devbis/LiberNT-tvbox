/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Direct3D 9 smoke test: clear and a pre-transformed triangle, read back (wined3d over the lima ICD)
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <string.h>

#define SIZE 64

typedef struct
{
    float X, Y, Z, Rhw;
    DWORD Color;
} VERTEX;

int
main(int argc, char **argv)
{
    WNDCLASSA Class;
    HWND Window;
    IDirect3D9 *D3d;
    IDirect3DDevice9 *Dev = NULL;
    IDirect3DSurface9 *Back = NULL, *Sys = NULL;
    D3DADAPTER_IDENTIFIER9 Id;
    D3DPRESENT_PARAMETERS Pp;
    D3DLOCKED_RECT Rect;
    VERTEX Tri[3] = {{8.0f, 56.0f, 0.5f, 1.0f, 0xFFFF0000}, {56.0f, 56.0f, 0.5f, 1.0f, 0xFFFF0000},
                     {32.0f, 8.0f, 0.5f, 1.0f, 0xFFFF0000}};
    HRESULT Hr;
    DWORD Clear, Inside, Corner;

    if (argc > 1)
        freopen(argv[1], "w", stdout);
    setvbuf(stdout, NULL, _IONBF, 0);
    memset(&Class, 0, sizeof(Class));
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "m450d3d9";
    RegisterClassA(&Class);
    Window = CreateWindowExA(0, "m450d3d9", "m450", WS_POPUP, 0, 0, SIZE, SIZE, NULL, NULL, Class.hInstance, NULL);
    printf("window %p\n", (void *)Window);

    {
        DISPLAY_DEVICEW Dd;
        D3DKMT_ADAPTERINFO Infos[8];
        D3DKMT_ENUMADAPTERS2 Enum;
        DWORD Index;

        memset(&Dd, 0, sizeof(Dd));
        Dd.cb = sizeof(Dd);
        for (Index = 0; EnumDisplayDevicesW(NULL, Index, &Dd, 0); ++Index)
        {
            printf("display %lu: '%ls' (%ls) flags %08lx\n", Index, Dd.DeviceName, Dd.DeviceString, Dd.StateFlags);
            Dd.cb = sizeof(Dd);
        }
        printf("%lu display devices\n", Index);
        memset(Infos, 0, sizeof(Infos));
        memset(&Enum, 0, sizeof(Enum));
        Enum.NumAdapters = 8;
        Enum.pAdapters = Infos;
        printf("D3DKMTEnumAdapters2: 0x%08lx, %lu adapters\n", (unsigned long)D3DKMTEnumAdapters2(&Enum), Enum.NumAdapters);
        for (Index = 0; Index < Enum.NumAdapters && Index < 8; ++Index)
        {
            D3DKMT_QUERYADAPTERINFO Query;
            D3DKMT_ADAPTERTYPE Type;
            D3DKMT_CLOSEADAPTER Close;

            memset(&Type, 0, sizeof(Type));
            memset(&Query, 0, sizeof(Query));
            Query.hAdapter = Infos[Index].hAdapter;
            Query.Type = KMTQAITYPE_ADAPTERTYPE;
            Query.pPrivateDriverData = &Type;
            Query.PrivateDriverDataSize = sizeof(Type);
            printf("adapter %lu: luid %08lx:%08lx sources %lu, type query 0x%08lx: render %u display %u software %u\n", Index,
                   (unsigned long)Infos[Index].AdapterLuid.HighPart, (unsigned long)Infos[Index].AdapterLuid.LowPart,
                   (unsigned long)Infos[Index].NumOfSources, (unsigned long)D3DKMTQueryAdapterInfo(&Query),
                   (unsigned)Type.RenderSupported, (unsigned)Type.DisplaySupported, (unsigned)Type.SoftwareDevice);
            Close.hAdapter = Infos[Index].hAdapter;
            D3DKMTCloseAdapter(&Close);
        }
    }
    D3d = Direct3DCreate9(D3D_SDK_VERSION);
    printf("Direct3DCreate9: %p\n", (void *)D3d);
    if (D3d == NULL)
        return 1;
    memset(&Id, 0, sizeof(Id));
    Hr = IDirect3D9_GetAdapterIdentifier(D3d, 0, 0, &Id);
    printf("adapter 0x%08lx: '%s' driver '%s' vendor %04lx device %04lx\n", (unsigned long)Hr, Id.Description, Id.Driver,
           Id.VendorId, Id.DeviceId);

    memset(&Pp, 0, sizeof(Pp));
    Pp.BackBufferWidth = SIZE;
    Pp.BackBufferHeight = SIZE;
    Pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    Pp.BackBufferCount = 1;
    Pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    Pp.hDeviceWindow = Window;
    Pp.Windowed = TRUE;
    Hr = IDirect3D9_CreateDevice(D3d, 0, D3DDEVTYPE_HAL, Window, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &Pp, &Dev);
    printf("CreateDevice: 0x%08lx\n", (unsigned long)Hr);
    if (FAILED(Hr))
        return 2;

    Hr = IDirect3DDevice9_Clear(Dev, 0, NULL, D3DCLEAR_TARGET, 0xFF3399CC, 1.0f, 0);
    printf("Clear: 0x%08lx\n", (unsigned long)Hr);
    Hr = IDirect3DDevice9_BeginScene(Dev);
    /* The triangle winds counter-clockwise on screen, which D3D culls by default: draw it unculled and unlit. */
    IDirect3DDevice9_SetRenderState(Dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(Dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(Dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetFVF(Dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    Hr = IDirect3DDevice9_DrawPrimitiveUP(Dev, D3DPT_TRIANGLELIST, 1, Tri, sizeof(VERTEX));
    printf("DrawPrimitiveUP: 0x%08lx\n", (unsigned long)Hr);
    IDirect3DDevice9_EndScene(Dev);

    Hr = IDirect3DDevice9_GetBackBuffer(Dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &Back);
    printf("GetBackBuffer: 0x%08lx\n", (unsigned long)Hr);
    Hr = IDirect3DDevice9_CreateOffscreenPlainSurface(Dev, SIZE, SIZE, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &Sys, NULL);
    printf("CreateOffscreenPlainSurface: 0x%08lx\n", (unsigned long)Hr);
    Hr = IDirect3DDevice9_GetRenderTargetData(Dev, Back, Sys);
    printf("GetRenderTargetData: 0x%08lx\n", (unsigned long)Hr);
    Hr = IDirect3DSurface9_LockRect(Sys, &Rect, NULL, D3DLOCK_READONLY);
    printf("LockRect: 0x%08lx\n", (unsigned long)Hr);
    if (SUCCEEDED(Hr))
    {
        Corner = ((DWORD *)Rect.pBits)[2 * (Rect.Pitch / 4) + 2];
        Inside = ((DWORD *)Rect.pBits)[40 * (Rect.Pitch / 4) + 32];
        Clear = Corner;
        printf("corner(2,2) = %08lx (expect ff3399cc), inside(32,40) = %08lx (expect ffff0000)\n", Clear, Inside);
        printf("D3D9: %s\n", (Clear == 0xFF3399CC && Inside == 0xFFFF0000) ? "PASS" : "FAIL");
        IDirect3DSurface9_UnlockRect(Sys);
    }
    IDirect3DDevice9_Present(Dev, NULL, NULL, NULL, NULL);
    return 0;
}
