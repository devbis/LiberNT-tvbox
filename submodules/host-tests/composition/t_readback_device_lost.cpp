/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The compositor reads window surfaces again after a GPU reset removed its readback device
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <initializer_list>
#include <math.h>
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windows.h>
#undef __null
#include "base/system/dwm/dxreadback.cpp"
#include "base/system/dwm/gpuretry.h"
typedef struct _IRP *PIRP;
typedef struct _KDPC *PRKDPC;
typedef struct _KTIMER *PKTIMER;
#include <hostrt.h>

enum { Size = 4, MethodCount = 160 };

struct FakeObject
{
    void **Methods;
    LONG References;
    BOOL Removed;
    ULONG Pixels[Size][Size];
};

static void *TextureMethods[MethodCount], *DeviceMethods[MethodCount], *ContextMethods[MethodCount];
static void *FactoryMethods[MethodCount], *AdapterMethods[MethodCount];
static FakeObject TheFactory = {FactoryMethods, 1}, TheAdapter = {AdapterMethods, 1};
static FakeObject *Current;
static ULONG Shared = 1;
static BOOL CreateFails;
static DWORD Now = 1000;
static int Creations, Objects, HeapBlocks;

template<class Method> static void SetMethod(void **Methods, Method Slot, void *Function)
{
    size_t Offset;

    memcpy(&Offset, &Slot, sizeof(Offset));
    Offset = (Offset - 1) / sizeof(void *);
    HOST_CHECK(Offset < MethodCount);
    Methods[Offset] = Function;
}

static HRESULT Nothing(void) { return S_OK; }

static FakeObject *NewObject(void **Methods)
{
    FakeObject *Object = (FakeObject *)calloc(1, sizeof(*Object));

    Object->Methods = Methods;
    Object->References = 1;
    Objects++;
    return Object;
}

static ULONG DropReference(FakeObject *Object)
{
    HOST_CHECK(Object->References > 0);
    if (--Object->References != 0)
        return Object->References;
    Objects--;
    free(Object);
    return 0;
}

static HRESULT RemovedReason(FakeObject *Device) { return Device->Removed ? DXGI_ERROR_DEVICE_RESET : S_OK; }

static HRESULT OpenShared(FakeObject *Device, HANDLE Share, REFIID Interface, FakeObject **Texture)
{
    if (Device->Removed)
        return DXGI_ERROR_DEVICE_REMOVED;
    *Texture = NewObject(TextureMethods);
    return S_OK;
}

static HRESULT CreateTexture(FakeObject *Device, const D3D11_TEXTURE2D_DESC *Desc, const void *Initial, FakeObject **Texture)
{
    return OpenShared(Device, NULL, IID_ID3D11Texture2D, Texture);
}

static void GetTextureDesc(FakeObject *Texture, D3D11_TEXTURE2D_DESC *Desc)
{
    ZeroMemory(Desc, sizeof(*Desc));
    Desc->Width = Desc->Height = Size;
    Desc->MipLevels = Desc->ArraySize = Desc->SampleDesc.Count = 1;
    Desc->Format = DXGI_FORMAT_B8G8R8A8_UNORM;
}

static void CopyTexture(FakeObject *Context, FakeObject *To, FakeObject *From)
{
    if (Current->Removed)
        return;
    for (ULONG (&Row)[Size] : To->Pixels)
        for (ULONG &Pixel : Row)
            Pixel = Shared;
}

static HRESULT MapTexture(FakeObject *Context, FakeObject *Texture, UINT Subresource, D3D11_MAP Type, UINT Flags, D3D11_MAPPED_SUBRESOURCE *Mapped)
{
    Mapped->pData = Texture->Pixels;
    Mapped->RowPitch = sizeof(Texture->Pixels[0]);
    return S_OK;
}

static HRESULT EnumAdapters(FakeObject *Factory, UINT Index, FakeObject **Adapter)
{
    *Adapter = &TheAdapter;
    return Index == 0 ? S_OK : DXGI_ERROR_NOT_FOUND;
}

static HRESULT GetAdapterDesc(FakeObject *Adapter, DXGI_ADAPTER_DESC1 *Desc)
{
    ZeroMemory(Desc, sizeof(*Desc));
    Desc->AdapterLuid.LowPart = 7;
    return S_OK;
}

static HRESULT WINAPI CreateFactory(REFIID Interface, void **Factory)
{
    *Factory = &TheFactory;
    return S_OK;
}

static HRESULT WINAPI CreateDevice(IDXGIAdapter *Adapter, D3D_DRIVER_TYPE Type, HMODULE Software, UINT Flags,
                                   const D3D_FEATURE_LEVEL *Levels, UINT LevelCount, UINT Version, ID3D11Device **Device,
                                   D3D_FEATURE_LEVEL *Level, ID3D11DeviceContext **Context)
{
    Creations++;
    if (CreateFails)
        return E_FAIL;
    Current = NewObject(DeviceMethods);
    *Device = (ID3D11Device *)Current;
    *Context = (ID3D11DeviceContext *)NewObject(ContextMethods);
    return S_OK;
}

extern "C" {
const IID IID_ID3D11Texture2D = {1};
const IID IID_IDXGIFactory1 = {2};
HMODULE WINAPI LoadLibraryW(LPCWSTR Name) { return (HMODULE)&TheFactory; }
FARPROC WINAPI GetProcAddress(HMODULE Module, LPCSTR Name)
{
    return !strcmp(Name, "D3D11CreateDevice") ? (FARPROC)CreateDevice : (FARPROC)CreateFactory;
}
HANDLE WINAPI GetProcessHeap(void) { return &TheFactory; }
LPVOID WINAPI HeapAlloc(HANDLE Heap, DWORD Flags, SIZE_T Bytes) { HeapBlocks++; return calloc(1, Bytes); }
BOOL WINAPI HeapFree(HANDLE Heap, DWORD Flags, LPVOID Block) { HeapBlocks--; free(Block); return TRUE; }
DWORD WINAPI GetTickCount(void) { return Now; }
}

static BOOL Shows(DWM_WIN *Window)
{
    ULONG Pitch;
    const ULONG *Pixels;

    Shared++;
    Window->DxUpdateId++;
    Pixels = (const ULONG *)DwmDxReadbackSurface(Window, &Pitch);
    return Pixels != NULL && Pixels[0] == Shared && Pixels[Size * Size - 1] == Shared;
}

int main(void)
{
    DWM_WIN First = {}, Second;

    for (void **Methods : {TextureMethods, DeviceMethods, ContextMethods, FactoryMethods, AdapterMethods})
        for (int Index = 0; Index < MethodCount; Index++)
            Methods[Index] = (void *)Nothing;
    for (void **Methods : {TextureMethods, DeviceMethods, ContextMethods})
        SetMethod(Methods, &IUnknown::Release, (void *)DropReference);
    SetMethod(TextureMethods, &ID3D11Texture2D::GetDesc, (void *)GetTextureDesc);
    SetMethod(DeviceMethods, &ID3D11Device::OpenSharedResource, (void *)OpenShared);
    SetMethod(DeviceMethods, &ID3D11Device::CreateTexture2D, (void *)CreateTexture);
    SetMethod(DeviceMethods, &ID3D11Device::GetDeviceRemovedReason, (void *)RemovedReason);
    SetMethod(ContextMethods, &ID3D11DeviceContext::CopyResource, (void *)CopyTexture);
    SetMethod(ContextMethods, &ID3D11DeviceContext::Map, (void *)MapTexture);
    SetMethod(FactoryMethods, &IDXGIFactory1::EnumAdapters1, (void *)EnumAdapters);
    SetMethod(AdapterMethods, &IDXGIAdapter1::GetDesc1, (void *)GetAdapterDesc);

    First.SurfaceId = 1;
    First.DxGlobalShare = 90;
    First.DxGeneration = 1;
    First.DxWidth = First.DxHeight = Size;
    First.DxFormat = DWM_DX_FORMAT_B8G8R8A8_UNORM;
    First.DxAdapterLuid.LowPart = 7;
    Second = First;
    Second.SurfaceId = 2;
    Second.DxGlobalShare = 91;
    HOST_CHECK(Shows(&First) && Shows(&Second) && Creations == 1);

    Current->Removed = TRUE;
    HOST_CHECK_MSG(!Shows(&First) && !DwmDxReadbackCurrent(&First), "an old picture passes for the new one");
    HOST_CHECK_MSG(!DwmDxReadbackCurrent(&Second), "a surface of the removed device is kept");
    HOST_CHECK_MSG(Shows(&First), "a window stays empty after the reset");
    HOST_CHECK_MSG(Shows(&Second), "another window stays empty after the reset");
    HOST_CHECK_MSG(Creations == 2, "%d devices created, not 2", Creations);

    Current->Removed = TRUE;
    First.DxGlobalShare = 92;
    First.DxGeneration++;
    HOST_CHECK_MSG(Shows(&First), "a window created after the reset stays empty");

    Current->Removed = CreateFails = TRUE;
    Creations = 0;
    HOST_CHECK(!Shows(&First));
    for (int Frame = 0; Frame < 10; Frame++)
        HOST_CHECK(!Shows(&First));
    HOST_CHECK_MSG(Creations == 1, "%d attempts at once", Creations);
    CreateFails = FALSE;
    Now += DwmGpuRetryDelay(DWM_GPU_RETRY_MAX_DOUBLINGS);
    HOST_CHECK_MSG(Shows(&First), "a failed attempt is final");

    DwmDxReadbackCleanup();
    HOST_CHECK_MSG(Objects == 0 && HeapBlocks == 0, "%d objects and %d blocks left", Objects, HeapBlocks);
    return HOST_CHECK_DONE();
}
