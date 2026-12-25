/*
 * PROJECT:     LiberNT Mali-G31 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     D3DKMT wrapper that gives a Mesa panfrost winsys buffers, GPU VA windows and job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntstatus.h>
#define WIN32_NO_STATUS

#include <windef.h>
#include <winbase.h>
#ifndef DXGKDDI_INTERFACE_VERSION
#define DXGKDDI_INTERFACE_VERSION 0xF003
#endif
#include <d3dkmthk.h>
#include <d3dumddi.h>
#include "../mali_abi.h"
#include "malikmt.h"
#include <wingdi.h>
#include <libernt/drivers/directx/softgpu_2d_shared.h>

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

#define MALIKMT_SYNC_BYTES      4096UL
#define MALIKMT_MAX_BO_BYTES    ((ULONG)SOFTGPU_MAX_ALLOCATION_SLAB_SIZE)
#define MALIKMT_REQUIRED_CAPS   (MALI_CAP_HARDWARE_READY | MALI_CAP_JOB_SUBMIT | MALI_CAP_PER_SUBMIT_MMU)

struct _MALIKMT_DEVICE
{
    D3DKMT_HANDLE hAdapter;
    D3DKMT_HANDLE hDevice;
    D3DKMT_HANDLE hContext;
    BOOL Runtime;
    LUID AdapterLuid;
    BOOL HasLuid;
    HANDLE RtAdapter;
    HANDLE RtDevice;
    HANDLE RtContext;
    D3DDDI_DEVICECALLBACKS Cb;
    PVOID CommandBuffer;
    UINT CommandBufferSize;
    D3DDDI_ALLOCATIONLIST *AllocationList;
    UINT AllocationListSize;
    D3DDDI_PATCHLOCATIONLIST *PatchLocationList;
    UINT PatchLocationListSize;
    MALIKMT_BO Sync;
    MALI_ESCAPE_INFO Info;
    CRITICAL_SECTION SubmitLock;
    BOOL SubmitLockInitialized;
    CRITICAL_SECTION WaitLock;
    BOOL WaitLockInitialized;
};

static NTSTATUS
MaliKmtFromHresult(_In_ HRESULT Result)
{
    if (SUCCEEDED(Result))
        return STATUS_SUCCESS;
    if (Result == E_OUTOFMEMORY)
        return STATUS_NO_MEMORY;
    if (Result == E_INVALIDARG)
        return STATUS_INVALID_PARAMETER;
    if (Result == E_NOTIMPL)
        return STATUS_NOT_SUPPORTED;
    if (Result == DXGI_DDI_ERR_WASSTILLDRAWING)
        return STATUS_GRAPHICS_ALLOCATION_BUSY;
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS
MaliKmtEscape(_In_ MALIKMT_DEVICE *Device, _Inout_ PVOID Data, _In_ UINT Size)
{
    D3DKMT_ESCAPE Escape;
    D3DDDICB_ESCAPE RtEscape;

    if (Device->Runtime)
    {
        RtlZeroMemory(&RtEscape, sizeof(RtEscape));
        RtEscape.hDevice = Device->RtDevice;
        RtEscape.pPrivateDriverData = Data;
        RtEscape.PrivateDriverDataSize = Size;
        return MaliKmtFromHresult(Device->Cb.pfnEscapeCb(Device->RtAdapter, &RtEscape));
    }
    RtlZeroMemory(&Escape, sizeof(Escape));
    Escape.hAdapter = Device->hAdapter;
    Escape.hDevice = Device->hDevice;
    Escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    Escape.pPrivateDriverData = Data;
    Escape.PrivateDriverDataSize = Size;
    return D3DKMTEscape(&Escape);
}

/* Call-time profile of the kernel round trips, written to %TEMP%\\malikmt_prof.txt every 100 submissions when
 * MALIKMT_PROFILE is set in the environment. */
typedef struct _MALIKMT_PROF
{
    LONGLONG LockTicks, LockMax, UnlockTicks, SubmitTicks, SubmitMax;
    ULONG Locks, Unlocks, Submits, Enabled;
} MALIKMT_PROF;

static MALIKMT_PROF MaliKmtProf;

static LONGLONG
MaliKmtNow(VOID)
{
    LARGE_INTEGER T;

    QueryPerformanceCounter(&T);
    return T.QuadPart;
}

static VOID
MaliKmtProfFlush(VOID)
{
    LARGE_INTEGER F;
    WCHAR Path[MAX_PATH];
    CHAR Line[320];
    HANDLE File;
    DWORD Written;
    double Us;

    QueryPerformanceFrequency(&F);
    Us = 1000000.0 / (double)F.QuadPart;
    if (!GetTempPathW(MAX_PATH, Path) || wcslen(Path) + 20 >= MAX_PATH)
        return;
    wcscat(Path, L"malikmt_prof.txt");
    File = CreateFileW(Path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return;
    {
        /* Microseconds as plain decimals; avoids pulling a formatter (or floating-point printf) into the UMD. */
        const ULONG Values[] = {
            MaliKmtProf.Submits, (ULONG)(MaliKmtProf.SubmitTicks * Us), (ULONG)(MaliKmtProf.SubmitMax * Us),
            MaliKmtProf.Locks, (ULONG)(MaliKmtProf.LockTicks * Us), (ULONG)(MaliKmtProf.LockMax * Us),
            MaliKmtProf.Unlocks, (ULONG)(MaliKmtProf.UnlockTicks * Us),
        };
        static const CHAR Names[][24] = { "submits ", " submit_us ", " submit_max_us ", " locks ", " lock_us ",
                                          " lock_max_us ", " unlocks ", " unlock_us " };
        UINT I;
        PCHAR Out = Line;

        for (I = 0; I < ARRAYSIZE(Values); ++I)
        {
            CHAR Digits[12];
            UINT N = 0;
            ULONG V = Values[I];

            for (PCSTR Name = Names[I]; *Name; ++Name)
                *Out++ = *Name;
            do
                Digits[N++] = (CHAR)('0' + V % 10);
            while ((V /= 10) != 0);
            while (N)
                *Out++ = Digits[--N];
        }
        *Out++ = '\r';
        *Out++ = '\n';
        *Out = 0;
    }
    WriteFile(File, Line, (DWORD)strlen(Line), &Written, NULL);
    CloseHandle(File);
    RtlZeroMemory(&MaliKmtProf, sizeof(MaliKmtProf));
    MaliKmtProf.Enabled = 1;
}

static NTSTATUS
MaliKmtLockRaw(_In_ MALIKMT_DEVICE *Device, _In_ D3DKMT_HANDLE Allocation, _In_ BOOL DoNotWait, _Out_ PVOID *Data)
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
        Status = MaliKmtFromHresult(Device->Cb.pfnLockCb(Device->RtDevice, &RtLock));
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
MaliKmtLock(_In_ MALIKMT_DEVICE *Device, _In_ D3DKMT_HANDLE Allocation, _In_ BOOL DoNotWait, _Out_ PVOID *Data)
{
    LONGLONG Start = MaliKmtProf.Enabled ? MaliKmtNow() : 0;
    NTSTATUS Status = MaliKmtLockRaw(Device, Allocation, DoNotWait, Data);

    if (Start)
    {
        LONGLONG Took = MaliKmtNow() - Start;

        MaliKmtProf.LockTicks += Took;
        MaliKmtProf.LockMax = max(MaliKmtProf.LockMax, Took);
        ++MaliKmtProf.Locks;
    }
    return Status;
}

static NTSTATUS
MaliKmtUnlock(_In_ MALIKMT_DEVICE *Device, _In_ D3DKMT_HANDLE Allocation)
{
    D3DKMT_UNLOCK Unlock;
    D3DDDICB_UNLOCK RtUnlock;

    if (Device->Runtime)
    {
        RtlZeroMemory(&RtUnlock, sizeof(RtUnlock));
        RtUnlock.NumAllocations = 1;
        RtUnlock.phAllocations = &Allocation;
        return MaliKmtFromHresult(Device->Cb.pfnUnlockCb(Device->RtDevice, &RtUnlock));
    }
    RtlZeroMemory(&Unlock, sizeof(Unlock));
    Unlock.hDevice = Device->hDevice;
    Unlock.NumAllocations = 1;
    Unlock.phAllocations = &Allocation;
    return D3DKMTUnlock(&Unlock);
}

static NTSTATUS
MaliKmtFree(_In_ MALIKMT_DEVICE *Device, _In_ const MALIKMT_BO *Bo)
{
    D3DKMT_DESTROYALLOCATION Destroy;
    D3DDDICB_DEALLOCATE RtDeallocate;
    D3DKMT_HANDLE Allocation = Bo->hAllocation;

    if (Device->Runtime)
    {
        RtlZeroMemory(&RtDeallocate, sizeof(RtDeallocate));
        RtDeallocate.hResource = Bo->RuntimeResource;
        RtDeallocate.NumAllocations = 1;
        RtDeallocate.HandleList = &Allocation;
        return MaliKmtFromHresult(Device->Cb.pfnDeallocateCb(Device->RtDevice, &RtDeallocate));
    }
    RtlZeroMemory(&Destroy, sizeof(Destroy));
    Destroy.hDevice = Device->hDevice;
    if (Bo->hResource != 0)
    {
        Destroy.hResource = Bo->hResource;
    }
    else
    {
        Destroy.phAllocationList = &Allocation;
        Destroy.AllocationCount = 1;
    }
    return D3DKMTDestroyAllocation(&Destroy);
}

static NTSTATUS
MaliKmtValidateInfo(_In_ const MALI_ESCAPE_INFO *Info)
{
    if (Info->Magic != MALI_ESCAPE_MAGIC || Info->AbiVersion != MALI_ESCAPE_ABI_VERSION ||
        !NT_SUCCESS(Info->InitializationStatus) || (Info->Caps & MALIKMT_REQUIRED_CAPS) != MALIKMT_REQUIRED_CAPS ||
        Info->JsPresent == 0 || Info->ShaderPresent == 0)
    {
        return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
MaliKmtCreateContext(_Inout_ MALIKMT_DEVICE *Device)
{
    D3DKMT_CREATECONTEXT Create;
    D3DDDICB_CREATECONTEXT RtCreate;
    NTSTATUS Status;

    if (Device->Runtime)
    {
        RtlZeroMemory(&RtCreate, sizeof(RtCreate));
        RtCreate.NodeOrdinal = 0;
        RtCreate.EngineAffinity = 1;
        Status = MaliKmtFromHresult(Device->Cb.pfnCreateContextCb(Device->RtDevice, &RtCreate));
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
        RtlZeroMemory(&Create, sizeof(Create));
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
        Create.CommandBufferSize < sizeof(MALI_SUBMIT) + MALI_MAX_MAPPINGS * sizeof(MALI_SUBMIT_MAPPING) ||
        Create.AllocationListSize < MALI_MAX_MAPPINGS + 1)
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
MaliKmtStart(_Inout_ MALIKMT_DEVICE *Device)
{
    NTSTATUS Status;

    Device->Info.Magic = MALI_ESCAPE_MAGIC;
    Device->Info.Op = MALI_ESCAPE_OP_QUERY_INFO;
    Device->Info.Size = sizeof(Device->Info);
    Status = MaliKmtEscape(Device, &Device->Info, sizeof(Device->Info));
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MaliKmtValidateInfo(&Device->Info);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MaliKmtCreateContext(Device);
    if (!NT_SUCCESS(Status))
        return Status;
    return malikmt_bo_create(Device, MALIKMT_SYNC_BYTES, &Device->Sync);
}

/* Create the KMT device on an opened adapter and start it; the QUERY_INFO escape rejects adapters that are not a Mali. */
static NTSTATUS
MaliKmtTryAdapter(_Inout_ MALIKMT_DEVICE *Device, _In_ D3DKMT_HANDLE hAdapter)
{
    D3DKMT_CREATEDEVICE CreateDevice;
    NTSTATUS Status;

    Device->hAdapter = hAdapter;
    RtlZeroMemory(&CreateDevice, sizeof(CreateDevice));
    CreateDevice.hAdapter = hAdapter;
    Status = D3DKMTCreateDevice(&CreateDevice);
    if (NT_SUCCESS(Status))
    {
        Device->hDevice = CreateDevice.hDevice;
        Status = MaliKmtStart(Device);
    }
    if (!NT_SUCCESS(Status))
    {
        if (Device->hDevice != 0)
        {
            D3DKMT_DESTROYDEVICE Destroy;

            RtlZeroMemory(&Destroy, sizeof(Destroy));
            Destroy.hDevice = Device->hDevice;
            (void)D3DKMTDestroyDevice(&Destroy);
            Device->hDevice = 0;
        }
        Device->hContext = 0;
        RtlZeroMemory(&Device->Sync, sizeof(Device->Sync));
    }
    return Status;
}

static VOID
MaliKmtCloseAdapterHandle(_In_ D3DKMT_HANDLE hAdapter)
{
    D3DKMT_CLOSEADAPTER Close;

    RtlZeroMemory(&Close, sizeof(Close));
    Close.hAdapter = hAdapter;
    (void)D3DKMTCloseAdapter(&Close);
}

MALIKMT_STATUS
malikmt_open(MALIKMT_DEVICE **DeviceOut)
{
    MALIKMT_DEVICE *Device;
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME OpenAdapter;
    D3DKMT_ENUMADAPTERS2 Enum;
    D3DKMT_ADAPTERINFO Infos[16];
    NTSTATUS Status = STATUS_NO_SUCH_DEVICE;
    ULONG i;

    if (DeviceOut == NULL)
        return STATUS_INVALID_PARAMETER;
    *DeviceOut = NULL;
    Device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Device));
    if (Device == NULL)
        return STATUS_NO_MEMORY;
    InitializeCriticalSection(&Device->SubmitLock);
    Device->SubmitLockInitialized = TRUE;
    InitializeCriticalSection(&Device->WaitLock);
    Device->WaitLockInitialized = TRUE;

    /*
     * The Mali adapter is render-only, so it has no GDI display name. Walk every adapter first and keep the one that
     * answers the Mali escape; only if none does, fall back to the display adapter (older single-adapter setups).
     */
    RtlZeroMemory(&Enum, sizeof(Enum));
    RtlZeroMemory(Infos, sizeof(Infos));
    Enum.NumAdapters = ARRAYSIZE(Infos);
    Enum.pAdapters = Infos;
    if (NT_SUCCESS(D3DKMTEnumAdapters2(&Enum)))
    {
        BOOL Found = FALSE;

        for (i = 0; i < Enum.NumAdapters && i < ARRAYSIZE(Infos); i++)
        {
            if (!Found)
            {
                Status = MaliKmtTryAdapter(Device, Infos[i].hAdapter);
                if (NT_SUCCESS(Status))
                {
                    Found = TRUE;
                    Device->AdapterLuid = Infos[i].AdapterLuid;
                    Device->HasLuid = TRUE;
                    continue; /* the handle now belongs to Device */
                }
            }
            MaliKmtCloseAdapterHandle(Infos[i].hAdapter);
        }
        Device->hAdapter = Found ? Device->hAdapter : 0;
        if (Found)
        {
            *DeviceOut = Device;
            return STATUS_SUCCESS;
        }
    }

    RtlZeroMemory(&OpenAdapter, sizeof(OpenAdapter));
    wcscpy(OpenAdapter.DeviceName, L"\\\\.\\DISPLAY1");
    Status = D3DKMTOpenAdapterFromGdiDisplayName(&OpenAdapter);
    if (!NT_SUCCESS(Status))
        goto Failure;
    Status = MaliKmtTryAdapter(Device, OpenAdapter.hAdapter);
    if (!NT_SUCCESS(Status))
        goto Failure;
    Device->AdapterLuid = OpenAdapter.AdapterLuid;
    Device->HasLuid = TRUE;

    *DeviceOut = Device;
    return STATUS_SUCCESS;

Failure:
    malikmt_close(Device);
    return Status;
}

MALIKMT_STATUS
malikmt_open_umd(void *RuntimeAdapter, void *RuntimeDevice, const void *Callbacks, MALIKMT_DEVICE **DeviceOut)
{
    MALIKMT_DEVICE *Device;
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
    Status = MaliKmtStart(Device);
    if (!NT_SUCCESS(Status))
    {
        malikmt_close(Device);
        return Status;
    }
    *DeviceOut = Device;
    return STATUS_SUCCESS;
}

void
malikmt_close(MALIKMT_DEVICE *Device)
{
    if (Device == NULL)
        return;
    if (Device->Sync.hAllocation != 0)
        (void)malikmt_bo_destroy(Device, &Device->Sync);
    if (Device->Runtime)
    {
        if (Device->RtContext != NULL)
        {
            D3DDDICB_DESTROYCONTEXT RtDestroy;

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

C_ASSERT(MALIKMT_MAP_READ == MALI_MAP_READ && MALIKMT_MAP_WRITE == MALI_MAP_WRITE &&
         MALIKMT_MAP_EXECUTE == MALI_MAP_EXECUTE && MALIKMT_MAX_MAPPINGS == MALI_MAX_MAPPINGS);

void
malikmt_info(const MALIKMT_DEVICE *Device, MALIKMT_INFO *InfoOut)
{
    const MALI_ESCAPE_INFO *Info = &Device->Info;

    InfoOut->GpuId = Info->GpuId;
    InfoOut->L2Features = Info->L2Features;
    InfoOut->CoreFeatures = Info->CoreFeatures;
    InfoOut->TilerFeatures = Info->TilerFeatures;
    InfoOut->MemFeatures = Info->MemFeatures;
    InfoOut->MmuFeatures = Info->MmuFeatures;
    InfoOut->AsPresent = Info->AsPresent;
    InfoOut->JsPresent = Info->JsPresent;
    InfoOut->ThreadMaxThreads = Info->ThreadMaxThreads;
    InfoOut->ThreadFeatures = Info->ThreadFeatures;
    InfoOut->ThreadMaxWorkgroup = Info->ThreadMaxWorkgroup;
    InfoOut->ThreadMaxBarrier = Info->ThreadMaxBarrier;
    RtlCopyMemory(InfoOut->TextureFeatures, Info->TextureFeatures, sizeof(InfoOut->TextureFeatures));
    InfoOut->AfbcFeatures = Info->AfbcFeatures;
    InfoOut->ShaderPresent = Info->ShaderPresent;
    InfoOut->TilerPresent = Info->TilerPresent;
    InfoOut->L2Present = Info->L2Present;
}

static void
MaliKmtFillPrivate(
    _Out_ SOFTGPU_ALLOCATION_PRIVATE_DATA *Private,
    _In_ uint32_t Size,
    _In_opt_ const MALIKMT_SURFACE *Surface)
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
        /*
         * The miniport sizes the allocation as Pitch * StorageHeight.  Mesa lays a tiled surface out in more bytes than
         * Pitch * Height (rows are padded to whole tiles) and clears the whole of it, so the storage has to cover Size.
         */
        Private->StorageHeight = Surface->Height;
        if (Size > (uint64_t)Surface->Pitch * Surface->Height)
            Private->StorageHeight = (uint32_t)(((uint64_t)Size + Surface->Pitch - 1) / Surface->Pitch);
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

#define MALIKMT_RESOURCE_MAGIC   0x524B4C4DUL /* 'MLKR' */
#define MALIKMT_RESOURCE_VERSION 1UL

typedef struct _MALIKMT_RESOURCE_PRIVATE
{
    ULONG Magic;
    ULONG Version;
    ULONG BoSize;
    ULONG DataSize;
    UCHAR Data[MALIKMT_RESOURCE_DATA_MAX];
} MALIKMT_RESOURCE_PRIVATE;

MALIKMT_STATUS
malikmt_resource_parse(
    const void *Private,
    uint32_t PrivateSize,
    uint32_t *BoSize,
    const void **ResourceData,
    uint32_t *ResourceDataSize)
{
    const MALIKMT_RESOURCE_PRIVATE *Blob = Private;

    if (Blob == NULL || BoSize == NULL || ResourceData == NULL || ResourceDataSize == NULL ||
        PrivateSize < FIELD_OFFSET(MALIKMT_RESOURCE_PRIVATE, Data) || Blob->Magic != MALIKMT_RESOURCE_MAGIC ||
        Blob->Version != MALIKMT_RESOURCE_VERSION || Blob->DataSize == 0 || Blob->DataSize > MALIKMT_RESOURCE_DATA_MAX ||
        PrivateSize < FIELD_OFFSET(MALIKMT_RESOURCE_PRIVATE, Data) + Blob->DataSize || Blob->BoSize == 0 ||
        Blob->BoSize > MALIKMT_MAX_BO_BYTES)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *BoSize = Blob->BoSize;
    *ResourceData = Blob->Data;
    *ResourceDataSize = Blob->DataSize;
    return STATUS_SUCCESS;
}

static NTSTATUS
MaliKmtRuntimeAllocate(
    _In_ MALIKMT_DEVICE *Device,
    _In_opt_ HANDLE RuntimeResource,
    _In_opt_ const MALIKMT_SURFACE *Surface,
    _In_ uint32_t Size,
    _In_ BOOL Uncached,
    _In_opt_ const void *ResourceData,
    _In_ uint32_t ResourceDataSize,
    _Out_ MALIKMT_BO *Bo)
{
    MALIKMT_RESOURCE_PRIVATE ResourcePrivate;
    D3DDDICB_ALLOCATE Allocate;
    D3DDDI_ALLOCATIONINFO Info;
    SOFTGPU_ALLOCATION_PRIVATE_DATA Private;
    NTSTATUS Status;

    if (Size == 0 || Size > MALIKMT_MAX_BO_BYTES)
        return STATUS_INVALID_PARAMETER;
    if (ResourceDataSize > MALIKMT_RESOURCE_DATA_MAX || (ResourceDataSize != 0 && ResourceData == NULL))
        return STATUS_INVALID_PARAMETER;
    if (Surface != NULL &&
        (Surface->Width == 0 || Surface->Height == 0 || Surface->Pitch == 0 || Surface->BitsPerPixel == 0 ||
         (ULONGLONG)Surface->Pitch * Surface->Height > Size))
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(Bo, sizeof(*Bo));
    MaliKmtFillPrivate(&Private, Size, Surface);
    if (Uncached)
        Private.Format = SOFTGPU_D3DDDIFMT_UNCACHED_BUFFER;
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
        ResourcePrivate.Magic = MALIKMT_RESOURCE_MAGIC;
        ResourcePrivate.Version = MALIKMT_RESOURCE_VERSION;
        ResourcePrivate.BoSize = Size;
        ResourcePrivate.DataSize = ResourceDataSize;
        RtlCopyMemory(ResourcePrivate.Data, ResourceData, ResourceDataSize);
        Allocate.pPrivateDriverData = &ResourcePrivate;
        Allocate.PrivateDriverDataSize = sizeof(ResourcePrivate);
    }
    Allocate.hResource = RuntimeResource;
    Allocate.NumAllocations = 1;
    Allocate.pAllocationInfo = &Info;
    Status = MaliKmtFromHresult(Device->Cb.pfnAllocateCb(Device->RtDevice, &Allocate));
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

static NTSTATUS
MaliKmtBoCreate(
    _In_ MALIKMT_DEVICE *Device,
    _In_ uint32_t Size,
    _In_ BOOL Shared,
    _In_ BOOL Uncached,
    _Out_ MALIKMT_BO *Bo,
    _Out_opt_ uint32_t *Share)
{
    D3DKMT_CREATEALLOCATION Create;
    D3DDDI_ALLOCATIONINFO Info;
    SOFTGPU_ALLOCATION_PRIVATE_DATA Private;
    MALI_SHARE_RUNTIME Runtime;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Size == 0 || Size > MALIKMT_MAX_BO_BYTES || (Shared && Share == NULL))
        return STATUS_INVALID_PARAMETER;
    if (Shared && Device->Runtime)
        return STATUS_NOT_SUPPORTED;
    RtlZeroMemory(Bo, sizeof(*Bo));

    MaliKmtFillPrivate(&Private, Size, NULL);
    if (Uncached)
        Private.Format = SOFTGPU_D3DDDIFMT_UNCACHED_BUFFER;

    RtlZeroMemory(&Create, sizeof(Create));
    RtlZeroMemory(&Info, sizeof(Info));
    Info.pPrivateDriverData = &Private;
    Info.PrivateDriverDataSize = sizeof(Private);
    Create.hDevice = Device->hDevice;
    Create.NumAllocations = 1;
    Create.pAllocationInfo = &Info;
    if (Device->Runtime)
        return MaliKmtRuntimeAllocate(Device, NULL, NULL, Size, Uncached, NULL, 0, Bo);
    if (Shared)
    {
        Runtime.Magic = MALI_SHARE_MAGIC;
        Runtime.Size = Size;
        Create.Flags.CreateResource = 1;
        Create.Flags.CreateShared = 1;
        Create.pPrivateRuntimeData = &Runtime;
        Create.PrivateRuntimeDataSize = sizeof(Runtime);
    }
    Status = D3DKMTCreateAllocation(&Create);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Info.hAllocation == 0 || (Shared && (Create.hResource == 0 || Create.hGlobalShare == 0)))
    {
        if (Shared && Create.hResource != 0)
        {
            D3DKMT_DESTROYALLOCATION Destroy;

            RtlZeroMemory(&Destroy, sizeof(Destroy));
            Destroy.hDevice = Device->hDevice;
            Destroy.hResource = Create.hResource;
            (void)D3DKMTDestroyAllocation(&Destroy);
        }
        return STATUS_INVALID_DEVICE_STATE;
    }
    Bo->hAllocation = Info.hAllocation;
    Bo->Size = Size;
    if (Shared)
    {
        Bo->hResource = Create.hResource;
        *Share = Create.hGlobalShare;
    }
    return STATUS_SUCCESS;
}

MALIKMT_STATUS
malikmt_bo_create(MALIKMT_DEVICE *Device, uint32_t Size, MALIKMT_BO *Bo)
{
    return MaliKmtBoCreate(Device, Size, FALSE, FALSE, Bo, NULL);
}

MALIKMT_STATUS
malikmt_bo_create_uncached(MALIKMT_DEVICE *Device, uint32_t Size, MALIKMT_BO *Bo)
{
    return MaliKmtBoCreate(Device, Size, FALSE, TRUE, Bo, NULL);
}

MALIKMT_STATUS
malikmt_bo_create_shared(MALIKMT_DEVICE *Device, uint32_t Size, MALIKMT_BO *Bo, uint32_t *Share)
{
    return MaliKmtBoCreate(Device, Size, TRUE, FALSE, Bo, Share);
}

/* Runtime-private descriptor DWM reads from a shared allocation (DWM_DX_SHARED_SURFACE_INFO). */
typedef struct _MALIKMT_DWM_SURFACE_INFO
{
    ULONG Magic;
    ULONG Version;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    ULONG Format;
} MALIKMT_DWM_SURFACE_INFO;

#define MALIKMT_DWM_INFO_MAGIC       0x53585744UL /* 'DWXS' */
#define MALIKMT_DWM_INFO_VERSION_GPU 2UL
#define MALIKMT_DWM_FORMAT_B8G8R8A8  87UL

MALIKMT_STATUS
malikmt_bo_create_dwm_shared(
    MALIKMT_DEVICE *Device,
    uint32_t Size,
    uint32_t Width,
    uint32_t Height,
    const void *ResourceData,
    uint32_t ResourceDataSize,
    MALIKMT_BO *Bo,
    uint32_t *Share)
{
    D3DKMT_CREATEALLOCATION Create;
    D3DDDI_ALLOCATIONINFO Info;
    SOFTGPU_ALLOCATION_PRIVATE_DATA Private;
    MALIKMT_RESOURCE_PRIVATE ResourcePrivate;
    MALIKMT_DWM_SURFACE_INFO Dwm;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Share == NULL || Size == 0 || Size > MALIKMT_MAX_BO_BYTES || Width == 0 ||
        Height == 0 || ResourceData == NULL || ResourceDataSize == 0 || ResourceDataSize > MALIKMT_RESOURCE_DATA_MAX)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Device->Runtime)
        return STATUS_NOT_SUPPORTED;
    RtlZeroMemory(Bo, sizeof(*Bo));
    *Share = 0;

    MaliKmtFillPrivate(&Private, Size, NULL);
    RtlZeroMemory(&ResourcePrivate, sizeof(ResourcePrivate));
    ResourcePrivate.Magic = MALIKMT_RESOURCE_MAGIC;
    ResourcePrivate.Version = MALIKMT_RESOURCE_VERSION;
    ResourcePrivate.BoSize = Size;
    ResourcePrivate.DataSize = ResourceDataSize;
    RtlCopyMemory(ResourcePrivate.Data, ResourceData, ResourceDataSize);
    /* A GPU texture carries the descriptor without a pitch: its layout belongs to the driver. */
    RtlZeroMemory(&Dwm, sizeof(Dwm));
    Dwm.Magic = MALIKMT_DWM_INFO_MAGIC;
    Dwm.Version = MALIKMT_DWM_INFO_VERSION_GPU;
    Dwm.Width = Width;
    Dwm.Height = Height;
    Dwm.Format = MALIKMT_DWM_FORMAT_B8G8R8A8;

    RtlZeroMemory(&Create, sizeof(Create));
    RtlZeroMemory(&Info, sizeof(Info));
    Info.pPrivateDriverData = &Private;
    Info.PrivateDriverDataSize = sizeof(Private);
    Create.hDevice = Device->hDevice;
    Create.NumAllocations = 1;
    Create.pAllocationInfo = &Info;
    Create.Flags.CreateResource = 1;
    Create.Flags.CreateShared = 1;
    Create.pPrivateRuntimeData = &Dwm;
    Create.PrivateRuntimeDataSize = sizeof(Dwm);
    Create.pPrivateDriverData = &ResourcePrivate;
    Create.PrivateDriverDataSize = sizeof(ResourcePrivate);
    Status = D3DKMTCreateAllocation(&Create);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Info.hAllocation == 0 || Create.hResource == 0 || Create.hGlobalShare == 0)
    {
        if (Create.hResource != 0)
        {
            D3DKMT_DESTROYALLOCATION Destroy;

            RtlZeroMemory(&Destroy, sizeof(Destroy));
            Destroy.hDevice = Device->hDevice;
            Destroy.hResource = Create.hResource;
            (void)D3DKMTDestroyAllocation(&Destroy);
        }
        return STATUS_INVALID_DEVICE_STATE;
    }
    Bo->hAllocation = Info.hAllocation;
    Bo->hResource = Create.hResource;
    Bo->Size = Size;
    *Share = Create.hGlobalShare;
    return STATUS_SUCCESS;
}

BOOL
malikmt_adapter_luid(const MALIKMT_DEVICE *Device, uint32_t *LowPart, int32_t *HighPart)
{
    if (Device == NULL || !Device->HasLuid || LowPart == NULL || HighPart == NULL)
        return FALSE;
    *LowPart = Device->AdapterLuid.LowPart;
    *HighPart = Device->AdapterLuid.HighPart;
    return TRUE;
}

MALIKMT_STATUS
malikmt_bo_open_shared(MALIKMT_DEVICE *Device, uint32_t Share, MALIKMT_BO *Bo)
{
    D3DKMT_QUERYRESOURCEINFO Query;
    D3DKMT_OPENRESOURCE Open;
    D3DDDI_OPENALLOCATIONINFO OpenInfo;
    MALI_SHARE_RUNTIME Runtime;
    SOFTGPU_ALLOCATION_PRIVATE_DATA Private;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Share == 0)
        return STATUS_INVALID_PARAMETER;
    if (Device->Runtime)
        return STATUS_NOT_SUPPORTED;
    RtlZeroMemory(Bo, sizeof(*Bo));

    RtlZeroMemory(&Query, sizeof(Query));
    Query.hDevice = Device->hDevice;
    Query.hGlobalShare = Share;
    Status = D3DKMTQueryResourceInfo(&Query);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Query.NumAllocations != 1 || Query.PrivateRuntimeDataSize != sizeof(Runtime) ||
        Query.TotalPrivateDriverDataSize > sizeof(Private) || Query.ResourcePrivateDriverDataSize != 0)
    {
        return STATUS_NOT_SUPPORTED;
    }

    RtlZeroMemory(&Runtime, sizeof(Runtime));
    RtlZeroMemory(&Private, sizeof(Private));
    RtlZeroMemory(&OpenInfo, sizeof(OpenInfo));
    RtlZeroMemory(&Open, sizeof(Open));
    Open.hDevice = Device->hDevice;
    Open.hGlobalShare = Share;
    Open.NumAllocations = 1;
    Open.pOpenAllocationInfo = &OpenInfo;
    Open.pPrivateRuntimeData = &Runtime;
    Open.PrivateRuntimeDataSize = sizeof(Runtime);
    Open.pTotalPrivateDriverDataBuffer = &Private;
    Open.TotalPrivateDriverDataBufferSize = Query.TotalPrivateDriverDataSize;
    Status = D3DKMTOpenResource(&Open);
    if (!NT_SUCCESS(Status))
        return Status;
    Bo->hAllocation = OpenInfo.hAllocation;
    Bo->hResource = Open.hResource;
    Bo->Size = Runtime.Size;
    if (Open.hResource == 0 || OpenInfo.hAllocation == 0 || Runtime.Magic != MALI_SHARE_MAGIC || Runtime.Size == 0 ||
        Runtime.Size > MALIKMT_MAX_BO_BYTES)
    {
        D3DKMT_DESTROYALLOCATION Destroy;

        if (Open.hResource != 0)
        {
            RtlZeroMemory(&Destroy, sizeof(Destroy));
            Destroy.hDevice = Device->hDevice;
            Destroy.hResource = Open.hResource;
            (void)D3DKMTDestroyAllocation(&Destroy);
        }
        RtlZeroMemory(Bo, sizeof(*Bo));
        return STATUS_INVALID_DEVICE_STATE;
    }
    return STATUS_SUCCESS;
}

MALIKMT_STATUS
malikmt_bo_map(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo, void **CpuVaOut)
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
    Status = MaliKmtLock(Device, Bo->hAllocation, FALSE, &Data);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Data == NULL)
    {
        (void)MaliKmtUnlock(Device, Bo->hAllocation);
        return STATUS_INVALID_DEVICE_STATE;
    }
    Bo->CpuVa = Data;
    *CpuVaOut = Data;
    return STATUS_SUCCESS;
}

MALIKMT_STATUS
malikmt_bo_unmap(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo)
{
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Bo->hAllocation == 0)
        return STATUS_INVALID_PARAMETER;
    MemoryBarrier();
    Status = MaliKmtUnlock(Device, Bo->hAllocation);
    if (NT_SUCCESS(Status))
        Bo->CpuVa = NULL;
    return Status;
}

MALIKMT_STATUS
malikmt_bo_destroy(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo)
{
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Bo->hAllocation == 0)
        return STATUS_INVALID_PARAMETER;
    if (Bo->CpuVa != NULL)
        (void)malikmt_bo_unmap(Device, Bo);
    Status = MaliKmtFree(Device, Bo);
    RtlZeroMemory(Bo, sizeof(*Bo));
    return Status;
}

MALIKMT_STATUS
malikmt_bo_create_runtime(
    MALIKMT_DEVICE *Device,
    void *RuntimeResource,
    const MALIKMT_SURFACE *Surface,
    uint32_t Size,
    const void *ResourceData,
    uint32_t ResourceDataSize,
    MALIKMT_BO *Bo)
{
    if (Device == NULL || Bo == NULL || !Device->Runtime || RuntimeResource == NULL)
        return STATUS_INVALID_PARAMETER;
    return MaliKmtRuntimeAllocate(Device, RuntimeResource, Surface, Size, FALSE, ResourceData, ResourceDataSize, Bo);
}

void *
malikmt_context(const MALIKMT_DEVICE *Device)
{
    return Device->RtContext;
}

void
malikmt_bo_set_runtime_resource(MALIKMT_BO *Bo, void *RuntimeResource)
{
    Bo->RuntimeResource = RuntimeResource;
}

MALIKMT_STATUS
malikmt_bo_adopt_runtime(
    MALIKMT_DEVICE *Device,
    void *RuntimeResource,
    uint32_t hAllocation,
    uint32_t Size,
    MALIKMT_BO *Bo)
{
    if (Device == NULL || Bo == NULL || !Device->Runtime || RuntimeResource == NULL || hAllocation == 0 || Size == 0 ||
        Size > MALIKMT_MAX_BO_BYTES)
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(Bo, sizeof(*Bo));
    Bo->hAllocation = hAllocation;
    Bo->RuntimeResource = RuntimeResource;
    Bo->Size = Size;
    return STATUS_SUCCESS;
}

#ifndef MAXULONG
#define MAXULONG 0xffffffffUL
#endif

/* Returns the list index of the allocation, or ~0 when it is new and the runtime's list has no room for it. */
static ULONG
MaliKmtListIndex(
    _Inout_ D3DDDI_ALLOCATIONLIST *List,
    _In_ ULONG Capacity,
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
    if (*Count >= Capacity)
        return MAXULONG;
    List[*Count].hAllocation = Allocation;
    List[*Count].Value = 0;
    List[*Count].WriteOperation = Write ? 1 : 0;
    return (*Count)++;
}

MALIKMT_STATUS
malikmt_submit(
    MALIKMT_DEVICE *Device,
    uint32_t JobSlot,
    uint64_t JobChain,
    const MALIKMT_MAP *Maps,
    uint32_t MapCount,
    const MALIKMT_BO *Fence)
{
    D3DKMT_RENDER Render;
    D3DDDICB_RENDER RtRender;
    MALI_SUBMIT *Submit;
    ULONG Allocations = 0;
    ULONG Length;
    ULONG Index;
    LONGLONG SubmitStart = 0;
    NTSTATUS Status;

    if (Device == NULL || Maps == NULL || MapCount == 0 || MapCount > MALI_MAX_MAPPINGS || JobSlot >= MALI_JOB_SLOT_COUNT ||
        JobChain == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    Length = FIELD_OFFSET(MALI_SUBMIT, Mappings) + MapCount * sizeof(MALI_SUBMIT_MAPPING);
    if (Length > Device->CommandBufferSize)
        return STATUS_INVALID_BUFFER_SIZE;

    EnterCriticalSection(&Device->SubmitLock);
    if (!MaliKmtProf.Enabled && MaliKmtProf.Submits == 0 && GetEnvironmentVariableW(L"MALIKMT_PROFILE", NULL, 0) != 0)
        MaliKmtProf.Enabled = 1;
    SubmitStart = MaliKmtProf.Enabled ? MaliKmtNow() : 0;
    Submit = Device->CommandBuffer;
    RtlZeroMemory(Submit, Length);
    Submit->Magic = MALI_SUBMIT_MAGIC;
    Submit->Version = MALI_SUBMIT_VERSION;
    Submit->Size = Length;
    Submit->JobSlot = JobSlot;
    Submit->MappingCount = MapCount;
    Submit->JobChain = JobChain;

    /* The sync buffer is always entry 0 so every job fences against it. */
    /* The context only guarantees MALI_MAX_MAPPINGS + 1 entries, so a job with many distinct BOs can run out. */
    if (MaliKmtListIndex(Device->AllocationList, Device->AllocationListSize, &Allocations, Device->Sync.hAllocation, TRUE) == MAXULONG ||
        (Fence != NULL && Fence->hAllocation != 0 &&
         MaliKmtListIndex(Device->AllocationList, Device->AllocationListSize, &Allocations, Fence->hAllocation, TRUE) == MAXULONG))
    {
        Status = STATUS_INVALID_BUFFER_SIZE;
        goto Done;
    }
    for (Index = 0; Index < MapCount; ++Index)
    {
        if (Maps[Index].Bo == NULL || Maps[Index].Bo->hAllocation == 0 || Maps[Index].Size == 0)
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Done;
        }
        Submit->Mappings[Index].AllocationIndex =
            MaliKmtListIndex(Device->AllocationList, Device->AllocationListSize, &Allocations, Maps[Index].Bo->hAllocation,
                             (Maps[Index].Flags & MALIKMT_MAP_WRITE) != 0);
        if (Submit->Mappings[Index].AllocationIndex == MAXULONG)
        {
            Status = STATUS_INVALID_BUFFER_SIZE;
            goto Done;
        }
        Submit->Mappings[Index].Flags = Maps[Index].Flags;
        Submit->Mappings[Index].GpuVa = Maps[Index].GpuVa;
        Submit->Mappings[Index].Offset = Maps[Index].Offset;
        Submit->Mappings[Index].Size = Maps[Index].Size;
    }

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
        Status = MaliKmtFromHresult(Device->Cb.pfnRenderCb(Device->RtDevice, &RtRender));
        if (NT_SUCCESS(Status))
        {
            Device->CommandBuffer = RtRender.pNewCommandBuffer;
            Device->CommandBufferSize = RtRender.NewCommandBufferSize;
            Device->AllocationList = RtRender.pNewAllocationList;
            Device->AllocationListSize = RtRender.NewAllocationListSize;
            Device->PatchLocationList = RtRender.pNewPatchLocationList;
            Device->PatchLocationListSize = RtRender.NewPatchLocationListSize;
        }
        goto Done;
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

Done:
    if (SubmitStart)
    {
        LONGLONG Took = MaliKmtNow() - SubmitStart;

        MaliKmtProf.SubmitTicks += Took;
        MaliKmtProf.SubmitMax = max(MaliKmtProf.SubmitMax, Took);
        if (++MaliKmtProf.Submits >= 100)
            MaliKmtProfFlush();
    }
    LeaveCriticalSection(&Device->SubmitLock);
    return Status;
}

MALIKMT_STATUS
malikmt_bo_wait(MALIKMT_DEVICE *Device, MALIKMT_BO *Bo, int Block)
{
    PVOID Unused;
    NTSTATUS Status;

    if (Device == NULL || Bo == NULL || Bo->hAllocation == 0 || Bo->CpuVa != NULL)
        return STATUS_INVALID_PARAMETER;
    if (Block)
        EnterCriticalSection(&Device->WaitLock);
    else if (!TryEnterCriticalSection(&Device->WaitLock))
        return MALIKMT_STATUS_BUSY;

    Status = MaliKmtLock(Device, Bo->hAllocation, !Block, &Unused);
    if (NT_SUCCESS(Status))
        Status = MaliKmtUnlock(Device, Bo->hAllocation);
    else if (!Block && Status == STATUS_GRAPHICS_ALLOCATION_BUSY)
    {
        Status = MALIKMT_STATUS_BUSY;
    }
    LeaveCriticalSection(&Device->WaitLock);
    return Status;
}

MALIKMT_STATUS
malikmt_wait_idle(MALIKMT_DEVICE *Device)
{
    PVOID Unused;
    NTSTATUS Status;

    if (Device == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Device->Sync.CpuVa != NULL)
        return STATUS_INVALID_DEVICE_STATE;
    Status = malikmt_bo_map(Device, &Device->Sync, &Unused);
    if (!NT_SUCCESS(Status))
        return Status;
    return malikmt_bo_unmap(Device, &Device->Sync);
}

static MALIKMT_STATUS
MaliKmtPerf(_In_ MALIKMT_DEVICE *Device, _In_ ULONG Cmd, _In_ ULONG SetSel, _In_opt_ const uint32_t *Masks, _Out_opt_ PVOID Out, _In_ ULONG Capacity, _Out_opt_ uint32_t *Written)
{
    PMALI_ESCAPE_PERF Perf;
    ULONG Size = FIELD_OFFSET(MALI_ESCAPE_PERF, Data) + Capacity;
    NTSTATUS Status;

    Perf = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (Perf == NULL)
        return STATUS_NO_MEMORY;
    Perf->Magic = MALI_ESCAPE_MAGIC;
    Perf->Op = MALI_ESCAPE_OP_PERF;
    Perf->Size = Size;
    Perf->AbiVersion = MALI_ESCAPE_ABI_VERSION;
    Perf->Cmd = Cmd;
    Perf->SetSel = SetSel;
    if (Masks != NULL)
    {
        Perf->Flags = MALI_PERF_FLAG_MASKS;
        RtlCopyMemory(Perf->Masks, Masks, sizeof(Perf->Masks));
    }
    Perf->Status = STATUS_NOT_SUPPORTED;
    Status = MaliKmtEscape(Device, Perf, Size);
    if (NT_SUCCESS(Status))
        Status = Perf->Status;
    if (NT_SUCCESS(Status) && Written != NULL && Perf->DataBytes <= Capacity)
    {
        RtlCopyMemory(Out, Perf->Data, Perf->DataBytes);
        *Written = Perf->DataBytes;
    }
    HeapFree(GetProcessHeap(), 0, Perf);
    return Status;
}

MALIKMT_STATUS
malikmt_perf_start(MALIKMT_DEVICE *Device, uint32_t SetSel)
{
    if (Device == NULL)
        return STATUS_INVALID_PARAMETER;
    return MaliKmtPerf(Device, MALI_PERF_CMD_START, SetSel, NULL, NULL, 0, NULL);
}

MALIKMT_STATUS
malikmt_perf_start_masked(MALIKMT_DEVICE *Device, uint32_t SetSel, const uint32_t Masks[4])
{
    if (Device == NULL || Masks == NULL)
        return STATUS_INVALID_PARAMETER;
    return MaliKmtPerf(Device, MALI_PERF_CMD_START, SetSel, Masks, NULL, 0, NULL);
}

MALIKMT_STATUS
malikmt_perf_dump(MALIKMT_DEVICE *Device, void *Out, uint32_t Capacity, uint32_t *Written)
{
    if (Device == NULL || Out == NULL || Written == NULL)
        return STATUS_INVALID_PARAMETER;
    *Written = 0;
    return MaliKmtPerf(Device, MALI_PERF_CMD_DUMP, 0, NULL, Out, Capacity, Written);
}

MALIKMT_STATUS
malikmt_perf_stop(MALIKMT_DEVICE *Device)
{
    if (Device == NULL)
        return STATUS_INVALID_PARAMETER;
    return MaliKmtPerf(Device, MALI_PERF_CMD_STOP, 0, NULL, NULL, 0, NULL);
}
