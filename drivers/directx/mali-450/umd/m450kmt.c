/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     D3DKMT wrapper that gives a Mesa lima winsys buffers, GPU VA windows and GP/PP job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntstatus.h>
#define WIN32_NO_STATUS

#include <windef.h>
#include <winbase.h>

#include <d3dkmthk.h>
#include <d3dumddi.h>
#include "../mali450_abi.h"
#include "m450kmt.h"
#include <wingdi.h>
#include <libernt/drivers/directx/softgpu_2d_shared.h>

#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)

#define M450KMT_SYNC_BYTES      4096UL
#define M450KMT_MAX_BO_BYTES    ((ULONG)SOFTGPU_MAX_ALLOCATION_SLAB_SIZE)
#define M450KMT_REQUIRED_CAPS   (M450_CAP_HARDWARE_READY | M450_CAP_JOB_SUBMIT)

struct _M450KMT_DEVICE
{
    D3DKMT_HANDLE hAdapter;
    D3DKMT_HANDLE hDevice;
    D3DKMT_HANDLE hContext;
    PVOID CommandBuffer;
    UINT CommandBufferSize;
    D3DDDI_ALLOCATIONLIST *AllocationList;
    UINT AllocationListSize;
    D3DDDI_PATCHLOCATIONLIST *PatchLocationList;
    UINT PatchLocationListSize;
    M450KMT_BO Sync;
    M450_ESCAPE_INFO Info;
    CRITICAL_SECTION SubmitLock;
    BOOL SubmitLockInitialized;
    CRITICAL_SECTION WaitLock;
    BOOL WaitLockInitialized;
    BOOL Runtime;
    HANDLE RtAdapter;
    HANDLE RtDevice;
    HANDLE RtContext;
    D3DDDI_DEVICECALLBACKS Cb;
};

#define M450KMT_RESOURCE_MAGIC   0x524B3534UL /* '45KR' */
#define M450KMT_RESOURCE_VERSION 1UL

typedef struct _M450KMT_RESOURCE_PRIVATE
{
    ULONG Magic;
    ULONG Version;
    ULONG BoSize;
    ULONG DataSize;
    UCHAR Data[M450KMT_RESOURCE_DATA_MAX];
} M450KMT_RESOURCE_PRIVATE;

static NTSTATUS
M450KmtFromHresult(_In_ HRESULT Result)
{
    if (SUCCEEDED(Result))
        return STATUS_SUCCESS;
    if (Result == E_OUTOFMEMORY)
        return STATUS_NO_MEMORY;
    if (Result == E_INVALIDARG)
        return STATUS_INVALID_PARAMETER;
    if (Result == E_NOTIMPL)
        return STATUS_NOT_SUPPORTED;
    if (Result == DXGI_DDI_ERR_WASSTILLDRAWING || Result == D3DDDIERR_WASSTILLDRAWING)
        return STATUS_GRAPHICS_ALLOCATION_BUSY;
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS
M450KmtLock(_In_ M450KMT_DEVICE *Device, _In_ D3DKMT_HANDLE Allocation, _In_ BOOL DoNotWait, _Out_ PVOID *Data)
{
    D3DKMT_LOCK Lock;
    D3DDDICB_LOCK RtLock;
    NTSTATUS Status;

    *Data = NULL;
    if (Device->Runtime)
    {
        RtlZeroMemory(&RtLock, sizeof(RtLock));
        RtLock.hAllocation = Allocation;
        RtLock.Flags.DonotWait = DoNotWait ? 1 : 0;
        Status = M450KmtFromHresult(Device->Cb.pfnLockCb(Device->RtDevice, &RtLock));
        if (NT_SUCCESS(Status))
            *Data = RtLock.pData;
        return Status;
    }
    RtlZeroMemory(&Lock, sizeof(Lock));
    Lock.hDevice = Device->hDevice;
    Lock.hAllocation = Allocation;
    Lock.Flags.DonotWait = DoNotWait ? 1 : 0;
    Status = D3DKMTLock(&Lock);
    if (NT_SUCCESS(Status))
        *Data = Lock.pData;
    return Status;
}

static NTSTATUS
M450KmtUnlock(_In_ M450KMT_DEVICE *Device, _In_ D3DKMT_HANDLE Allocation)
{
    D3DKMT_UNLOCK Unlock;
    D3DDDICB_UNLOCK RtUnlock;

    if (Device->Runtime)
    {
        RtlZeroMemory(&RtUnlock, sizeof(RtUnlock));
        RtUnlock.NumAllocations = 1;
        RtUnlock.phAllocations = &Allocation;
        return M450KmtFromHresult(Device->Cb.pfnUnlockCb(Device->RtDevice, &RtUnlock));
    }
    RtlZeroMemory(&Unlock, sizeof(Unlock));
    Unlock.hDevice = Device->hDevice;
    Unlock.NumAllocations = 1;
    Unlock.phAllocations = &Allocation;
    return D3DKMTUnlock(&Unlock);
}

static NTSTATUS
M450KmtEscape(_In_ M450KMT_DEVICE *Device, _Inout_ PVOID Data, _In_ UINT Size)
{
    D3DKMT_ESCAPE Escape;
    D3DDDICB_ESCAPE RtEscape;

    if (Device->Runtime)
    {
        RtlZeroMemory(&RtEscape, sizeof(RtEscape));
        RtEscape.hDevice = Device->RtDevice;
        RtEscape.pPrivateDriverData = Data;
        RtEscape.PrivateDriverDataSize = Size;
        return M450KmtFromHresult(Device->Cb.pfnEscapeCb(Device->RtAdapter, &RtEscape));
    }
    RtlZeroMemory(&Escape, sizeof(Escape));
    Escape.hAdapter = Device->hAdapter;
    Escape.hDevice = Device->hDevice;
    Escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    Escape.pPrivateDriverData = Data;
    Escape.PrivateDriverDataSize = Size;
    return D3DKMTEscape(&Escape);
}

static NTSTATUS
M450KmtValidateInfo(_In_ const M450_ESCAPE_INFO *Info)
{
    if (Info->Magic != M450_ESCAPE_MAGIC || Info->AbiVersion != M450_ESCAPE_ABI_VERSION ||
        !NT_SUCCESS(Info->InitializationStatus) || (Info->Caps & M450KMT_REQUIRED_CAPS) != M450KMT_REQUIRED_CAPS ||
        Info->PpCount == 0 || Info->PpCount > M450_MAX_PP)
    {
        return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
M450KmtCreateContext(_Inout_ M450KMT_DEVICE *Device)
{
    D3DKMT_CREATECONTEXT Create;
    D3DDDICB_CREATECONTEXT RtCreate;
    NTSTATUS Status;

    RtlZeroMemory(&Create, sizeof(Create));
    if (Device->Runtime)
    {
        RtlZeroMemory(&RtCreate, sizeof(RtCreate));
        RtCreate.NodeOrdinal = 0;
        RtCreate.EngineAffinity = 1;
        Status = M450KmtFromHresult(Device->Cb.pfnCreateContextCb(Device->RtDevice, &RtCreate));
        if (!NT_SUCCESS(Status))
            return Status;
        Device->RtContext = RtCreate.hContext;
        Create.hContext = RtCreate.hContext != NULL;
        Create.pCommandBuffer = RtCreate.pCommandBuffer;
        Create.CommandBufferSize = RtCreate.CommandBufferSize;
        Create.pAllocationList = RtCreate.pAllocationList;
        Create.AllocationListSize = RtCreate.AllocationListSize;
        Create.pPatchLocationList = RtCreate.pPatchLocationList;
        Create.PatchLocationListSize = RtCreate.PatchLocationListSize;
    }
    else
    {
        Create.hDevice = Device->hDevice;
        Create.NodeOrdinal = 0;
        Create.EngineAffinity = 1;
        Create.ClientHint = D3DKMT_CLIENTHINT_OPENGL;
        Status = D3DKMTCreateContext(&Create);
        if (!NT_SUCCESS(Status))
            return Status;
        Device->hContext = Create.hContext;
    }
    if (Create.hContext == 0 || Create.pCommandBuffer == NULL || Create.pAllocationList == NULL ||
        Create.CommandBufferSize < sizeof(M450_SUBMIT) + M450_MAX_MAPPINGS * sizeof(M450_SUBMIT_MAPPING) ||
        Create.AllocationListSize < M450_MAX_MAPPINGS + 2)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    Device->CommandBuffer = Create.pCommandBuffer;
    Device->CommandBufferSize = Create.CommandBufferSize;
    Device->AllocationList = Create.pAllocationList;
    Device->AllocationListSize = Create.AllocationListSize;
    Device->PatchLocationList = Create.pPatchLocationList;
    Device->PatchLocationListSize = Create.PatchLocationListSize;
    return STATUS_SUCCESS;
}

static NTSTATUS
M450KmtStart(_Inout_ M450KMT_DEVICE *Device)
{
    NTSTATUS Status;

    Device->Info.Magic = M450_ESCAPE_MAGIC;
    Device->Info.Size = sizeof(Device->Info);
    Status = M450KmtEscape(Device, &Device->Info, sizeof(Device->Info));
    if (!NT_SUCCESS(Status))
        return Status;
    Status = M450KmtValidateInfo(&Device->Info);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = M450KmtCreateContext(Device);
    if (!NT_SUCCESS(Status))
        return Status;
    return m450kmt_bo_create(Device, M450KMT_SYNC_BYTES, &Device->Sync);
}

static M450KMT_DEVICE *
M450KmtAlloc(VOID)
{
    M450KMT_DEVICE *Device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Device));

    if (Device == NULL)
        return NULL;
    InitializeCriticalSection(&Device->SubmitLock);
    Device->SubmitLockInitialized = TRUE;
    InitializeCriticalSection(&Device->WaitLock);
    Device->WaitLockInitialized = TRUE;
    return Device;
}

/* Takes ownership of hAdapter: it is closed by m450kmt_close() on failure. */
static NTSTATUS
M450KmtOpenOnAdapter(_Inout_ M450KMT_DEVICE *Device, _In_ D3DKMT_HANDLE hAdapter)
{
    D3DKMT_CREATEDEVICE CreateDevice;
    NTSTATUS Status;

    Device->hAdapter = hAdapter;
    RtlZeroMemory(&CreateDevice, sizeof(CreateDevice));
    CreateDevice.hAdapter = Device->hAdapter;
    Status = D3DKMTCreateDevice(&CreateDevice);
    if (!NT_SUCCESS(Status))
        return Status;
    Device->hDevice = CreateDevice.hDevice;
    return M450KmtStart(Device);
}

#define M450KMT_MAX_ENUM_ADAPTERS 16

/*
 * The Mali-450 is a render-only adapter next to the display adapter, so it has no GDI display name: look through
 * every adapter and take the one whose private escape answers as a Mali-450. The display name is the fallback for
 * a scanout-capable build.
 */
M450KMT_STATUS
m450kmt_open(M450KMT_DEVICE **DeviceOut)
{
    D3DKMT_ADAPTERINFO Infos[M450KMT_MAX_ENUM_ADAPTERS];
    D3DKMT_ENUMADAPTERS2 Enum;
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME OpenAdapter;
    M450KMT_DEVICE *Device;
    NTSTATUS Status = STATUS_NOT_SUPPORTED;
    ULONG Index;
    ULONG Found = 0;

    if (DeviceOut == NULL)
        return STATUS_INVALID_PARAMETER;
    *DeviceOut = NULL;

    RtlZeroMemory(Infos, sizeof(Infos));
    RtlZeroMemory(&Enum, sizeof(Enum));
    Enum.NumAdapters = M450KMT_MAX_ENUM_ADAPTERS;
    Enum.pAdapters = Infos;
    if (NT_SUCCESS(D3DKMTEnumAdapters2(&Enum)))
    {
        Found = Enum.NumAdapters < M450KMT_MAX_ENUM_ADAPTERS ? Enum.NumAdapters : M450KMT_MAX_ENUM_ADAPTERS;
        for (Index = 0; Index < Found; ++Index)
        {
            if (*DeviceOut != NULL)
            {
                D3DKMT_CLOSEADAPTER Close;

                RtlZeroMemory(&Close, sizeof(Close));
                Close.hAdapter = Infos[Index].hAdapter;
                (void)D3DKMTCloseAdapter(&Close);
                continue;
            }
            Device = M450KmtAlloc();
            if (Device == NULL)
            {
                Status = STATUS_NO_MEMORY;
                continue;
            }
            Status = M450KmtOpenOnAdapter(Device, Infos[Index].hAdapter);
            if (NT_SUCCESS(Status))
                *DeviceOut = Device;
            else
                m450kmt_close(Device);
        }
        if (*DeviceOut != NULL)
            return STATUS_SUCCESS;
    }

    Device = M450KmtAlloc();
    if (Device == NULL)
        return STATUS_NO_MEMORY;
    RtlZeroMemory(&OpenAdapter, sizeof(OpenAdapter));
    wcscpy(OpenAdapter.DeviceName, L"\\\\.\\DISPLAY1");
    Status = D3DKMTOpenAdapterFromGdiDisplayName(&OpenAdapter);
    if (NT_SUCCESS(Status))
        Status = M450KmtOpenOnAdapter(Device, OpenAdapter.hAdapter);
    if (!NT_SUCCESS(Status))
    {
        m450kmt_close(Device);
        return Status;
    }
    *DeviceOut = Device;
    return STATUS_SUCCESS;
}

M450KMT_STATUS
m450kmt_open_umd(void *RuntimeAdapter, void *RuntimeDevice, const void *Callbacks, M450KMT_DEVICE **DeviceOut)
{
    M450KMT_DEVICE *Device;
    const D3DDDI_DEVICECALLBACKS *Cb = Callbacks;
    NTSTATUS Status;

    if (DeviceOut == NULL)
        return STATUS_INVALID_PARAMETER;
    *DeviceOut = NULL;
    if (RuntimeDevice == NULL || Cb == NULL || Cb->pfnAllocateCb == NULL || Cb->pfnDeallocateCb == NULL ||
        Cb->pfnLockCb == NULL || Cb->pfnUnlockCb == NULL || Cb->pfnRenderCb == NULL || Cb->pfnCreateContextCb == NULL ||
        Cb->pfnDestroyContextCb == NULL || Cb->pfnEscapeCb == NULL)
    {
        return STATUS_NOT_SUPPORTED;
    }
    Device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Device));
    if (Device == NULL)
        return STATUS_NO_MEMORY;
    InitializeCriticalSection(&Device->SubmitLock);
    Device->SubmitLockInitialized = TRUE;
    InitializeCriticalSection(&Device->WaitLock);
    Device->WaitLockInitialized = TRUE;
    Device->Runtime = TRUE;
    Device->RtAdapter = RuntimeAdapter;
    Device->RtDevice = RuntimeDevice;
    Device->Cb = *Cb;
    Status = M450KmtStart(Device);
    if (!NT_SUCCESS(Status))
    {
        m450kmt_close(Device);
        return Status;
    }
    *DeviceOut = Device;
    return STATUS_SUCCESS;
}

void
m450kmt_close(M450KMT_DEVICE *Device)
{
    if (Device == NULL)
        return;
    if (Device->Sync.hAllocation != 0)
        (void)m450kmt_bo_destroy(Device, &Device->Sync);
    if (Device->Runtime)
    {
        if (Device->RtContext != NULL)
        {
            D3DDDICB_DESTROYCONTEXT RtDestroy;

            RtlZeroMemory(&RtDestroy, sizeof(RtDestroy));
            RtDestroy.hContext = Device->RtContext;
            (void)Device->Cb.pfnDestroyContextCb(Device->RtDevice, &RtDestroy);
        }
    }
    else if (Device->hContext != 0)
    {
        D3DKMT_DESTROYCONTEXT Destroy;

        RtlZeroMemory(&Destroy, sizeof(Destroy));
        Destroy.hContext = Device->hContext;
        (void)D3DKMTDestroyContext(&Destroy);
    }
    if (Device->hDevice != 0)
    {
        D3DKMT_DESTROYDEVICE Destroy;

        RtlZeroMemory(&Destroy, sizeof(Destroy));
        Destroy.hDevice = Device->hDevice;
        (void)D3DKMTDestroyDevice(&Destroy);
    }
    if (Device->hAdapter != 0)
    {
        D3DKMT_CLOSEADAPTER Close;

        RtlZeroMemory(&Close, sizeof(Close));
        Close.hAdapter = Device->hAdapter;
        (void)D3DKMTCloseAdapter(&Close);
    }
    if (Device->SubmitLockInitialized)
        DeleteCriticalSection(&Device->SubmitLock);
    if (Device->WaitLockInitialized)
        DeleteCriticalSection(&Device->WaitLock);
    HeapFree(GetProcessHeap(), 0, Device);
}

void
m450kmt_info(const M450KMT_DEVICE *Device, M450KMT_INFO *InfoOut)
{
    InfoOut->GpVersion = Device->Info.GpVersion;
    InfoOut->PpVersion = Device->Info.PpVersion;
    InfoOut->PpCount = Device->Info.PpCount;
    InfoOut->L2Size = Device->Info.L2Size;
    InfoOut->ScreenWidth = Device->Info.ScreenWidth;
    InfoOut->ScreenHeight = Device->Info.ScreenHeight;
    InfoOut->ScreenPitch = Device->Info.ScreenPitch;
}

static void
M450KmtFillPrivate(
    _Out_ SOFTGPU_ALLOCATION_PRIVATE_DATA *Private,
    _In_ uint32_t Size,
    _In_opt_ const M450KMT_SURFACE *Surface)
{
    RtlZeroMemory(Private, sizeof(*Private));
    Private->Magic = SOFTGPU_ALLOCATION_PRIVATE_MAGIC;
    Private->Version = SOFTGPU_ALLOCATION_PRIVATE_VERSION;
    Private->PlaneCount = 1;
    if (Surface != NULL)
    {
        Private->Width = Surface->Width;
        Private->Height = Surface->Height;
        Private->BitsPerPixel = Surface->BitsPerPixel;
        Private->Pitch = Surface->Pitch;
        Private->Format = (D3DDDIFORMAT)Surface->D3dFormat;
        Private->StorageHeight = Surface->Height;
        Private->PlanePitches[0] = Surface->Pitch;
        return;
    }
    /* A DXVA compressed-buffer record is the miniport's plain linear byte buffer. */
    Private->Width = Size;
    Private->Height = 1;
    Private->BitsPerPixel = 8;
    Private->Pitch = Size;
    Private->Format = D3DDDIFMT_PICTUREPARAMSDATA;
    Private->StorageHeight = 1;
    Private->PlanePitches[0] = Size;
}

M450KMT_STATUS
m450kmt_resource_parse(
    const void *Private,
    uint32_t PrivateSize,
    uint32_t *BoSize,
    const void **ResourceData,
    uint32_t *ResourceDataSize)
{
    const M450KMT_RESOURCE_PRIVATE *Blob = Private;

    if (Blob == NULL || BoSize == NULL || ResourceData == NULL || ResourceDataSize == NULL ||
        PrivateSize < FIELD_OFFSET(M450KMT_RESOURCE_PRIVATE, Data) || Blob->Magic != M450KMT_RESOURCE_MAGIC ||
        Blob->Version != M450KMT_RESOURCE_VERSION || Blob->DataSize == 0 || Blob->DataSize > M450KMT_RESOURCE_DATA_MAX ||
        PrivateSize < FIELD_OFFSET(M450KMT_RESOURCE_PRIVATE, Data) + Blob->DataSize || Blob->BoSize == 0 ||
        Blob->BoSize > M450KMT_MAX_BO_BYTES)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *BoSize = Blob->BoSize;
    *ResourceData = Blob->Data;
    *ResourceDataSize = Blob->DataSize;
    return STATUS_SUCCESS;
}

static NTSTATUS
M450KmtRuntimeAllocate(
    _In_ M450KMT_DEVICE *Device,
    _In_opt_ HANDLE RuntimeResource,
    _In_opt_ const M450KMT_SURFACE *Surface,
    _In_ uint32_t Size,
    _In_opt_ const void *ResourceData,
    _In_ uint32_t ResourceDataSize,
    _Out_ M450KMT_BO *Bo)
{
    M450KMT_RESOURCE_PRIVATE ResourcePrivate;
    D3DDDICB_ALLOCATE Allocate;
    D3DDDI_ALLOCATIONINFO Info;
    SOFTGPU_ALLOCATION_PRIVATE_DATA Private;
    NTSTATUS Status;

    if (Size == 0 || Size > M450KMT_MAX_BO_BYTES)
        return STATUS_INVALID_PARAMETER;
    if (ResourceDataSize > M450KMT_RESOURCE_DATA_MAX || (ResourceDataSize != 0 && ResourceData == NULL))
        return STATUS_INVALID_PARAMETER;
    if (Surface != NULL &&
        (Surface->Width == 0 || Surface->Height == 0 || Surface->Pitch == 0 || Surface->BitsPerPixel == 0 ||
         (ULONGLONG)Surface->Pitch * Surface->Height > Size))
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(Bo, sizeof(*Bo));
    M450KmtFillPrivate(&Private, Size, Surface);
    RtlZeroMemory(&Info, sizeof(Info));
    RtlZeroMemory(&Allocate, sizeof(Allocate));
    Info.pPrivateDriverData = &Private;
    Info.PrivateDriverDataSize = sizeof(Private);
    if (Surface != NULL && Surface->Primary)
    {
        Info.Flags.Primary = 1;
        Info.VidPnSourceId = Surface->VidPnSourceId;
    }
    if (ResourceDataSize != 0)
    {
        RtlZeroMemory(&ResourcePrivate, sizeof(ResourcePrivate));
        ResourcePrivate.Magic = M450KMT_RESOURCE_MAGIC;
        ResourcePrivate.Version = M450KMT_RESOURCE_VERSION;
        ResourcePrivate.BoSize = Size;
        ResourcePrivate.DataSize = ResourceDataSize;
        RtlCopyMemory(ResourcePrivate.Data, ResourceData, ResourceDataSize);
        Allocate.pPrivateDriverData = &ResourcePrivate;
        Allocate.PrivateDriverDataSize = sizeof(ResourcePrivate);
    }
    Allocate.hResource = RuntimeResource;
    Allocate.NumAllocations = 1;
    Allocate.pAllocationInfo = &Info;
    Status = M450KmtFromHresult(Device->Cb.pfnAllocateCb(Device->RtDevice, &Allocate));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Info.hAllocation == 0)
        return STATUS_INVALID_DEVICE_STATE;
    Bo->hAllocation = Info.hAllocation;
    Bo->hResource = Allocate.hKMResource;
    Bo->RuntimeResource = RuntimeResource;
    Bo->Size = Size;
    return STATUS_SUCCESS;
}

M450KMT_STATUS
m450kmt_bo_create(M450KMT_DEVICE *Device, uint32_t Size, M450KMT_BO *Bo)
{
    D3DKMT_CREATEALLOCATION Create;
    D3DDDI_ALLOCATIONINFO Info;
    SOFTGPU_ALLOCATION_PRIVATE_DATA Private;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Size == 0 || Size > M450KMT_MAX_BO_BYTES)
        return STATUS_INVALID_PARAMETER;
    if (Device->Runtime)
        return M450KmtRuntimeAllocate(Device, NULL, NULL, Size, NULL, 0, Bo);
    RtlZeroMemory(Bo, sizeof(*Bo));
    M450KmtFillPrivate(&Private, Size, NULL);

    RtlZeroMemory(&Create, sizeof(Create));
    RtlZeroMemory(&Info, sizeof(Info));
    Info.pPrivateDriverData = &Private;
    Info.PrivateDriverDataSize = sizeof(Private);
    Create.hDevice = Device->hDevice;
    Create.NumAllocations = 1;
    Create.pAllocationInfo = &Info;
    Status = D3DKMTCreateAllocation(&Create);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Info.hAllocation == 0)
        return STATUS_INVALID_DEVICE_STATE;
    Bo->hAllocation = Info.hAllocation;
    Bo->Size = Size;
    return STATUS_SUCCESS;
}

M450KMT_STATUS
m450kmt_bo_map(M450KMT_DEVICE *Device, M450KMT_BO *Bo, void **CpuVaOut)
{
    PVOID Data;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || CpuVaOut == NULL || Bo->hAllocation == 0)
        return STATUS_INVALID_PARAMETER;
    if (Bo->CpuVa != NULL)
    {
        *CpuVaOut = Bo->CpuVa;
        return STATUS_SUCCESS;
    }
    Status = M450KmtLock(Device, Bo->hAllocation, FALSE, &Data);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Data == NULL)
    {
        (void)M450KmtUnlock(Device, Bo->hAllocation);
        return STATUS_INVALID_DEVICE_STATE;
    }
    Bo->CpuVa = Data;
    *CpuVaOut = Data;
    return STATUS_SUCCESS;
}

M450KMT_STATUS
m450kmt_bo_unmap(M450KMT_DEVICE *Device, M450KMT_BO *Bo)
{
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Bo->hAllocation == 0)
        return STATUS_INVALID_PARAMETER;
    MemoryBarrier();
    Status = M450KmtUnlock(Device, Bo->hAllocation);
    if (NT_SUCCESS(Status))
        Bo->CpuVa = NULL;
    return Status;
}

M450KMT_STATUS
m450kmt_bo_destroy(M450KMT_DEVICE *Device, M450KMT_BO *Bo)
{
    D3DKMT_DESTROYALLOCATION Destroy;
    D3DDDICB_DEALLOCATE RtDeallocate;
    D3DKMT_HANDLE Allocation;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Bo->hAllocation == 0)
        return STATUS_INVALID_PARAMETER;
    if (Bo->CpuVa != NULL)
        (void)m450kmt_bo_unmap(Device, Bo);
    Allocation = Bo->hAllocation;
    if (Device->Runtime)
    {
        RtlZeroMemory(&RtDeallocate, sizeof(RtDeallocate));
        RtDeallocate.hResource = Bo->RuntimeResource;
        RtDeallocate.NumAllocations = 1;
        RtDeallocate.HandleList = &Allocation;
        Status = M450KmtFromHresult(Device->Cb.pfnDeallocateCb(Device->RtDevice, &RtDeallocate));
        RtlZeroMemory(Bo, sizeof(*Bo));
        return Status;
    }
    RtlZeroMemory(&Destroy, sizeof(Destroy));
    Destroy.hDevice = Device->hDevice;
    Destroy.phAllocationList = &Allocation;
    Destroy.AllocationCount = 1;
    Status = D3DKMTDestroyAllocation(&Destroy);
    RtlZeroMemory(Bo, sizeof(*Bo));
    return Status;
}

M450KMT_STATUS
m450kmt_bo_create_runtime(
    M450KMT_DEVICE *Device,
    void *RuntimeResource,
    const M450KMT_SURFACE *Surface,
    uint32_t Size,
    const void *ResourceData,
    uint32_t ResourceDataSize,
    M450KMT_BO *Bo)
{
    if (Device == NULL || Bo == NULL || !Device->Runtime || RuntimeResource == NULL)
        return STATUS_INVALID_PARAMETER;
    return M450KmtRuntimeAllocate(Device, RuntimeResource, Surface, Size, ResourceData, ResourceDataSize, Bo);
}

void *
m450kmt_context(const M450KMT_DEVICE *Device)
{
    return Device->RtContext;
}

void
m450kmt_bo_set_runtime_resource(M450KMT_BO *Bo, void *RuntimeResource)
{
    Bo->RuntimeResource = RuntimeResource;
}

M450KMT_STATUS
m450kmt_bo_adopt_runtime(
    M450KMT_DEVICE *Device,
    void *RuntimeResource,
    uint32_t hAllocation,
    uint32_t Size,
    M450KMT_BO *Bo)
{
    if (Device == NULL || Bo == NULL || !Device->Runtime || RuntimeResource == NULL || hAllocation == 0 || Size == 0 ||
        Size > M450KMT_MAX_BO_BYTES)
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(Bo, sizeof(*Bo));
    Bo->hAllocation = hAllocation;
    Bo->RuntimeResource = RuntimeResource;
    Bo->Size = Size;
    return STATUS_SUCCESS;
}

static ULONG
M450KmtListIndex(
    _Inout_ D3DDDI_ALLOCATIONLIST *List,
    _Inout_ ULONG *Count,
    _In_ D3DKMT_HANDLE Allocation,
    _In_ BOOL Write)
{
    ULONG Index;

    for (Index = 0; Index < *Count; ++Index)
    {
        if (List[Index].hAllocation == Allocation)
        {
            if (Write)
                List[Index].WriteOperation = 1;
            return Index;
        }
    }
    List[*Count].hAllocation = Allocation;
    List[*Count].Value = 0;
    List[*Count].WriteOperation = Write ? 1 : 0;
    return (*Count)++;
}

static NTSTATUS
M450KmtRender(_Inout_ M450KMT_DEVICE *Device, _In_ ULONG Length, _In_ ULONG Allocations)
{
    D3DKMT_RENDER Render;
    D3DDDICB_RENDER RtRender;
    NTSTATUS Status;

    MemoryBarrier();
    if (Device->Runtime)
    {
        RtlZeroMemory(&RtRender, sizeof(RtRender));
        RtRender.hContext = Device->RtContext;
        RtRender.CommandLength = Length;
        RtRender.NumAllocations = Allocations;
        RtRender.NewCommandBufferSize = Device->CommandBufferSize;
        RtRender.NewAllocationListSize = Device->AllocationListSize;
        RtRender.NewPatchLocationListSize = Device->PatchLocationListSize;
        Status = M450KmtFromHresult(Device->Cb.pfnRenderCb(Device->RtDevice, &RtRender));
        if (NT_SUCCESS(Status))
        {
            Device->CommandBuffer = RtRender.pNewCommandBuffer;
            Device->CommandBufferSize = RtRender.NewCommandBufferSize;
            Device->AllocationList = RtRender.pNewAllocationList;
            Device->AllocationListSize = RtRender.NewAllocationListSize;
            Device->PatchLocationList = RtRender.pNewPatchLocationList;
            Device->PatchLocationListSize = RtRender.NewPatchLocationListSize;
        }
        return Status;
    }
    RtlZeroMemory(&Render, sizeof(Render));
    Render.hContext = Device->hContext;
    Render.CommandLength = Length;
    Render.AllocationCount = Allocations;
    Render.NewCommandBufferSize = Device->CommandBufferSize;
    Render.NewAllocationListSize = Device->AllocationListSize;
    Render.NewPatchLocationListSize = Device->PatchLocationListSize;
    Status = D3DKMTRender(&Render);
    if (NT_SUCCESS(Status))
    {
        Device->CommandBuffer = Render.pNewCommandBuffer;
        Device->CommandBufferSize = Render.NewCommandBufferSize;
        Device->AllocationList = Render.pNewAllocationList;
        Device->AllocationListSize = Render.NewAllocationListSize;
        Device->PatchLocationList = Render.pNewPatchLocationList;
        Device->PatchLocationListSize = Render.NewPatchLocationListSize;
    }
    return Status;
}

static NTSTATUS
M450KmtSubmit(
    _Inout_ M450KMT_DEVICE *Device,
    _In_opt_ const M450PACK_GP_JOB *Gp,
    _In_opt_ const M450PACK_PP_JOB *Pp,
    _In_opt_ const M450PACK_FLIP_JOB *Flip,
    _In_reads_(MapCount) const M450KMT_MAP *Maps,
    _In_ uint32_t MapCount,
    _In_opt_ const M450KMT_BO *Fence)
{
    M450PACK_MAP Pack[M450_MAX_MAPPINGS];
    M450_SUBMIT *Submit;
    ULONG Allocations = 0;
    ULONG Index;
    int PackStatus;
    NTSTATUS Status;

    if (Device == NULL || Maps == NULL || MapCount == 0 || MapCount > M450_MAX_MAPPINGS)
        return STATUS_INVALID_PARAMETER;
    if (m450pack_size(MapCount) > Device->CommandBufferSize)
        return STATUS_INVALID_BUFFER_SIZE;

    EnterCriticalSection(&Device->SubmitLock);
    /* The sync buffer is always entry 0 so every job fences against it. */
    (void)M450KmtListIndex(Device->AllocationList, &Allocations, Device->Sync.hAllocation, TRUE);
    if (Fence != NULL && Fence->hAllocation != 0)
        (void)M450KmtListIndex(Device->AllocationList, &Allocations, Fence->hAllocation, TRUE);
    for (Index = 0; Index < MapCount; ++Index)
    {
        if (Maps[Index].Bo == NULL || Maps[Index].Bo->hAllocation == 0)
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Done;
        }
        Pack[Index].AllocationIndex = M450KmtListIndex(Device->AllocationList, &Allocations, Maps[Index].Bo->hAllocation,
                                                       (Maps[Index].Flags & M450PACK_MAP_WRITE) != 0);
        Pack[Index].Flags = Maps[Index].Flags;
        Pack[Index].GpuVa = Maps[Index].GpuVa;
        Pack[Index].Offset = Maps[Index].Offset;
        Pack[Index].Size = Maps[Index].Size;
        Pack[Index].BoSize = Maps[Index].Bo->Size;
    }
    Submit = Device->CommandBuffer;
    if (Gp != NULL)
        PackStatus = m450pack_gp(Submit, Device->CommandBufferSize, Gp, Pack, MapCount);
    else if (Flip != NULL)
        PackStatus = m450pack_flip(Submit, Device->CommandBufferSize, Flip, Pack, MapCount);
    else
        PackStatus = m450pack_pp(Submit, Device->CommandBufferSize, Device->Info.PpCount, Pp, Pack, MapCount);
    if (PackStatus != M450PACK_OK)
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Done;
    }
    Status = M450KmtRender(Device, Submit->Size, Allocations);

Done:
    LeaveCriticalSection(&Device->SubmitLock);
    return Status;
}

M450KMT_STATUS
m450kmt_submit_gp(M450KMT_DEVICE *Device, const M450PACK_GP_JOB *Job, const M450KMT_MAP *Maps, uint32_t MapCount, const M450KMT_BO *Fence)
{
    if (Job == NULL)
        return STATUS_INVALID_PARAMETER;
    return M450KmtSubmit(Device, Job, NULL, NULL, Maps, MapCount, Fence);
}

M450KMT_STATUS
m450kmt_submit_pp(M450KMT_DEVICE *Device, const M450PACK_PP_JOB *Job, const M450KMT_MAP *Maps, uint32_t MapCount, const M450KMT_BO *Fence)
{
    if (Job == NULL)
        return STATUS_INVALID_PARAMETER;
    return M450KmtSubmit(Device, NULL, Job, NULL, Maps, MapCount, Fence);
}

/* Page-aligned span of the buffer that is mapped for a flip job. */
static uint64_t
M450KmtFlipSpan(const M450KMT_BO *Bo, uint32_t Pitch, uint32_t Height)
{
    uint64_t Span = ((uint64_t)Pitch * Height + 0xFFF) & ~0xFFFULL;

    return Span <= Bo->Size ? Span : 0;
}

M450KMT_STATUS
m450kmt_flip(M450KMT_DEVICE *Device, const M450KMT_BO *Bo, uint32_t Pitch, uint32_t Width, uint32_t Height)
{
    M450PACK_FLIP_JOB Job = {0, Pitch, Width, Height};
    M450KMT_MAP Map;

    if (Device == NULL || Bo == NULL || (Map.Size = M450KmtFlipSpan(Bo, Pitch, Height)) == 0)
        return STATUS_INVALID_PARAMETER;
    Map.Bo = Bo;
    Map.Flags = M450PACK_MAP_READ;
    Map.GpuVa = 0x1000;
    Map.Offset = 0;
    return M450KmtSubmit(Device, NULL, NULL, &Job, &Map, 1, NULL);
}

/* Any live buffer works as the single mapping a restore job must carry. */
M450KMT_STATUS
m450kmt_flip_restore(M450KMT_DEVICE *Device, const M450KMT_BO *AnyBo)
{
    M450PACK_FLIP_JOB Job = {1, 0, 0, 0};
    M450KMT_MAP Map;

    if (Device == NULL || AnyBo == NULL || AnyBo->Size < 0x1000)
        return STATUS_INVALID_PARAMETER;
    Map.Bo = AnyBo;
    Map.Flags = M450PACK_MAP_READ;
    Map.GpuVa = 0x1000;
    Map.Offset = 0;
    Map.Size = 0x1000;
    return M450KmtSubmit(Device, NULL, NULL, &Job, &Map, 1, NULL);
}

M450KMT_STATUS
m450kmt_bo_wait(M450KMT_DEVICE *Device, M450KMT_BO *Bo, int Block)
{
    PVOID Unused;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Bo->hAllocation == 0 || Bo->CpuVa != NULL)
        return STATUS_INVALID_PARAMETER;
    if (Block)
        EnterCriticalSection(&Device->WaitLock);
    else if (!TryEnterCriticalSection(&Device->WaitLock))
        return M450KMT_STATUS_BUSY;

    Status = M450KmtLock(Device, Bo->hAllocation, !Block, &Unused);
    if (NT_SUCCESS(Status))
        Status = M450KmtUnlock(Device, Bo->hAllocation);
    else if (!Block && Status == STATUS_GRAPHICS_ALLOCATION_BUSY)
        Status = M450KMT_STATUS_BUSY;
    LeaveCriticalSection(&Device->WaitLock);
    return Status;
}

M450KMT_STATUS
m450kmt_wait_idle(M450KMT_DEVICE *Device)
{
    PVOID Unused;
    NTSTATUS Status;

    if (Device == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Device->Sync.CpuVa != NULL)
        return STATUS_INVALID_DEVICE_STATE;
    Status = m450kmt_bo_map(Device, &Device->Sync, &Unused);
    if (!NT_SUCCESS(Status))
        return Status;
    return m450kmt_bo_unmap(Device, &Device->Sync);
}

M450KMT_STATUS
m450kmt_set_clock(M450KMT_DEVICE *Device, uint32_t Mux, uint32_t Div, uint32_t *Before, uint32_t *After)
{
    M450_CLOCK_ESCAPE Clock;
    NTSTATUS Status;

    if (Device == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&Clock, sizeof(Clock));
    Clock.Magic = M450_CLOCK_MAGIC;
    Clock.Size = sizeof(Clock);
    Clock.Mux = Mux;
    Clock.Div = Div;
    Status = M450KmtEscape(Device, &Clock, sizeof(Clock));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Before != NULL)
        *Before = Clock.Before;
    if (After != NULL)
        *After = Clock.After;
    return Clock.Status;
}

M450KMT_STATUS
m450kmt_cru_read(M450KMT_DEVICE *Device, uint32_t Offset, uint32_t *Value)
{
    return m450kmt_peek(Device, 0, Offset, Value);
}

M450KMT_STATUS
m450kmt_peek(M450KMT_DEVICE *Device, uint32_t Region, uint32_t Offset, uint32_t *Value)
{
    M450_CLOCK_ESCAPE Clock;
    NTSTATUS Status;

    if (Device == NULL || Value == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&Clock, sizeof(Clock));
    Clock.Magic = M450_CLOCK_MAGIC;
    Clock.Size = sizeof(Clock);
    Clock.Reserved[0] = Offset + 1;
    Clock.Reserved[3] = Region;
    Status = M450KmtEscape(Device, &Clock, sizeof(Clock));
    if (!NT_SUCCESS(Status))
        return Status;
    *Value = Clock.Reserved[1];
    return Clock.Status;
}

M450KMT_STATUS
m450kmt_job_stats(M450KMT_DEVICE *Device, uint64_t Stats[8])
{
    M450_CLOCK_ESCAPE Clock;
    NTSTATUS Status;

    if (Device == NULL || Stats == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&Clock, sizeof(Clock));
    Clock.Magic = M450_CLOCK_MAGIC;
    Clock.Size = sizeof(Clock);
    Clock.Reserved[2] = 1;
    Status = M450KmtEscape(Device, &Clock, sizeof(Clock));
    if (!NT_SUCCESS(Status))
        return Status;
    memcpy(Stats, Clock.Stats, sizeof(Clock.Stats));
    return Clock.Status;
}

/* Shows Bo on the second display layer (VOP WIN1) at X, Y on top of the desktop; Bo must be below 4 GiB. */
M450KMT_STATUS
m450kmt_overlay(M450KMT_DEVICE *Device, const M450KMT_BO *Bo, uint32_t Pitch, uint32_t Width, uint32_t Height, uint32_t X,
                uint32_t Y)
{
    M450PACK_FLIP_JOB Job = {0, Pitch, Width, Height, 1, X, Y};
    M450KMT_MAP Map;

    if (Device == NULL || Bo == NULL || (Map.Size = M450KmtFlipSpan(Bo, Pitch, Height)) == 0)
        return STATUS_INVALID_PARAMETER;
    Map.Bo = Bo;
    Map.Flags = M450PACK_MAP_READ;
    Map.GpuVa = 0x1000;
    Map.Offset = 0;
    return M450KmtSubmit(Device, NULL, NULL, &Job, &Map, 1, NULL);
}

M450KMT_STATUS
m450kmt_overlay_off(M450KMT_DEVICE *Device, const M450KMT_BO *AnyBo)
{
    M450PACK_FLIP_JOB Job = {1, 0, 0, 0, 1, 0, 0};
    M450KMT_MAP Map;

    if (Device == NULL || AnyBo == NULL || AnyBo->Size < 0x1000)
        return STATUS_INVALID_PARAMETER;
    Map.Bo = AnyBo;
    Map.Flags = M450PACK_MAP_READ;
    Map.GpuVa = 0x1000;
    Map.Offset = 0;
    Map.Size = 0x1000;
    return M450KmtSubmit(Device, NULL, NULL, &Job, &Map, 1, NULL);
}

/* Moves CPLL to 1188 MHz keeping all CPLL users' rates (see M450CpllScale in the miniport). */
M450KMT_STATUS
m450kmt_cpll_scale(M450KMT_DEVICE *Device, uint32_t *Con0After)
{
    M450_CLOCK_ESCAPE Clock;
    NTSTATUS Status;

    if (Device == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&Clock, sizeof(Clock));
    Clock.Magic = M450_CLOCK_MAGIC;
    Clock.Size = sizeof(Clock);
    Clock.Reserved[2] = 2;
    Status = M450KmtEscape(Device, &Clock, sizeof(Clock));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Con0After != NULL)
        *Con0After = Clock.After;
    return Clock.Status;
}
