/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The compositor finds an adapter for a screen whose own adapter cannot render
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <initializer_list>
#include <stdio.h>
#include <assert.h>
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windows.h>
#undef __null
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dkmthk.h>
#include "base/system/dwm/gpulayout.h"
typedef struct _IRP *PIRP;
typedef struct _KDPC *PRKDPC;
typedef struct _KTIMER *PKTIMER;
#include <hostrt.h>

enum { MethodCount = 160, Screen = 4, Mali = 3, Software = 5 };

struct FakeObject
{
    void **Methods;
    ULONG Luid;
};

struct KernelAdapter
{
    ULONG Luid;
    const WCHAR *Driver;
    BOOL Render, SoftwareDevice;
    UINT VendorId, DeviceId;
};

static struct
{
    HMODULE Runtime, Dxgi;
    HWND Window;
    ID3D11Device *Device, *ScanoutDevice;
    ID3D11DeviceContext *Context, *ScanoutContext;
    IDXGIAdapter1 *ScanoutAdapter;
    BOOL Software;
    char Renderer[128];
    LUID AdapterLuid, OutputAdapterLuid;
} State;

static void *FactoryMethods[MethodCount], *AdapterMethods[MethodCount], *OutputMethods[MethodCount];
static void *DeviceMethods[MethodCount], *DxgiDeviceMethods[MethodCount];
static FakeObject TheFactory = {FactoryMethods}, TheOutput = {OutputMethods};
static FakeObject Adapters[8], Devices[8], DxgiDevices[8];
static const KernelAdapter *Machine;
static ULONG MachineCount, OutputLister, ScreenOwner;
static BOOL ComposeOnRenderAdapter;

static BOOL CheckSharedSurfaceSupport(void) { return TRUE; }
extern "C" void DwmGpuLog(const char *Message) { fputs(Message, stderr); }

#include "adapter_choice.h"

template<class Method> static void SetMethod(void **Methods, Method Slot, void *Function)
{
    size_t Offset;

    memcpy(&Offset, &Slot, sizeof(Offset));
    Offset = (Offset - 1) / sizeof(void *);
    HOST_CHECK(Offset < MethodCount);
    Methods[Offset] = Function;
}

static HRESULT Nothing(void) { return S_OK; }

static const KernelAdapter *Find(ULONG Luid)
{
    for (ULONG Index = 0; Index < MachineCount; ++Index)
        if (Machine[Index].Luid == Luid)
            return &Machine[Index];
    return NULL;
}

/* DXGI lists the adapters that render, in the order of the machine */
static HRESULT EnumAdapters(FakeObject *, UINT Index, FakeObject **Adapter)
{
    for (ULONG Entry = 0; Entry < MachineCount; ++Entry)
    {
        if (!Machine[Entry].Render || Index-- != 0)
            continue;
        *Adapter = &Adapters[Machine[Entry].Luid];
        return S_OK;
    }
    return DXGI_ERROR_NOT_FOUND;
}

static HRESULT GetAdapterDesc(FakeObject *Adapter, DXGI_ADAPTER_DESC1 *Desc)
{
    const KernelAdapter *Entry = Find(Adapter->Luid);

    ZeroMemory(Desc, sizeof(*Desc));
    Desc->VendorId = Entry->VendorId;
    Desc->DeviceId = Entry->DeviceId;
    Desc->AdapterLuid.LowPart = Entry->Luid;
    return S_OK;
}

static HRESULT GetDeviceAdapterDesc(FakeObject *Adapter, DXGI_ADAPTER_DESC *Desc)
{
    DXGI_ADAPTER_DESC1 Full;

    GetAdapterDesc(Adapter, &Full);
    ZeroMemory(Desc, sizeof(*Desc));
    Desc->VendorId = Full.VendorId;
    Desc->DeviceId = Full.DeviceId;
    Desc->AdapterLuid = Full.AdapterLuid;
    return S_OK;
}

static HRESULT EnumOutputs(FakeObject *Adapter, UINT Index, FakeObject **Output)
{
    if (Adapter->Luid != OutputLister || Index != 0)
        return DXGI_ERROR_NOT_FOUND;
    *Output = &TheOutput;
    return S_OK;
}

static HRESULT GetOutputDesc(FakeObject *, DXGI_OUTPUT_DESC *Desc)
{
    ZeroMemory(Desc, sizeof(*Desc));
    lstrcpynW(Desc->DeviceName, L"\\\\.\\DISPLAY1", ARRAYSIZE(Desc->DeviceName));
    Desc->AttachedToDesktop = TRUE;
    Desc->Monitor = (HMONITOR)&TheOutput;
    return S_OK;
}

static HRESULT QueryDevice(FakeObject *Device, REFIID, FakeObject **Interface)
{
    *Interface = &DxgiDevices[Device->Luid];
    return S_OK;
}

static HRESULT GetDeviceAdapter(FakeObject *Device, FakeObject **Adapter)
{
    *Adapter = &Adapters[Device->Luid];
    return S_OK;
}

static HRESULT WINAPI FakeFactory(REFIID, void **Factory)
{
    *Factory = &TheFactory;
    return S_OK;
}

static HRESULT WINAPI FakeDevice(IDXGIAdapter *Adapter, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
                                 ID3D11Device **Device, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **Context)
{
    *Device = (ID3D11Device *)&Devices[((FakeObject *)Adapter)->Luid];
    *Context = (ID3D11DeviceContext *)*Device;
    return S_OK;
}

extern "C" {
const IID IID_IDXGIFactory1 = {1};
const IID IID_IDXGIDevice = {2};
const IID IID_IDXGIDevice1 = {3};

FARPROC WINAPI GetProcAddress(HMODULE, LPCSTR Name)
{
    return !strcmp(Name, "D3D11CreateDevice") ? (FARPROC)FakeDevice : (FARPROC)FakeFactory;
}

HMONITOR WINAPI MonitorFromWindow(HWND, DWORD) { return (HMONITOR)&TheOutput; }

LPWSTR WINAPI lstrcpynW(LPWSTR To, LPCWSTR From, int Count)
{
    int Index = 0;

    for (; Index + 1 < Count && From[Index]; ++Index)
        To[Index] = From[Index];
    To[Index] = 0;
    return To;
}

int WINAPI lstrcmpiW(LPCWSTR A, LPCWSTR B)
{
    for (; *A && *A == *B; ++A, ++B);
    return *A - *B;
}

int WINAPI WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, LPSTR, int, LPCSTR, LPBOOL) { return 0; }

BOOL WINAPI EnumDisplayDevicesW(LPCWSTR, DWORD Index, PDISPLAY_DEVICEW Device, DWORD)
{
    if (Index != 0)
        return FALSE;
    lstrcpynW(Device->DeviceName, L"\\\\.\\DISPLAY1", ARRAYSIZE(Device->DeviceName));
    Device->StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE;
    return TRUE;
}

LSTATUS WINAPI RegOpenKeyExW(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY Key)
{
    *Key = (HKEY)&TheFactory;
    return ComposeOnRenderAdapter ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI RegQueryValueExW(HKEY, LPCWSTR, LPDWORD, LPDWORD Type, LPBYTE Data, LPDWORD)
{
    *Type = REG_DWORD;
    *(DWORD *)Data = 1;
    return ERROR_SUCCESS;
}

LSTATUS WINAPI RegCloseKey(HKEY) { return ERROR_SUCCESS; }

NTSTATUS WINAPI D3DKMTOpenAdapterFromLuid(CONST D3DKMT_OPENADAPTERFROMLUID *Request)
{
    D3DKMT_OPENADAPTERFROMLUID *Open = (D3DKMT_OPENADAPTERFROMLUID *)Request;

    Open->hAdapter = Open->AdapterLuid.LowPart;
    return Find(Open->hAdapter) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS WINAPI D3DKMTOpenAdapterFromGdiDisplayName(D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME *Open)
{
    if (!Open->DeviceName[0])
        return STATUS_INVALID_PARAMETER;
    Open->hAdapter = Open->AdapterLuid.LowPart = ScreenOwner;
    Open->AdapterLuid.HighPart = 0;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI D3DKMTCloseAdapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

NTSTATUS WINAPI D3DKMTQueryAdapterInfo(const D3DKMT_QUERYADAPTERINFO *Query)
{
    const KernelAdapter *Entry = Find(Query->hAdapter);

    if (Query->Type == KMTQAITYPE_ADAPTERTYPE)
    {
        D3DKMT_ADAPTERTYPE *Type = (D3DKMT_ADAPTERTYPE *)Query->pPrivateDriverData;
        Type->RenderSupported = Entry->Render;
        Type->SoftwareDevice = Entry->SoftwareDevice;
        return STATUS_SUCCESS;
    }
    HOST_CHECK(Query->Type == KMTQAITYPE_UMDRIVERNAME);
    if (Entry->Driver == NULL)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    lstrcpynW(((D3DKMT_UMDFILENAMEINFO *)Query->pPrivateDriverData)->UmdFileName, Entry->Driver, MAX_PATH);
    return STATUS_SUCCESS;
}
}

/* The adapter that composes, or 0; the adapter that presents its copies goes to Scanout */
static ULONG Choose(const KernelAdapter *Entries, ULONG Count, ULONG Owner, ULONG Lister, BOOL OnRenderAdapter, ULONG *Scanout)
{
    IDXGIAdapter1 *Selected = NULL;

    ZeroMemory(&State, sizeof(State));
    State.Runtime = State.Dxgi = (HMODULE)&TheFactory;
    Machine = Entries;
    MachineCount = Count;
    ScreenOwner = Owner;
    OutputLister = Lister;
    ComposeOnRenderAdapter = OnRenderAdapter;
    if (!CreateDevice(&Selected))
        return 0;
    *Scanout = State.ScanoutAdapter ? ((FakeObject *)State.ScanoutAdapter)->Luid : 0;
    HOST_CHECK(State.AdapterLuid.LowPart == ((FakeObject *)Selected)->Luid && State.OutputAdapterLuid.LowPart == Owner);
    return ((FakeObject *)Selected)->Luid;
}

int main(void)
{
    /* Basic Display names the driver of the software adapter although it cannot render */
    static const KernelAdapter BasicDisplay[] =
    {
        {Mali, L"malid3d.dll", TRUE, FALSE, 0, 0},
        {Screen, L"softgpud3d.dll", FALSE, TRUE, 0, 0},
        {Software, L"softgpud3d.dll", TRUE, TRUE, 0x1414, 0x8c},
    };
    static const KernelAdapter DisplayOnly[] =
    {
        {Mali, L"malid3d.dll", TRUE, FALSE, 0, 0},
        {Screen, NULL, FALSE, FALSE, 0, 0},
        {Software, L"softgpud3d.dll", TRUE, TRUE, 0x1414, 0x8c},
    };
    static const KernelAdapter FullGpu[] =
    {
        {Screen, L"gpu.dll", TRUE, FALSE, 0x1002, 1},
        {Software, L"softgpud3d.dll", TRUE, TRUE, 0x1414, 0x8c},
    };
    ULONG Chosen, Scanout = 0;

    for (void **Methods : {FactoryMethods, AdapterMethods, OutputMethods, DeviceMethods, DxgiDeviceMethods})
        for (int Index = 0; Index < MethodCount; Index++)
            Methods[Index] = (void *)Nothing;
    for (ULONG Luid = 0; Luid < ARRAYSIZE(Adapters); ++Luid)
    {
        Adapters[Luid] = {AdapterMethods, Luid};
        Devices[Luid] = {DeviceMethods, Luid};
        DxgiDevices[Luid] = {DxgiDeviceMethods, Luid};
    }
    SetMethod(FactoryMethods, &IDXGIFactory1::EnumAdapters1, (void *)EnumAdapters);
    SetMethod(AdapterMethods, &IDXGIAdapter1::GetDesc1, (void *)GetAdapterDesc);
    SetMethod(AdapterMethods, &IDXGIAdapter::GetDesc, (void *)GetDeviceAdapterDesc);
    SetMethod(AdapterMethods, &IDXGIAdapter::EnumOutputs, (void *)EnumOutputs);
    SetMethod(OutputMethods, &IDXGIOutput::GetDesc, (void *)GetOutputDesc);
    SetMethod(DeviceMethods, static_cast<HRESULT (WINAPI IUnknown::*)(REFIID, void **)>(&IUnknown::QueryInterface),
              (void *)QueryDevice);
    SetMethod(DxgiDeviceMethods, &IDXGIDevice::GetAdapter, (void *)GetDeviceAdapter);

    Chosen = Choose(BasicDisplay, ARRAYSIZE(BasicDisplay), Screen, Mali, TRUE, &Scanout);
    HOST_CHECK_MSG(Chosen == Mali && Scanout == Software, "Basic Display, GPU wanted: adapter %u composes, %u presents",
                   (unsigned)Chosen, (unsigned)Scanout);
    Chosen = Choose(BasicDisplay, ARRAYSIZE(BasicDisplay), Screen, Mali, FALSE, &Scanout);
    HOST_CHECK_MSG(Chosen == Software && Scanout == 0, "Basic Display: adapter %u composes, %u presents", (unsigned)Chosen,
                   (unsigned)Scanout);
    Chosen = Choose(DisplayOnly, ARRAYSIZE(DisplayOnly), Screen, Mali, TRUE, &Scanout);
    HOST_CHECK_MSG(Chosen == Mali && Scanout == Software, "display-only driver, GPU wanted: adapter %u composes, %u presents",
                   (unsigned)Chosen, (unsigned)Scanout);
    Chosen = Choose(DisplayOnly, ARRAYSIZE(DisplayOnly), Screen, Mali, FALSE, &Scanout);
    HOST_CHECK_MSG(Chosen == Software && Scanout == 0, "display-only driver: adapter %u composes, %u presents", (unsigned)Chosen,
                   (unsigned)Scanout);
    Chosen = Choose(FullGpu, ARRAYSIZE(FullGpu), Screen, Screen, TRUE, &Scanout);
    HOST_CHECK_MSG(Chosen == Screen && Scanout == 0, "a GPU with its own screen: adapter %u composes, %u presents",
                   (unsigned)Chosen, (unsigned)Scanout);
    return HOST_CHECK_DONE();
}
