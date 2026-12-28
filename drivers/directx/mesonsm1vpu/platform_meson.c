/*
 * PROJECT:     LiberNT Amlogic SM1 VPU display miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Native VPU OSD1 scanout provider
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "softgpu.h"
#include "softgpu_2d_core.h"
#include <libernt/drivers/fdtdrv.h>
#include "hdmi_meson.h"

#define MSM1_TAG '1sVM'
#define MSM1_REG(Reg) ((ULONG)(Reg) << 2)
#define MSM1_CANVAS_DATA_LOW 0x00
#define MSM1_CANVAS_DATA_HIGH 0x04
#define MSM1_CANVAS_ADDRESS 0x08
#define MSM1_CANVAS_READ_LOW 0x0c
#define MSM1_CANVAS_READ_HIGH 0x10
#define MSM1_CANVAS_READ_ENABLE (1UL << 8)
#define MSM1_CANVAS_WRITE_ENABLE (1UL << 9)
#define MSM1_OSD1_CTRL_STAT 0x1a10
#define MSM1_OSD1_CTRL_STAT2 0x1a2d
#define MSM1_OSD1_BLOCK0_W0 0x1a1b
#define MSM1_OSD1_BLOCK0_W1 0x1a1c
#define MSM1_OSD1_BLOCK0_W2 0x1a1d
#define MSM1_OSD1_BLOCK0_W3 0x1a1e
#define MSM1_OSD1_BLOCK0_W4 0x1a13
#define MSM1_OSD_BLEND_CTRL 0x39b0
#define MSM1_OSD_BLEND_DIN0_SCOPE_H 0x39b1
#define MSM1_OSD_BLEND_DIN0_SCOPE_V 0x39b2
#define MSM1_OSD_BLEND0_SIZE 0x39bb
#define MSM1_OSD_BLEND1_SIZE 0x39bc
#define MSM1_OSD1_BLEND_SRC_CTRL 0x1dfd
#define MSM1_VPP_OUT_H_V_SIZE 0x1da5
#define MSM1_ENCP_INFO_READ 0x271d
#define MSM1_VSYNC_PROBE_US 40000UL
#define MSM1_HPD_POLL_MS 1000
#define MSM1_OSD_ENABLE (1UL << 21)
#define MSM1_OSD_BLOCK0_ENABLE 1UL
#define MSM1_OSD_ENDIAN_LITTLE (1UL << 15)
#define MSM1_OSD_BLOCK_32 (5UL << 8)
#define MSM1_OSD_ARGB8888 (1UL << 2)
#define MSM1_OSD_ALPHA_REPLACE (1UL << 14)
#define MSM1_OSD_ALPHA_REPLACE_VALUE (0xffUL << 6)
#define MSM1_OSD_BLEND_PATH_ENABLE (1UL << 20)
#define MSM1_OSD_POSTBLEND_SOURCE (3UL << 8)
#define MSM1_WIDTH_MIN 640UL
#define MSM1_HEIGHT_MIN 480UL
#define MSM1_DMA_LIMIT 0xffffffffULL
#define MSM1_PITCH_ALIGN 64UL

typedef struct _MSM1_CONTEXT
{
    FDT_DRIVER_TREE Tree;
    PUCHAR Vpu;
    ULONG VpuSize;
    PUCHAR Canvas;
    ULONG CanvasSize;
    ULONG CanvasId;
    ULONG SavedCanvasLow;
    ULONG SavedCanvasHigh;
    ULONG SavedRegisters[13];
    KSPIN_LOCK Lock;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    PHYSICAL_ADDRESS Primary;
    PVOID Buffer;
    SIZE_T BufferSize;
    BOOLEAN PrimaryVisible;
    BOOLEAN DisplayPowerOn;
    ULONG HdmiPhyControl;
    BOOLEAN SavedStateValid;
    BOOLEAN OwnsOutput;
    /* the encoder's line counter, once it has been seen to run at the frame rate */
    volatile LONG VBlankOk;
    /* hot-plug watcher */
    PSOFTGPU_DEVICE Device;
    HANDLE HpdThread;
    PKTHREAD HpdThreadObject;
    KEVENT HpdStop;
    KEVENT HpdExited;
    HANDLE DxgkDeviceHandle;
    DXGKCB_INDICATE_CHILD_STATUS IndicateChildStatus;
} MSM1_CONTEXT, *PMSM1_CONTEXT;

static const ULONG Msm1SavedOffsets[RTL_NUMBER_OF(((PMSM1_CONTEXT)0)->SavedRegisters)] =
{
    MSM1_OSD1_CTRL_STAT,
    MSM1_OSD1_CTRL_STAT2,
    MSM1_OSD1_BLOCK0_W0,
    MSM1_OSD1_BLOCK0_W1,
    MSM1_OSD1_BLOCK0_W2,
    MSM1_OSD1_BLOCK0_W3,
    MSM1_OSD1_BLOCK0_W4,
    MSM1_OSD_BLEND_CTRL,
    MSM1_OSD_BLEND_DIN0_SCOPE_H,
    MSM1_OSD_BLEND_DIN0_SCOPE_V,
    MSM1_OSD_BLEND0_SIZE,
    MSM1_OSD_BLEND1_SIZE,
    MSM1_OSD1_BLEND_SRC_CTRL
};

static ULONG
Msm1Read(
    _In_ PMSM1_CONTEXT Context,
    _In_ ULONG Register)
{
    return READ_REGISTER_ULONG((PULONG)(Context->Vpu + MSM1_REG(Register)));
}

static VOID
Msm1Write(
    _In_ PMSM1_CONTEXT Context,
    _In_ ULONG Register,
    _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Context->Vpu + MSM1_REG(Register)), Value);
}

static VOID
Msm1WriteCanvas(
    _In_ PMSM1_CONTEXT Context,
    _In_ ULONG Low,
    _In_ ULONG High)
{
    WRITE_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_DATA_LOW), Low);
    WRITE_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_DATA_HIGH), High);
    WRITE_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_ADDRESS),
                         MSM1_CANVAS_WRITE_ENABLE | Context->CanvasId);
    (VOID)READ_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_DATA_HIGH));
}

static VOID
Msm1ReadCanvas(
    _Inout_ PMSM1_CONTEXT Context)
{
    WRITE_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_ADDRESS),
                         MSM1_CANVAS_READ_ENABLE | Context->CanvasId);
    Context->SavedCanvasLow = READ_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_READ_LOW));
    Context->SavedCanvasHigh = READ_REGISTER_ULONG((PULONG)(Context->Canvas + MSM1_CANVAS_READ_HIGH));
}

static BOOLEAN
Msm1ValidateMode(
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    return Width >= MSM1_WIDTH_MIN &&
           Height >= MSM1_HEIGHT_MIN &&
           Width <= SOFTGPU_MAX_DISPLAY_WIDTH &&
           Height <= SOFTGPU_MAX_DISPLAY_HEIGHT &&
           Width <= 0x1fff && Height <= 0x1fff &&
           Width <= MAXULONG / SOFTGPU_DISPLAY_BYTES_PER_PIXEL;
}

static VOID
Msm1SaveOutput(
    _Inout_ PMSM1_CONTEXT Context)
{
    ULONG Index;
    ULONG Word0;

    for (Index = 0; Index < RTL_NUMBER_OF(Msm1SavedOffsets); ++Index)
        Context->SavedRegisters[Index] = Msm1Read(Context, Msm1SavedOffsets[Index]);

    Word0 = Context->SavedRegisters[2];
    Context->CanvasId = (Word0 >> 16) & 0xff;
    Msm1ReadCanvas(Context);
    Context->SavedStateValid = TRUE;
}

static VOID
Msm1RestoreOutputLocked(
    _Inout_ PMSM1_CONTEXT Context)
{
    ULONG Index;

    if (!Context->OwnsOutput || !Context->SavedStateValid)
        return;

    Msm1Write(Context,
              MSM1_OSD1_CTRL_STAT,
              Msm1Read(Context, MSM1_OSD1_CTRL_STAT) &
                  ~(MSM1_OSD_ENABLE | MSM1_OSD_BLOCK0_ENABLE));
    Msm1WriteCanvas(Context, Context->SavedCanvasLow, Context->SavedCanvasHigh);
    for (Index = 1; Index < RTL_NUMBER_OF(Msm1SavedOffsets); ++Index)
        Msm1Write(Context, Msm1SavedOffsets[Index], Context->SavedRegisters[Index]);
    KeMemoryBarrier();
    Msm1Write(Context, MSM1_OSD1_CTRL_STAT, Context->SavedRegisters[0]);
    Context->OwnsOutput = FALSE;
}

static NTSTATUS
Msm1ProgramCanvas(
    _Inout_ PMSM1_CONTEXT Context,
    _In_ PHYSICAL_ADDRESS Address,
    _In_ ULONG Pitch,
    _In_ ULONG Height)
{
    ULONGLONG Physical = (ULONGLONG)Address.QuadPart;
    ULONGLONG End;
    ULONGLONG StrideUnits;
    ULONG DataLow, DataHigh;

    if (Physical == 0 || Pitch == 0 || Height == 0 ||
        Physical > MSM1_DMA_LIMIT ||
        (ULONGLONG)Pitch > MSM1_DMA_LIMIT - Physical ||
        (ULONGLONG)Pitch > 0x3fff8 || Height > 0x1fff)
    {
        return STATUS_INVALID_PARAMETER;
    }

    End = Physical + (ULONGLONG)Pitch * Height;
    if (End <= Physical || End - 1 > MSM1_DMA_LIMIT)
        return STATUS_INVALID_PARAMETER;

    StrideUnits = ((ULONGLONG)Pitch + 7) >> 3;
    if (StrideUnits > 0x1fff)
        return STATUS_INVALID_PARAMETER;

    DataLow = (ULONG)((Physical + 7) >> 3) | ((ULONG)StrideUnits << 29);
    DataHigh = (ULONG)(StrideUnits >> 3) | (Height << 9);
    Msm1WriteCanvas(Context, DataLow, DataHigh);
    return STATUS_SUCCESS;
}

static NTSTATUS
Msm1ApplyPrimaryLocked(
    _Inout_ PMSM1_CONTEXT Context)
{
    ULONG Control, Control2, Word0, Blend;
    NTSTATUS Status;

    if (!Context->PrimaryVisible || !Context->DisplayPowerOn || Context->Primary.QuadPart == 0)
    {
        Control = Msm1Read(Context, MSM1_OSD1_CTRL_STAT);
        Msm1Write(Context, MSM1_OSD1_CTRL_STAT,
                  Control & ~(MSM1_OSD_ENABLE | MSM1_OSD_BLOCK0_ENABLE));
        Context->OwnsOutput = TRUE;
        return STATUS_SUCCESS;
    }

    Status = Msm1ProgramCanvas(Context, Context->Primary, Context->Pitch, Context->Height);
    if (!NT_SUCCESS(Status))
        return Status;

    Control2 = Msm1Read(Context, MSM1_OSD1_CTRL_STAT2);
    Control2 = (Control2 & ~MSM1_OSD_ALPHA_REPLACE) | MSM1_OSD_ALPHA_REPLACE;
    Msm1Write(Context, MSM1_OSD1_CTRL_STAT2,
              Control2 | MSM1_OSD_ALPHA_REPLACE_VALUE);

    Word0 = (Context->CanvasId << 16) |
            MSM1_OSD_ENDIAN_LITTLE |
            MSM1_OSD_BLOCK_32 |
            MSM1_OSD_ARGB8888;
    Msm1Write(Context, MSM1_OSD1_BLOCK0_W0, Word0);
    Msm1Write(Context, MSM1_OSD1_BLOCK0_W1, (Context->Width - 1) << 16);
    Msm1Write(Context, MSM1_OSD1_BLOCK0_W2, (Context->Height - 1) << 16);
    Msm1Write(Context, MSM1_OSD1_BLOCK0_W3, (Context->Width - 1) << 16);
    Msm1Write(Context, MSM1_OSD1_BLOCK0_W4, (Context->Height - 1) << 16);

    Blend = (1UL) |
            (1UL << 20) |
            (1UL << 24) |
            (1UL << 25) |
            (1UL << 26) |
            (1UL << 27) |
            (4UL << 29);
    Msm1Write(Context, MSM1_OSD_BLEND_CTRL, Blend);
    Msm1Write(Context, MSM1_OSD_BLEND_DIN0_SCOPE_H, (Context->Width - 1) << 16);
    Msm1Write(Context, MSM1_OSD_BLEND_DIN0_SCOPE_V, (Context->Height - 1) << 16);
    Msm1Write(Context, MSM1_OSD_BLEND0_SIZE, (Context->Height << 16) | Context->Width);
    Msm1Write(Context, MSM1_OSD_BLEND1_SIZE, (Context->Height << 16) | Context->Width);

    Control = MSM1_OSD_ENABLE | (0x100UL << 12) | MSM1_OSD_BLOCK0_ENABLE;
    Msm1Write(Context, MSM1_OSD1_CTRL_STAT, Control);
    Msm1Write(Context, MSM1_OSD1_BLEND_SRC_CTRL,
              (Msm1Read(Context, MSM1_OSD1_BLEND_SRC_CTRL) & ~0x300UL) |
                  MSM1_OSD_BLEND_PATH_ENABLE | MSM1_OSD_POSTBLEND_SOURCE);
    KeMemoryBarrier();
    Context->OwnsOutput = TRUE;
    return STATUS_SUCCESS;
}

/*
 * Hot-plug.  Windows is always told the one output is connected (a box that boots with no monitor still gets its
 * desktop), so the watcher only reports arrival: when the sink's hot-plug line rises, the EDID is read again,
 * published, and dxgkrnl is told the child is connected so it asks for the descriptor and rebuilds the topology.
 * An arrival also wakes the display, as a screen that is switched on should show something.
 * A removal is noted in the log and nothing else; the desktop stays where it is.
 */
static VOID
NTAPI
Msm1HpdThread(_In_ PVOID Argument)
{
    PMSM1_CONTEXT Context = Argument;
    LARGE_INTEGER Interval;
    BOOLEAN Last = Msm1HdmiSinkPresent(&Context->Tree);

    Interval.QuadPart = -(LONGLONG)MSM1_HPD_POLL_MS * 10000;
    while (KeWaitForSingleObject(&Context->HpdStop, Executive, KernelMode, FALSE, &Interval) == STATUS_TIMEOUT)
    {
        BOOLEAN Now = Msm1HdmiSinkPresent(&Context->Tree);
        UCHAR Edid[MSM1_EDID_MAX_SIZE];
        ULONG Length = 0;
        DXGK_CHILD_STATUS Child;

        if (Now == Last)
            continue;
        Last = Now;
        if (!Now)
        {
            DbgPrintEx(101, 0, "MESONSM1VPU: sink unplugged (HPD low); keeping the desktop\n");
            continue;
        }

        DbgPrintEx(101, 0, "MESONSM1VPU: sink plugged (HPD high)\n");
        RtlZeroMemory(Edid, sizeof(Edid));
        (VOID)Msm1HdmiReadEdid(&Context->Tree, Edid, &Length);
        if (Length != 0 && Context->Device != NULL)
        {
            RtlCopyMemory(Context->Device->Edid, Edid, Length);
            Context->Device->EdidLength = Length;
            DbgPrintEx(101, 0, "MESONSM1VPU: EDID republished, %lu byte(s)\n", Length);
        }
        RtlZeroMemory(&Child, sizeof(Child));
        Child.Type = StatusConnection;
        Child.ChildUid = SOFTGPU_CHILD_UID;
        Child.HotPlug.Connected = TRUE;
        if (Context->IndicateChildStatus != NULL)
            (VOID)Context->IndicateChildStatus(Context->DxgkDeviceHandle, &Child);
        PoSetSystemState(ES_DISPLAY_REQUIRED);
    }
    /* Last use of the Context; Msm1StopHpdWatcher waits for this when it holds no reference to the thread. */
    KeSetEvent(&Context->HpdExited, IO_NO_INCREMENT, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID
Msm1StartHpdWatcher(_Inout_ PMSM1_CONTEXT Context)
{
    NTSTATUS Status;

    KeInitializeEvent(&Context->HpdStop, NotificationEvent, FALSE);
    KeInitializeEvent(&Context->HpdExited, NotificationEvent, FALSE);
    Status = PsCreateSystemThread(&Context->HpdThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, Msm1HpdThread, Context);
    if (!NT_SUCCESS(Status))
    {
        Context->HpdThread = NULL;
        return;
    }
    if (!NT_SUCCESS(ObReferenceObjectByHandle(Context->HpdThread, SYNCHRONIZE, *PsThreadType, KernelMode,
                                              (PVOID *)&Context->HpdThreadObject, NULL)))
        Context->HpdThreadObject = NULL;
}

static VOID
Msm1StopHpdWatcher(_Inout_ PMSM1_CONTEXT Context)
{
    if (Context->HpdThread == NULL)
        return;
    KeSetEvent(&Context->HpdStop, IO_NO_INCREMENT, FALSE);
    if (Context->HpdThreadObject != NULL)
    {
        KeWaitForSingleObject(Context->HpdThreadObject, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Context->HpdThreadObject);
    }
    else
    {
        /* No object reference was possible; the thread still uses the Context, so wait for it to say it is done. */
        KeWaitForSingleObject(&Context->HpdExited, Executive, KernelMode, FALSE, NULL);
    }
    ZwClose(Context->HpdThread);
    Context->HpdThread = NULL;
    Context->HpdThreadObject = NULL;
}

static VOID
Msm1ReleaseContext(
    _Inout_ PMSM1_CONTEXT Context,
    _In_ BOOLEAN Restore)
{
    KIRQL OldIrql;

    Msm1StopHpdWatcher(Context);
    if (Context->HdmiPhyControl != 0)
        (VOID)Msm1HdmiSetSignal(&Context->Tree, &Context->HdmiPhyControl, TRUE);
    if (Restore && Context->Vpu != NULL && Context->Canvas != NULL)
    {
        KeAcquireSpinLock(&Context->Lock, &OldIrql);
        Msm1RestoreOutputLocked(Context);
        KeReleaseSpinLock(&Context->Lock, OldIrql);
    }
    if (Context->Buffer != NULL)
        MmFreeContiguousMemorySpecifyCache(Context->Buffer, Context->BufferSize, MmWriteCombined);
    if (Context->Canvas != NULL)
        Context->Tree.Io->Unmap(Context->Canvas, Context->CanvasSize);
    if (Context->Vpu != NULL)
        Context->Tree.Io->Unmap(Context->Vpu, Context->VpuSize);
    FdtDriverClose(&Context->Tree);
    ExFreePoolWithTag(Context, MSM1_TAG);
}

static NTSTATUS
NTAPI
Msm1SetMode(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ const SOFTGPU_DISPLAY_MODE *Mode)
{
    PMSM1_CONTEXT Context;
    KIRQL OldIrql;
    NTSTATUS Status;

    if (Device == NULL || Mode == NULL || Device->PlatformContext == NULL)
        return STATUS_INVALID_PARAMETER;
    Context = Device->PlatformContext;
    if (Mode->Pitch < Mode->Width * SOFTGPU_DISPLAY_BYTES_PER_PIXEL ||
        (ULONGLONG)Mode->Pitch * Mode->Height > Context->BufferSize)
    {
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    }
    if (Mode->Width == Context->Width && Mode->Height == Context->Height)
        return STATUS_SUCCESS;
    if (!Msm1HdmiModeSupported(&Context->Tree, Mode->Width, Mode->Height))
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;

    /* Re-time the live output, then point the OSD at the new frame size; the buffer stays the 1080p-sized one */
    DbgPrintEx(101, 0, "MESONSM1VPU: SetMode %lux%lu -> %lux%lu\n",
               Context->Width, Context->Height, Mode->Width, Mode->Height);
    Status = Msm1HdmiSetMode(&Context->Tree, Context->Vpu, Context->VpuSize, Mode->Width, Mode->Height);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: HDMI re-time failed 0x%08lx\n", Status);
        return Status;
    }
    if (!Context->DisplayPowerOn)
        (VOID)Msm1HdmiSetSignal(&Context->Tree, &Context->HdmiPhyControl, FALSE);
    KeAcquireSpinLock(&Context->Lock, &OldIrql);
    Context->Width = Mode->Width;
    Context->Height = Mode->Height;
    Context->Pitch = Mode->Pitch;
    Status = Msm1ApplyPrimaryLocked(Context);
    KeReleaseSpinLock(&Context->Lock, OldIrql);
    DbgPrintEx(101, 0, "MESONSM1VPU: SetMode result 0x%08lx\n", Status);
    return Status;
}

/*
 * The FDT bus publishes FdtPath into the device key on START_DEVICE and on the resource requirement
 * query.  dxgkrnl calls AddDevice before either has happened for a freshly installed display adapter,
 * which left the device without FdtPath and made AddDevice fail forever (the failed device is never
 * started, so the value never appeared).  The VPU is a singleton node, so fall back to its compatible.
 */
static NTSTATUS
Msm1OpenTree(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject,
    _Out_ PFDT_DRIVER_TREE Tree)
{
    NTSTATUS Status;

    Status = FdtDriverOpen(PhysicalDeviceObject, Tree);
    if (NT_SUCCESS(Status))
        return Status;
    return Msm1OpenDisplayNode(Tree);
}

NTSTATUS
SoftGpuPlatformValidatePdo(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    FDT_DRIVER_TREE Tree;
    NTSTATUS Status;
    BOOLEAN Match;

    if (PhysicalDeviceObject == NULL)
        return STATUS_INVALID_PARAMETER;
    Status = Msm1OpenTree(PhysicalDeviceObject, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    Match = Msm1FindSoc(&Tree) != NULL;
    FdtDriverClose(&Tree);
    return Match ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

NTSTATUS
SoftGpuPlatformQueryStart(
    _In_ PSOFTGPU_DEVICE Device,
    _In_ PDXGK_INTERFACE DxgkInterface,
    _Out_ PSOFTGPU_PLATFORM_CONFIG Config)
{
    DXGK_DEVICE_INFO Information;
    PMSM1_CONTEXT Context;
    ULONG CanvasHandle, CanvasNode, OutputSize, Width, Height, Pitch;
    ULONG64 SlabSize;
    NTSTATUS Status;

    if (Device == NULL || DxgkInterface == NULL || Config == NULL ||
        DxgkInterface->DxgkCbGetDeviceInformation == NULL || Device->PlatformContext != NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Config, sizeof(*Config));
    RtlZeroMemory(&Information, sizeof(Information));
    Status = DxgkInterface->DxgkCbGetDeviceInformation(DxgkInterface->DeviceHandle,
                                                       &Information);
    if (!NT_SUCCESS(Status) || Information.PhysicalDeviceObject == NULL)
        return NT_SUCCESS(Status) ? STATUS_DEVICE_CONFIGURATION_ERROR : Status;

    Context = ExAllocatePoolZero(NonPagedPool, sizeof(*Context), MSM1_TAG);
    if (Context == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeInitializeSpinLock(&Context->Lock);
    Context->DisplayPowerOn = TRUE;
    Status = Msm1OpenTree(Information.PhysicalDeviceObject, &Context->Tree);
    if (!NT_SUCCESS(Status))
        goto Failure;

    Context->Vpu = FdtDriverMapReg(&Context->Tree, Context->Tree.Node, 0,
                                   NULL, &Context->VpuSize);
    if (Context->Vpu == NULL || Context->VpuSize < MSM1_REG(MSM1_VPP_OUT_H_V_SIZE) + sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    if (!FdtReadU32(&Context->Tree.Fdt, Context->Tree.Node, "amlogic,canvas", &CanvasHandle))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    CanvasNode = FdtDriverFindPhandle(&Context->Tree, CanvasHandle);
    if (CanvasNode == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    Context->Canvas = FdtDriverMapReg(&Context->Tree, CanvasNode, 0,
                                     NULL, &Context->CanvasSize);
    if (Context->Canvas == NULL || Context->CanvasSize < MSM1_CANVAS_READ_HIGH + sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    Status = Msm1HdmiPrepare(&Context->Tree);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: no usable HDMI transmitter 0x%08lx\n", Status);
        goto Failure;
    }
    Msm1SaveOutput(Context);
    Status = Msm1HdmiColdStart(&Context->Tree, Context->Vpu, Context->VpuSize, &Width, &Height);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: HDMI cold start failed 0x%08lx, keeping the loader output\n", Status);
    }
    {
        /* The cold start returns early when the loader already drives HDMI, so the sink is read on its own */
        NTSTATUS EdidStatus = Msm1HdmiReadEdid(&Context->Tree, Config->Edid, &Config->EdidLength);

        if (!NT_SUCCESS(EdidStatus))
        {
            Config->EdidLength = 0;
            DbgPrintEx(101, 0, "MESONSM1VPU: EDID unavailable 0x%08lx\n", EdidStatus);
        }
        else if (Config->EdidLength != 0)
        {
            DbgPrintEx(101, 0, "MESONSM1VPU: EDID published to dxgkrnl, %lu byte(s)\n", Config->EdidLength);
        }
    }
    OutputSize = Msm1Read(Context, MSM1_VPP_OUT_H_V_SIZE);
    Width = (OutputSize >> 16) & 0xffff;
    Height = OutputSize & 0xffff;
    if (!Msm1ValidateMode(Width, Height))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    if (Width > MAXULONG / SOFTGPU_DISPLAY_BYTES_PER_PIXEL)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    Pitch = Width * SOFTGPU_DISPLAY_BYTES_PER_PIXEL;
    SlabSize = (ULONGLONG)Pitch * Height;
    if (SlabSize == 0 || SlabSize > SOFTGPU_MAX_SURFACE_SIZE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    Pitch = (Pitch + MSM1_PITCH_ALIGN - 1) & ~(MSM1_PITCH_ALIGN - 1);
    SlabSize = (ULONGLONG)Pitch * Height;
    if (SlabSize == 0 || SlabSize > SOFTGPU_MAX_SURFACE_SIZE ||
        Pitch > SOFTGPU_MAX_DISPLAY_PITCH)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    {
        PHYSICAL_ADDRESS Low, High, Boundary;

        Low.QuadPart = 0;
        High.QuadPart = (LONGLONG)(MSM1_DMA_LIMIT - (SlabSize - 1));
        Boundary.QuadPart = 0;
        Context->BufferSize = (SIZE_T)SlabSize;
        Context->Buffer = MmAllocateContiguousMemorySpecifyCache(Context->BufferSize,
                                                                 Low,
                                                                 High,
                                                                 Boundary,
                                                                 MmWriteCombined);
        if (Context->Buffer == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Failure;
        }
        RtlZeroMemory(Context->Buffer, Context->BufferSize);
        Context->Primary = MmGetPhysicalAddress(Context->Buffer);
    }

    Context->Width = Width;
    Context->Height = Height;
    Context->Pitch = Pitch;
    Config->Width = Width;
    Config->Height = Height;
    Config->Format = D3DDDIFMT_X8R8G8B8;
    Config->ScanoutPhysicalAddress = Context->Primary;
    Config->ScanoutShadow = Context->Buffer;
    Config->ScanoutPitch = Pitch;
    Config->ScanoutSize = SlabSize;
    Config->HighestFrameBufferAddress.QuadPart = MSM1_DMA_LIMIT;
    Config->ModeCount = 1;
    Config->CurrentMode = 0;
    Config->Modes[0].Width = Width;
    Config->Modes[0].Height = Height;
    Config->Modes[0].Pitch = Pitch;
    Config->Modes[0].PlatformMode = 0;
    Config->SetMode = Msm1SetMode;
    Config->ChipType = Msm1FindSoc(&Context->Tree)->ChipType;
    Config->DacType = L"Internal HDMI transmitter (Synopsys DesignWare)";
    Config->BiosString = L"U-Boot";
    {
        static const struct { ULONG W, H; } Extra[] = { { 1920, 1080 }, { 1280, 720 } };
        ULONG k;

        for (k = 0; k < (sizeof(Extra) / sizeof(Extra[0])) && Config->ModeCount < SOFTGPU_MAX_DISPLAY_MODES; ++k)
        {
            ULONG ExtraPitch = Extra[k].W * SOFTGPU_DISPLAY_BYTES_PER_PIXEL;

            if ((Extra[k].W == Width && Extra[k].H == Height) ||
                !Msm1HdmiModeSupported(&Context->Tree, Extra[k].W, Extra[k].H) ||
                !Msm1HdmiEdidAllowsMode(Config->Edid, Config->EdidLength, Extra[k].W, Extra[k].H) ||
                (ULONGLONG)ExtraPitch * Extra[k].H > SlabSize)
                continue;
            Config->Modes[Config->ModeCount].Width = Extra[k].W;
            Config->Modes[Config->ModeCount].Height = Extra[k].H;
            Config->Modes[Config->ModeCount].Pitch = ExtraPitch;
            Config->Modes[Config->ModeCount].PlatformMode = Config->ModeCount;
            Config->ModeCount++;
        }
    }

    Context->PrimaryVisible = TRUE;
    Status = Msm1ApplyPrimaryLocked(Context);
    if (!NT_SUCCESS(Status))
        goto Failure;
    DbgPrintEx(101, 0, "MESONSM1VPU: scanout %lux%lu pitch %lu at 0x%llx\n",
               Width, Height, Pitch, (ULONGLONG)Context->Primary.QuadPart);
    Device->PlatformContext = Context;
    Context->Device = Device;
    Context->DxgkDeviceHandle = DxgkInterface->DeviceHandle;
    Context->IndicateChildStatus = DxgkInterface->DxgkCbIndicateChildStatus;
    Msm1StartHpdWatcher(Context);
    return STATUS_SUCCESS;

Failure:
    Msm1ReleaseContext(Context, FALSE);
    return Status;
}

ULONG
SoftGpuPlatformDmaBufferPrivateDataSize(VOID)
{
    return 0;
}

ULONG
SoftGpuPlatformDmaBufferSegmentSet(VOID)
{
    return 0;
}

NTSTATUS
SoftGpuPlatformStartScanout(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    if (Device == NULL || Device->PlatformContext == NULL)
        return STATUS_DEVICE_NOT_READY;
    Device->PlatformDirectScanout = FALSE;
    Device->PlatformHardwarePointer = FALSE;
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformStopScanout(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMSM1_CONTEXT Context;

    if (Device == NULL || Device->PlatformContext == NULL)
        return STATUS_SUCCESS;
    Context = Device->PlatformContext;
    Device->PlatformContext = NULL;
    Device->PlatformDirectScanout = FALSE;
    Msm1ReleaseContext(Context, TRUE);
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformSetPrimary(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ PHYSICAL_ADDRESS PrimaryAddress,
    _In_ ULONG Pitch,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ BOOLEAN Visible)
{
    PMSM1_CONTEXT Context;
    KIRQL OldIrql;
    NTSTATUS Status;

    if (Device == NULL || Device->PlatformContext == NULL)
        return STATUS_DEVICE_NOT_READY;
    Context = Device->PlatformContext;
    if (Width != Context->Width || Height != Context->Height ||
        Pitch < Width * SOFTGPU_DISPLAY_BYTES_PER_PIXEL ||
        Pitch > SOFTGPU_MAX_DISPLAY_PITCH)
    {
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    }

    KeAcquireSpinLock(&Context->Lock, &OldIrql);
    Context->Primary = PrimaryAddress;
    Context->Pitch = Pitch;
    Context->PrimaryVisible = Visible;
    Status = Msm1ApplyPrimaryLocked(Context);
    KeReleaseSpinLock(&Context->Lock, OldIrql);
    return Status;
}

NTSTATUS
SoftGpuPlatformPresentDisplayOnly(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ const DXGKARG_PRESENT_DISPLAYONLY *PresentDisplayOnly)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(PresentDisplayOnly);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformUpdatePointer(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return STATUS_NOT_SUPPORTED;
}

VOID
SoftGpuPlatformScanoutWritten(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ const RECT *Rect)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Rect);
    KeMemoryBarrier();
}

VOID
SoftGpuPlatformFillNodeMetadata(
    _In_ ULONG NodeOrdinal,
    _Out_ DXGKARG_GETNODEMETADATA *GetNodeMetadata)
{
    static const WCHAR FriendlyName[] = L"3D";

    UNREFERENCED_PARAMETER(NodeOrdinal);
    GetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_3D;
    RtlCopyMemory(GetNodeMetadata->FriendlyName, FriendlyName, sizeof(FriendlyName));
}

/*
 * Vertical blank from the encoder's line counter.  ENCP_INFO_READ keeps the current line in its upper half; that is
 * checked here, not assumed: the counter has to wrap twice at a 60 Hz frame period before the driver reports a
 * vertical blank.  A counter that does not run (or runs at another rate) leaves the timer-driven vsync in charge.
 */
static ULONG
Msm1EncoderLine(_In_ PMSM1_CONTEXT Context)
{
    return (Msm1Read(Context, MSM1_ENCP_INFO_READ) >> 16) & 0x1fff;
}

/* Waits for the line counter to wrap.  Returns the time it took in microseconds, or 0 on timeout. */
static ULONG
Msm1WaitLineWrap(_In_ PMSM1_CONTEXT Context, _In_ ULONG TimeoutUs)
{
    ULONG Previous = Msm1EncoderLine(Context), Waited;

    for (Waited = 0; Waited < TimeoutUs; Waited += 20)
    {
        ULONG Line = Msm1EncoderLine(Context);

        if (Line < Previous)
            return Waited != 0 ? Waited : 1;
        Previous = Line;
        KeStallExecutionProcessor(20);
    }
    return 0;
}

VOID
SoftGpuPlatformInitializeTiming(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMSM1_CONTEXT Context;
    LARGE_INTEGER Start, End, Frequency;
    ULONGLONG PeriodUs;

    if (Device == NULL)
        return;
    InterlockedExchange(&Device->ScanoutVBlankAvailable, 0);
    Context = Device->PlatformContext;
    if (Context == NULL || Context->Vpu == NULL)
        return;
    if (Msm1WaitLineWrap(Context, MSM1_VSYNC_PROBE_US) == 0)
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: encoder line counter does not run; vertical blank stays on the timer\n");
        return;
    }
    Start = KeQueryPerformanceCounter(&Frequency);
    if (Msm1WaitLineWrap(Context, MSM1_VSYNC_PROBE_US) == 0)
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: encoder line counter stopped; vertical blank stays on the timer\n");
        return;
    }
    End = KeQueryPerformanceCounter(NULL);
    PeriodUs = (ULONGLONG)(End.QuadPart - Start.QuadPart) * 1000000ULL / (ULONGLONG)Frequency.QuadPart;
    DbgPrintEx(101, 0, "MESONSM1VPU: vertical blank every %I64u us\n", PeriodUs);
    if (PeriodUs >= 15000 && PeriodUs <= 18500)
    {
        InterlockedExchange(&Context->VBlankOk, 1);
        InterlockedExchange(&Device->ScanoutVBlankAvailable, 1);
    }
}

BOOLEAN
SoftGpuPlatformWaitForVerticalBlank(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMSM1_CONTEXT Context;

    if (Device == NULL || InterlockedCompareExchange(&Device->ScanoutVBlankAvailable, 0, 0) == 0)
        return FALSE;
    Context = Device->PlatformContext;
    if (Context != NULL && Msm1WaitLineWrap(Context, MSM1_VSYNC_PROBE_US) != 0)
        return TRUE;
    InterlockedExchange(&Device->ScanoutVBlankAvailable, 0);
    return FALSE;
}

NTSTATUS
SoftGpuPlatformQueryScanLine(
    _In_ PSOFTGPU_DEVICE Device,
    _Inout_ PDXGKARG_GETSCANLINE GetScanLine)
{
    PMSM1_CONTEXT Context;
    ULONG First, Total, Line;

    if (Device == NULL || GetScanLine == NULL || GetScanLine->VidPnTargetId != 0)
        return STATUS_INVALID_PARAMETER;
    Context = Device->PlatformContext;
    if (Context == NULL || InterlockedCompareExchange(&Context->VBlankOk, 0, 0) == 0 ||
        !Msm1HdmiVerticalWindow(Context->Width, Context->Height, &First, &Total))
        return STATUS_NOT_SUPPORTED;

    Line = Msm1EncoderLine(Context);
    if (Line >= First && Line < First + Context->Height)
    {
        GetScanLine->InVerticalBlank = FALSE;
        GetScanLine->ScanLine = Line - First;
    }
    else
    {
        GetScanLine->InVerticalBlank = TRUE;
        GetScanLine->ScanLine = 0;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformQueryDescriptor(
    _In_ PSOFTGPU_DEVICE Device,
    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    return SoftGpuQueryEdidDescriptor(Device, DeviceDescriptor);
}

MEMORY_CACHING_TYPE
SoftGpuPlatformSegmentCacheType(VOID)
{
    return MmWriteCombined;
}

NTSTATUS
SoftGpuPlatformSetDisplayPower(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ BOOLEAN On)
{
    PMSM1_CONTEXT Context;
    KIRQL OldIrql;
    NTSTATUS Status;

    if (Device == NULL || Device->PlatformContext == NULL)
        return STATUS_DEVICE_NOT_READY;
    Context = Device->PlatformContext;
    KeAcquireSpinLock(&Context->Lock, &OldIrql);
    Context->DisplayPowerOn = On;
    Status = Msm1ApplyPrimaryLocked(Context);
    KeReleaseSpinLock(&Context->Lock, OldIrql);
    if (NT_SUCCESS(Status))
    {
        Status = Msm1HdmiSetSignal(&Context->Tree, &Context->HdmiPhyControl, On);
        DbgPrintEx(101, 0, "MESONSM1VPU: HDMI signal %s 0x%08lx\n", On ? "on" : "off", Status);
    }
    return Status;
}
