/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali-450 (Utgard) platform provider: POST framebuffer scanout and GP/PP job submission
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "softgpu.h"
#include "softgpu_2d_core.h"
#include <libernt/drivers/fdtdrv.h>
#include "mali450_hw.h"
#include "mali450_pgt.h"

#define NDEBUG
#include <debug.h>

#define MALI450_TAG                 'ilaM'
#define MALI450_RING_SIZE           16UL
#define MALI450_WATCHDOG_PERIOD_MS  100
#define MALI450_JOB_TIMEOUT_100NS   (5ULL * 10000000ULL)
#define MALI450_MIN_SLAB_SIZE       (128UL * 1024UL * 1024UL)
#define MALI450_SURFACE_COUNT       4UL

/* A flip completes after one full frame (60 Hz is 16.7 ms), so the buffer scanned out before is free again. */
#define MALI450_FLIP_WAIT_100NS     (2LL * 10000LL)

/* Used when the node has no usable interrupt-names; mainline rk3328 describes two. */
#define MALI450_DEFAULT_PP_COUNT    2UL

typedef enum _MALI450_ENTRY_STATE
{
    Mali450EntryQueued,
    Mali450EntryRunning,
    Mali450EntryDone
} MALI450_ENTRY_STATE;

typedef struct _MALI450_RING_ENTRY
{
    MALI450_ENTRY_STATE State;
    ULONG Fence;
    BOOLEAN Nop;
    NTSTATUS Result;
    ULONGLONG StartTime;
    M450_DMA_PACKET Packet;
} MALI450_RING_ENTRY, *PMALI450_RING_ENTRY;

#define M450_MAX_IRQS 8

typedef struct _MALI450_CONTEXT
{
    FDT_DRIVER_TREE Tree;
    ULONG64 RegistersBase;
    ULONG RegistersSize;
    M450_HW Hw;
    M450_PGT Pgt;
    struct { ULONGLONG GpuVa, Physical, Size; ULONG Flags; BOOLEAN Valid; } MapCache[M450_MAX_MAPPINGS + 8];
    M450_EVENTS Accumulated;
    LARGE_INTEGER RunStartQpc, LastEndQpc, QpcFreq;
    ULONGLONG StatGpTicks, StatGpJobs, StatPpTicks, StatPpJobs, StatFlips, StatGapTicks, StatGapSamples;
    PSOFTGPU_DEVICE Device;
    NTSTATUS InitStatus;
    BOOLEAN HwReady;
    BOOLEAN HwFailed;
    BOOLEAN ResetPending;
    ULONG Head;
    ULONG Tail;
    ULONG Running;
    BOOLEAN HasRunning;
    ULONG NotifiedFaultFence;
    ULONG ScreenPitch;
    volatile LONG IsrCalls;
    volatile LONG IsrHandled;
    volatile LONG DpcCalls;
    PKINTERRUPT ExtraInterrupts[M450_MAX_IRQS];
    ULONG ExtraInterruptCount;
    /* Scanout flip through the VOP (see M450_KIND_FLIP). All fields are guarded by the device FenceLock. */
    PUCHAR Vop;
    BOOLEAN FlipActive;
    ULONG FlipSavedMst;
    ULONG FlipSavedVir;
    ULONGLONG FlipOwner;
    BOOLEAN OverlayActive;
    ULONGLONG OverlayOwner;
    KTIMER FlipTimer;
    KDPC FlipDpc;
    KTIMER Watchdog;
    KDPC WatchdogDpc;
    WORK_QUEUE_ITEM ResetItem;
    KEVENT ResetIdle;
    MALI450_RING_ENTRY Ring[MALI450_RING_SIZE];
} MALI450_CONTEXT, *PMALI450_CONTEXT;

typedef struct _MALI450_NOTIFICATION
{
    PSOFTGPU_DEVICE Device;
    ULONG Fence;
    NTSTATUS Status;
} MALI450_NOTIFICATION;

static BOOLEAN
Mali450IsNopStream(_In_reads_bytes_(Length) const VOID *Buffer, _In_ ULONG Length)
{
    const UCHAR *Bytes = Buffer;
    SOFTGPU_CMD Command;
    ULONG Offset;

    if (Buffer == NULL || Length == 0 || Length % sizeof(Command) != 0)
        return FALSE;
    for (Offset = 0; Offset < Length; Offset += sizeof(Command))
    {
        RtlCopyMemory(&Command, Bytes + Offset, sizeof(Command));
        if (Command.Magic != SOFTGPU_CMD_MAGIC || Command.Size != sizeof(Command) ||
            Command.Op != SOFTGPU_CMD_OP_NOP)
        {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOLEAN NTAPI
Mali450NotifySynchronized(_In_ PVOID Parameter)
{
    MALI450_NOTIFICATION *Notification = Parameter;
    PSOFTGPU_DEVICE Device = Notification->Device;
    PMALI450_CONTEXT Context = Device->PlatformContext;
    PSOFTGPU_ENGINE Engine = &Device->Engines[SOFTGPU_NODE_3D];
    DXGKARGCB_NOTIFY_INTERRUPT_DATA NotifyData;
    ULONG Fence = Notification->Fence;

    ASSERT(KeGetCurrentIrql() > DISPATCH_LEVEL);
    RtlZeroMemory(&NotifyData, sizeof(NotifyData));
    if (NT_SUCCESS(Notification->Status))
    {
        if (Engine->NotifiedFence != 0 && (LONG)(Fence - Engine->NotifiedFence) <= 0)
            return TRUE;
        if (Engine->CompletedFence == 0 || (LONG)(Fence - Engine->CompletedFence) > 0)
            Engine->CompletedFence = Fence;
        Engine->NotifiedFence = Fence;
        NotifyData.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        NotifyData.DmaCompleted.SubmissionFenceId = Fence;
        NotifyData.DmaCompleted.NodeOrdinal = 0;
        NotifyData.DmaCompleted.EngineOrdinal = 0;
    }
    else
    {
        if (Context->NotifiedFaultFence != 0 && (LONG)(Fence - Context->NotifiedFaultFence) <= 0)
            return TRUE;
        Context->NotifiedFaultFence = Fence;
        NotifyData.InterruptType = DXGK_INTERRUPT_DMA_FAULTED;
        NotifyData.DmaFaulted.FaultedFenceId = Fence;
        NotifyData.DmaFaulted.Status = Notification->Status;
        NotifyData.DmaFaulted.NodeOrdinal = 0;
        NotifyData.DmaFaulted.EngineOrdinal = 0;
    }
    Device->DxgkInterface.DxgkCbNotifyInterrupt(Device->DxgkInterface.DeviceHandle, &NotifyData);
    Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
    return TRUE;
}

static BOOLEAN
Mali450Notify(_Inout_ PSOFTGPU_DEVICE Device, _In_ ULONG Fence, _In_ NTSTATUS Status)
{
    MALI450_NOTIFICATION Notification;
    BOOLEAN Published = FALSE;

    if (Device->DxgkInterface.DxgkCbSynchronizeExecution == NULL ||
        Device->DxgkInterface.DxgkCbNotifyInterrupt == NULL || Device->DxgkInterface.DxgkCbQueueDpc == NULL)
    {
        return FALSE;
    }
    Notification.Device = Device;
    Notification.Fence = Fence;
    Notification.Status = Status;
    Status = Device->DxgkInterface.DxgkCbSynchronizeExecution(
        Device->DxgkInterface.DeviceHandle, Mali450NotifySynchronized, &Notification, 0, &Published);
    return NT_SUCCESS(Status) && Published;
}

static VOID NTAPI
Mali450ResetWorker(_In_ PVOID Parameter)
{
    PSOFTGPU_DEVICE Device = Parameter;
    PMALI450_CONTEXT Context = Device->PlatformContext;
    NTSTATUS Status;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    Status = M450HwReset(&Context->Hw);
    if (!NT_SUCCESS(Status))
        DPRINT1("MALI-450: reset failed 0x%08lx\n", Status);

    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context->HwFailed = !NT_SUCCESS(Status);
    RtlZeroMemory(&Context->Accumulated, sizeof(Context->Accumulated));
    Context->ResetPending = FALSE;
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    KeSetEvent(&Context->ResetIdle, IO_NO_INCREMENT, FALSE);
    if (Device->DxgkInterface.DxgkCbQueueDpc != NULL)
        Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
}

/* Called with FenceLock held. */
static VOID
Mali450RequestResetLocked(_Inout_ PMALI450_CONTEXT Context)
{
    if (Context->ResetPending)
        return;
    Context->ResetPending = TRUE;
    KeClearEvent(&Context->ResetIdle);
    ExInitializeWorkItem(&Context->ResetItem, Mali450ResetWorker, Context->Device);
    ExQueueWorkItem(&Context->ResetItem, DelayedWorkQueue);
}

static NTSTATUS
Mali450StartEntry(_Inout_ PMALI450_CONTEXT Context, _In_ const M450_DMA_PACKET *Packet)
{
    NTSTATUS Status;
    ULONG Index, Pass;

    /*
     * The page table is persistent: building it costs milliseconds (uncached memory, thousands of entries) and the
     * same buffers appear in nearly every job. A region that is already mapped as requested is left alone; one that
     * changed is unmapped and mapped again. Any failure falls back to a full rebuild.
     */
    for (Pass = 0; Pass < 2; ++Pass)
    {
        BOOLEAN Failed = FALSE;

        if (Pass == 1)
        {
            M450PgtReset(&Context->Pgt);
            RtlZeroMemory(Context->MapCache, sizeof(Context->MapCache));
        }
        for (Index = 0; Index < Packet->MappingCount && !Failed; ++Index)
        {
            const M450_DMA_MAPPING *Mapping = &Packet->Mappings[Index];
            ULONG Slot, Free = ARRAYSIZE(Context->MapCache);
            BOOLEAN Hit = FALSE;

            for (Slot = 0; Slot < ARRAYSIZE(Context->MapCache); ++Slot)
            {
                if (!Context->MapCache[Slot].Valid)
                {
                    if (Free == ARRAYSIZE(Context->MapCache))
                        Free = Slot;
                    continue;
                }
                if (Context->MapCache[Slot].GpuVa == Mapping->GpuVa && Context->MapCache[Slot].Physical == Mapping->Physical &&
                    Context->MapCache[Slot].Size == Mapping->Size &&
                    (Context->MapCache[Slot].Flags & Mapping->Flags) == Mapping->Flags)
                {
                    Hit = TRUE;
                    break;
                }
                if (Mapping->GpuVa < Context->MapCache[Slot].GpuVa + Context->MapCache[Slot].Size &&
                    Context->MapCache[Slot].GpuVa < Mapping->GpuVa + Mapping->Size)
                {
                    M450PgtUnmap(&Context->Pgt, Context->MapCache[Slot].GpuVa, Context->MapCache[Slot].Size);
                    Context->MapCache[Slot].Valid = FALSE;
                    if (Free == ARRAYSIZE(Context->MapCache))
                        Free = Slot;
                }
            }
            if (Hit)
                continue;
            if (Free == ARRAYSIZE(Context->MapCache))
            {
                Failed = TRUE;
                break;
            }
            Status = M450PgtMap(&Context->Pgt, Mapping->GpuVa, Mapping->Physical, Mapping->Size, Mapping->Flags);
            if (!NT_SUCCESS(Status))
            {
                if (Pass == 1)
                    return Status;
                Failed = TRUE;
                break;
            }
            Context->MapCache[Free].GpuVa = Mapping->GpuVa;
            Context->MapCache[Free].Physical = Mapping->Physical;
            Context->MapCache[Free].Size = Mapping->Size;
            Context->MapCache[Free].Flags = Mapping->Flags;
            Context->MapCache[Free].Valid = TRUE;
        }
        if (!Failed)
            break;
        if (Pass == 1)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    KeMemoryBarrier();
    RtlZeroMemory(&Context->Accumulated, sizeof(Context->Accumulated));
    return M450HwStartJob(&Context->Hw, &Packet->Job, M450PgtRootPhysical(&Context->Pgt));
}

static VOID
Mali450FinishRunning(_Inout_ PMALI450_CONTEXT Context, _In_ NTSTATUS Result)
{
    PMALI450_RING_ENTRY Entry = &Context->Ring[Context->Running % MALI450_RING_SIZE];

    ASSERT(Context->HasRunning && Entry->State == Mali450EntryRunning);
    {
        LARGE_INTEGER Now = KeQueryPerformanceCounter(NULL);

        if (Entry->Packet.Job.Kind == M450_KIND_GP)
        {
            Context->StatGpTicks += (ULONGLONG)(Now.QuadPart - Context->RunStartQpc.QuadPart);
            Context->StatGpJobs++;
        }
        else if (Entry->Packet.Job.Kind == M450_KIND_PP)
        {
            Context->StatPpTicks += (ULONGLONG)(Now.QuadPart - Context->RunStartQpc.QuadPart);
            Context->StatPpJobs++;
        }
        else
            Context->StatFlips++;
        Context->LastEndQpc = Now;
    }
    Entry->State = Mali450EntryDone;
    Entry->Result = Result;
    Context->HasRunning = FALSE;
    M450HwFinishJob(&Context->Hw);
}

static VOID
Mali450AccumulateEvents(_Inout_ PMALI450_CONTEXT Context)
{
    M450_EVENTS Taken;
    ULONG Index;

    M450HwTakeEvents(&Context->Hw, &Taken);
    Context->Accumulated.Gp |= Taken.Gp;
    Context->Accumulated.GpMmu |= Taken.GpMmu;
    for (Index = 0; Index < M450_MAX_PP; ++Index)
    {
        Context->Accumulated.Pp[Index] |= Taken.Pp[Index];
        Context->Accumulated.PpMmu[Index] |= Taken.PpMmu[Index];
    }
}

#define VOP_READ(Context, Off)  READ_REGISTER_ULONG((PULONG)((Context)->Vop + (Off)))
#define VOP_WRITE(Context, Off, Value) WRITE_REGISTER_ULONG((PULONG)((Context)->Vop + (Off)), (Value))

/* Show the desktop framebuffer again. Called with FenceLock held. */
static VOID
Mali450RestoreScanoutLocked(_Inout_ PMALI450_CONTEXT Context)
{
    if (!Context->FlipActive || Context->Vop == NULL)
        return;
    VOP_WRITE(Context, M450_VOP_WIN0_VIR, Context->FlipSavedVir);
    VOP_WRITE(Context, M450_VOP_WIN0_MST, Context->FlipSavedMst);
    VOP_WRITE(Context, M450_VOP_CFG_DONE, 1);
    Context->FlipActive = FALSE;
    Context->FlipOwner = 0;
    DPRINT1("MALI-450: scanout back to the desktop (mst %08lx)\n", Context->FlipSavedMst);
}

static VOID
Mali450OverlayOffLocked(_Inout_ PMALI450_CONTEXT Context)
{
    if (!Context->OverlayActive || Context->Vop == NULL)
        return;
    VOP_WRITE(Context, M450_VOP_WIN1_CTRL0, VOP_READ(Context, M450_VOP_WIN1_CTRL0) & ~M450_VOP_WIN0_EN);
    VOP_WRITE(Context, M450_VOP_CFG_DONE, 1);
    Context->OverlayActive = FALSE;
    Context->OverlayOwner = 0;
    DPRINT1("MALI-450: overlay off\n");
}

/* Called with FenceLock held. Returns TRUE when a frame has to pass before the job may complete. */
static NTSTATUS
Mali450StartFlip(_Inout_ PMALI450_CONTEXT Context, _In_ const M450_DMA_PACKET *Packet, _Out_ PBOOLEAN WaitForFrame)
{
    ULONG Pitch = Packet->Job.GpFrame[0];
    ULONG Width = Packet->Job.GpFrame[1];
    ULONG Height = Packet->Job.GpFrame[2];
    ULONG Act, Vir;
    ULONGLONG Physical;

    *WaitForFrame = FALSE;
    if (Context->Vop == NULL)
        return STATUS_NOT_SUPPORTED;
    if ((Packet->Job.Flags & (M450_FLIP_FLAG_RESTORE | M450_FLIP_FLAG_OVERLAY)) == (M450_FLIP_FLAG_RESTORE | M450_FLIP_FLAG_OVERLAY))
    {
        Mali450OverlayOffLocked(Context);
        return STATUS_SUCCESS;
    }
    if (Packet->Job.Flags & M450_FLIP_FLAG_RESTORE)
    {
        Mali450RestoreScanoutLocked(Context);
        return STATUS_SUCCESS;
    }
    if (Packet->Job.Flags & M450_FLIP_FLAG_OVERLAY)
    {
        ULONG DeskAct, DeskSt, Ctrl;
        ULONG X = Packet->Job.GpFrame[3], Y = Packet->Job.GpFrame[4];

        if (Packet->MappingCount != 1 || Pitch == 0 || Width == 0 || Height == 0 || Width > 4096 || Height > 4096 ||
            Pitch < Width * 4UL || Packet->Mappings[0].Size < (ULONGLONG)Pitch * Height || X > 4096 || Y > 4096)
        {
            return STATUS_INVALID_PARAMETER;
        }
        Physical = Packet->Mappings[0].Physical;
        if ((Physical & 3) != 0 || Physical + (ULONGLONG)Pitch * Height > 0x100000000ULL)
            return STATUS_INVALID_ADDRESS;
        if (!(VOP_READ(Context, M450_VOP_WIN0_CTRL0) & M450_VOP_WIN0_EN))
            return STATUS_NOT_SUPPORTED;
        DeskAct = VOP_READ(Context, M450_VOP_WIN0_ACT);
        if (X + Width > (DeskAct & 0x1FFF) + 1 || Y + Height > ((DeskAct >> 16) & 0x1FFF) + 1)
            return STATUS_INVALID_PARAMETER;   /* the window has to lie inside the desktop */
        DeskSt = VOP_READ(Context, M450_VOP_WIN0_DSP_ST);
        VOP_WRITE(Context, M450_VOP_WIN1_CTRL2, 0x43);        /* its own channel, firmware left the one of win0 (0x21) */
        VOP_WRITE(Context, M450_VOP_WIN1_SRC_ALPHA, 0);        /* opaque, no blending */
        VOP_WRITE(Context, M450_VOP_WIN1_VIR, Pitch / 4);
        VOP_WRITE(Context, M450_VOP_WIN1_MST, (ULONG)Physical);
        VOP_WRITE(Context, M450_VOP_WIN1_ACT, ((Height - 1) << 16) | (Width - 1));
        VOP_WRITE(Context, M450_VOP_WIN1_DSP_INFO, ((Height - 1) << 16) | (Width - 1));
        VOP_WRITE(Context, M450_VOP_WIN1_DSP_ST, (((DeskSt >> 16) + Y) << 16) | ((DeskSt & 0xFFFF) + X));
        /* Line buffer mode, bits 7:5 (as rk3328display sets it for WIN0): RGB 3840x2, 2560x4, 1920x5 or 1280x8 by width. */
        {
            ULONG Lb = Width > 2560 ? 2 : (Width > 1920 ? 3 : (Width > 1280 ? 4 : 5));

            Ctrl = VOP_READ(Context, M450_VOP_WIN1_CTRL0);
            VOP_WRITE(Context, M450_VOP_WIN1_CTRL0, (Ctrl & ~((7UL << 5) | 0xEUL)) | (Lb << 5) | M450_VOP_WIN0_EN);   /* format 0: XRGB8888 */
        }
        VOP_WRITE(Context, M450_VOP_CFG_DONE, 1);
        if (!Context->OverlayActive)
            DPRINT1("MALI-450: overlay on WIN1 %lux%lu at %lu,%lu pitch %lu (win0 st %08lx)\n", Width, Height, X, Y, Pitch, DeskSt);
        Context->OverlayActive = TRUE;
        Context->OverlayOwner = Packet->Owner;
        return STATUS_SUCCESS;   /* no frame wait: the buffer is stable for the next frame */
    }
    if (Packet->MappingCount != 1 || Pitch == 0 || Width == 0 || Height == 0 || Pitch < Width * 4UL ||
        Packet->Mappings[0].Size < (ULONGLONG)Pitch * Height)
    {
        return STATUS_INVALID_PARAMETER;
    }
    Physical = Packet->Mappings[0].Physical;
    if ((Physical & 3) != 0 || Physical + (ULONGLONG)Pitch * Height > 0x100000000ULL)
        return STATUS_INVALID_ADDRESS;

    /* Only flip to a buffer of exactly the size and pitch the desktop scans out now. */
    if (!(VOP_READ(Context, M450_VOP_WIN0_CTRL0) & M450_VOP_WIN0_EN))
        return STATUS_NOT_SUPPORTED;
    Act = VOP_READ(Context, M450_VOP_WIN0_ACT);
    Vir = VOP_READ(Context, M450_VOP_WIN0_VIR);
    if (((Act & 0x1FFF) + 1) != Width || (((Act >> 16) & 0x1FFF) + 1) != Height || (Vir & 0x3FFF) != Pitch / 4)
        return STATUS_NOT_SUPPORTED;
    if (!Context->FlipActive)
    {
        Context->FlipSavedMst = VOP_READ(Context, M450_VOP_WIN0_MST);
        Context->FlipSavedVir = Vir;
        DPRINT1("MALI-450: scanout flip starts (desktop mst %08lx), %lux%lu pitch %lu\n", Context->FlipSavedMst, Width,
                Height, Pitch);
    }
    VOP_WRITE(Context, M450_VOP_WIN0_MST, (ULONG)Physical);
    VOP_WRITE(Context, M450_VOP_CFG_DONE, 1);
    Context->FlipActive = TRUE;
    Context->FlipOwner = Packet->Owner;
    /* No hold: the system timer is too coarse for a short wait and the rotating buffers do not need one. */
    *WaitForFrame = FALSE;
    return STATUS_SUCCESS;
}

/* Called with FenceLock held. */
static VOID
Mali450ProcessLocked(_Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI450_CONTEXT Context = Device->PlatformContext;
    PMALI450_RING_ENTRY Entry;
    ULONG Index;
    BOOLEAN Failed;
    NTSTATUS Result;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    if (Context == NULL || !Context->HwReady)
        return;

    Mali450AccumulateEvents(Context);
    if (Context->HasRunning)
    {
        Entry = &Context->Ring[Context->Running % MALI450_RING_SIZE];
        if (Entry->Packet.Job.Kind == M450_KIND_FLIP)
        {
            if (KeQueryInterruptTime() - Entry->StartTime >= MALI450_FLIP_WAIT_100NS)
                Mali450FinishRunning(Context, STATUS_SUCCESS);
        }
        else if (M450HwJobFinished(&Context->Hw, &Context->Accumulated, &Failed))
        {
            if (Failed)
            {
                DPRINT1("MALI-450:   page fault addr: gpmmu %08lx ppmmu0 %08lx ppmmu1 %08lx; gp status %08lx\n",
                        M450HwReadRegister(&Context->Hw, M450_GPMMU_BASE + M450_MMU_PAGE_FAULT_ADDR),
                        M450HwReadRegister(&Context->Hw, M450_PPMMU_BASE(0) + M450_MMU_PAGE_FAULT_ADDR),
                        M450HwReadRegister(&Context->Hw, M450_PPMMU_BASE(1) + M450_MMU_PAGE_FAULT_ADDR),
                        M450HwReadRegister(&Context->Hw, M450_GP_BASE + M450_GP_STATUS));
            }
            if (Failed)
                DPRINT1("MALI-450: job FAILED: gp %08lx gpmmu %08lx pp0 %08lx ppmmu0 %08lx pp1 %08lx ppmmu1 %08lx\n",
                        Context->Accumulated.Gp, Context->Accumulated.GpMmu, Context->Accumulated.Pp[0],
                        Context->Accumulated.PpMmu[0], Context->Accumulated.Pp[1], Context->Accumulated.PpMmu[1]);
            Mali450FinishRunning(Context, Failed ? STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE : STATUS_SUCCESS);
            if (Failed)
                Mali450RequestResetLocked(Context);
        }
        else if (KeQueryInterruptTime() - Entry->StartTime > MALI450_JOB_TIMEOUT_100NS)
        {
            DPRINT1("MALI-450: job TIMEOUT: gp %08lx gpmmu %08lx pp0 %08lx ppmmu0 %08lx pp1 %08lx ppmmu1 %08lx\n",
                    Context->Accumulated.Gp, Context->Accumulated.GpMmu, Context->Accumulated.Pp[0],
                    Context->Accumulated.PpMmu[0], Context->Accumulated.Pp[1], Context->Accumulated.PpMmu[1]);
            Mali450FinishRunning(Context, STATUS_IO_TIMEOUT);
            Mali450RequestResetLocked(Context);
        }
    }

    while (Context->Head != Context->Tail)
    {
        Entry = &Context->Ring[Context->Head % MALI450_RING_SIZE];
        if (Entry->State == Mali450EntryQueued && Entry->Nop)
        {
            Entry->State = Mali450EntryDone;
            Entry->Result = STATUS_SUCCESS;
        }
        if (Entry->State != Mali450EntryDone)
            break;
        if (!Mali450Notify(Device, Entry->Fence, Entry->Result))
            return;
        ++Context->Head;
    }

    if (Context->ResetPending || Context->HasRunning)
        return;
    for (Index = Context->Head; Index != Context->Tail; ++Index)
    {
        Entry = &Context->Ring[Index % MALI450_RING_SIZE];
        if (Entry->State != Mali450EntryQueued || Entry->Nop)
            continue;
        if (Context->HwFailed)
        {
            Entry->State = Mali450EntryDone;
            Entry->Result = STATUS_DEVICE_NOT_READY;
            continue;
        }
        if (Entry->Packet.Job.Kind == M450_KIND_FLIP)
        {
            BOOLEAN Wait;

            Result = Mali450StartFlip(Context, &Entry->Packet, &Wait);
            if (!NT_SUCCESS(Result) || !Wait)
            {
                /* A refused or immediate flip needs no hardware: complete it and go on with the next entry. */
                Entry->State = Mali450EntryDone;
                Entry->Result = Result;
                Mali450ProcessLocked(Device);   /* retire it and start whatever follows */
                return;
            }
            Entry->State = Mali450EntryRunning;
            Entry->StartTime = KeQueryInterruptTime();
            Context->Running = Index;
            Context->HasRunning = TRUE;
            {
                LARGE_INTEGER Due;

                Due.QuadPart = -MALI450_FLIP_WAIT_100NS;
                KeSetTimer(&Context->FlipTimer, Due, &Context->FlipDpc);
            }
            break;
        }
        Result = Mali450StartEntry(Context, &Entry->Packet);
        if (NT_SUCCESS(Result))
        {
            Context->RunStartQpc = KeQueryPerformanceCounter(&Context->QpcFreq);
            if (Context->LastEndQpc.QuadPart != 0 &&
                (ULONGLONG)(Context->RunStartQpc.QuadPart - Context->LastEndQpc.QuadPart) < Context->QpcFreq.QuadPart / 20)
            {
                Context->StatGapTicks += (ULONGLONG)(Context->RunStartQpc.QuadPart - Context->LastEndQpc.QuadPart);
                Context->StatGapSamples++;
            }
            Entry->State = Mali450EntryRunning;
            Entry->StartTime = KeQueryInterruptTime();
            Context->Running = Index;
            Context->HasRunning = TRUE;
            break;
        }
        Entry->State = Mali450EntryDone;
        Entry->Result = Result;
        Mali450RequestResetLocked(Context);
        break;
    }
}

static VOID NTAPI
Mali450WatchdogDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PSOFTGPU_DEVICE Device = DeferredContext;
    PMALI450_CONTEXT Context;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    if (Device == NULL)
        return;
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context = Device->PlatformContext;
    if (Context != NULL && Context->HwReady && !Device->Stopped && (Context->HasRunning || Context->Head != Context->Tail))
    {
        if (Context->HasRunning)
            M450HwPollRaw(&Context->Hw);
        Mali450ProcessLocked(Device);
    }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (Device->DxgkInterface.DxgkCbNotifyDpc != NULL)
        Device->DxgkInterface.DxgkCbNotifyDpc(Device->DxgkInterface.DeviceHandle);
}

static VOID
Mali450Release(_In_ PMALI450_CONTEXT Context)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Context->Device != NULL)
    {
        KeCancelTimer(&Context->Watchdog);
        KeCancelTimer(&Context->FlipTimer);
        KeFlushQueuedDpcs();
        if (Context->FlipActive)
        {
            KIRQL OldIrql;

            KeAcquireSpinLock(&Context->Device->FenceLock, &OldIrql);
            Mali450RestoreScanoutLocked(Context);
            KeReleaseSpinLock(&Context->Device->FenceLock, OldIrql);
        }
        KeWaitForSingleObject(&Context->ResetIdle, Executive, KernelMode, FALSE, NULL);
    }
    while (Context->ExtraInterruptCount != 0)
        IoDisconnectInterrupt(Context->ExtraInterrupts[--Context->ExtraInterruptCount]);
    if (Context->Vop != NULL)
        MmUnmapIoSpace(Context->Vop, M450_VOP_LENGTH);
    M450HwStop(&Context->Hw);
    M450PgtDestroy(&Context->Pgt);
    FdtDriverClose(&Context->Tree);
    ExFreePoolWithTag(Context, MALI450_TAG);
}

static ULONG
Mali450CountPp(_In_ PFDT_DRIVER_TREE Tree)
{
    const CHAR *Names;
    ULONG Length = 0;
    ULONG Offset = 0;
    ULONG Mask = 0;

    Names = FdtGetProperty(&Tree->Fdt, Tree->Node, "interrupt-names", &Length);
    if (Names == NULL)
        return MALI450_DEFAULT_PP_COUNT;
    while (Offset < Length)
    {
        ULONG Size = 0;
        ULONG Digit;

        while (Offset + Size < Length && Names[Offset + Size] != '\0')
            ++Size;
        if (Offset + Size >= Length)
            break;
        /* Only "pp<N>" lines are cores; "pp" is the broadcast line and "ppmmu<N>" are MMUs. */
        if (Size == 3 && Names[Offset] == 'p' && Names[Offset + 1] == 'p' &&
            Names[Offset + 2] >= '0' && Names[Offset + 2] <= '9')
        {
            Digit = (ULONG)(Names[Offset + 2] - '0');
            if (Digit < M450_MAX_PP)
                Mask |= 1UL << Digit;
        }
        Offset += Size + 1;
    }
    /* Cores must be contiguous from pp0; anything beyond M450_MAX_PP is unsupported (TODO: PP4-7). */
    Length = 0;
    while ((Mask >> Length) & 1UL)
        ++Length;
    return Length != 0 ? Length : MALI450_DEFAULT_PP_COUNT;
}

/*
 * dxgkrnl connects only the first interrupt of the device (here the GP line). The other lines (gp mmu, pp, pp0,
 * ppmmu0, pp1, ppmmu1) are connected here to the same handler: it reads every block's status and queues the
 * dxgkrnl DPC, so any line is enough to notice a finished job.
 */
static BOOLEAN NTAPI
Mali450ExtraIsr(_In_ PKINTERRUPT Interrupt, _In_ PVOID ServiceContext)
{
    PMALI450_CONTEXT Context = ServiceContext;
    PSOFTGPU_DEVICE Device;

    UNREFERENCED_PARAMETER(Interrupt);
    if (Context == NULL || !Context->HwReady)
        return FALSE;
    Device = Context->Device;
    if (Device == NULL)
        return FALSE;
    InterlockedIncrement(&Context->IsrCalls);
    if (!M450HwInterrupt(&Context->Hw))
        return FALSE;
    InterlockedIncrement(&Context->IsrHandled);
    if (Device->DxgkInterface.DxgkCbQueueDpc != NULL)
        Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
    return TRUE;
}

static VOID
Mali450ConnectExtraInterrupts(
    _Inout_ PMALI450_CONTEXT Context,
    _In_opt_ PCM_RESOURCE_LIST Resources)
{
    PCM_PARTIAL_RESOURCE_LIST List;
    ULONG Index;
    ULONG Seen = 0;

    if (Resources == NULL || Resources->Count == 0)
    {
        DPRINT1("MALI-450: no translated resources for the extra interrupt lines\n");
        return;
    }
    List = &Resources->List[0].PartialResourceList;
    for (Index = 0; Index < List->Count; ++Index)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = &List->PartialDescriptors[Index];
        IO_CONNECT_INTERRUPT_PARAMETERS Params;
        PKINTERRUPT Object = NULL;
        NTSTATUS Status;

        if (Desc->Type != CmResourceTypeInterrupt)
            continue;
        DPRINT1("MALI-450: interrupt #%lu vector %lu irql %lu affinity %Ix%s\n", Seen,
                (ULONG)Desc->u.Interrupt.Vector, (ULONG)Desc->u.Interrupt.Level, (ULONG_PTR)Desc->u.Interrupt.Affinity,
                Seen == 0 ? " (connected by dxgkrnl)" : "");
        if (Seen++ == 0)
            continue;
        if (Context->ExtraInterruptCount >= M450_MAX_IRQS)
            break;

        RtlZeroMemory(&Params, sizeof(Params));
        Params.Version = CONNECT_FULLY_SPECIFIED;
        Params.FullySpecified.PhysicalDeviceObject = NULL;
        Params.FullySpecified.InterruptObject = &Object;
        Params.FullySpecified.ServiceRoutine = Mali450ExtraIsr;
        Params.FullySpecified.ServiceContext = Context;
        Params.FullySpecified.SpinLock = NULL;
        Params.FullySpecified.SynchronizeIrql = (KIRQL)Desc->u.Interrupt.Level;
        Params.FullySpecified.FloatingSave = FALSE;
        Params.FullySpecified.ShareVector = (Desc->ShareDisposition == CmResourceShareShared);
        Params.FullySpecified.Vector = Desc->u.Interrupt.Vector;
        Params.FullySpecified.Irql = (KIRQL)Desc->u.Interrupt.Level;
        Params.FullySpecified.InterruptMode = (Desc->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive;
        Params.FullySpecified.ProcessorEnableMask = Desc->u.Interrupt.Affinity;
        Status = IoConnectInterruptEx(&Params);
        if (NT_SUCCESS(Status))
            Context->ExtraInterrupts[Context->ExtraInterruptCount++] = Object;
        else
            DPRINT1("MALI-450: connecting interrupt #%lu failed 0x%08lx\n", Seen - 1, Status);
    }
    DPRINT1("MALI-450: %lu extra interrupt lines connected\n", Context->ExtraInterruptCount);
}

static VOID NTAPI Mali450HighClockThread(_In_ PVOID Parameter);

static PMALI450_CONTEXT
Mali450CreateContext(_In_ PSOFTGPU_DEVICE Device, _In_ PDEVICE_OBJECT Pdo)
{
    PMALI450_CONTEXT Context;
    PHYSICAL_ADDRESS Base;
    LARGE_INTEGER DueTime;
    PVOID Mapped;
    NTSTATUS Status;

    Context = ExAllocatePoolZero(NonPagedPool, sizeof(*Context), MALI450_TAG);
    if (Context == NULL)
        return NULL;
    Status = FdtDriverOpen(Pdo, &Context->Tree);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Context, MALI450_TAG);
        return NULL;
    }
    Mapped = FdtDriverMapReg(&Context->Tree, Context->Tree.Node, 0, &Context->RegistersBase, &Context->RegistersSize);
    if (Mapped == NULL)
    {
        Mali450Release(Context);
        return NULL;
    }
    Context->Tree.Io->Unmap(Mapped, Context->RegistersSize);

    Context->Device = Device;
    KeInitializeEvent(&Context->ResetIdle, NotificationEvent, TRUE);
    KeInitializeTimerEx(&Context->Watchdog, SynchronizationTimer);
    KeInitializeDpc(&Context->WatchdogDpc, Mali450WatchdogDpc, Device);
    KeInitializeTimer(&Context->FlipTimer);
    KeInitializeDpc(&Context->FlipDpc, Mali450WatchdogDpc, Device);
    {
        PHYSICAL_ADDRESS VopBase;

        VopBase.QuadPart = M450_VOP_BASE;
        Context->Vop = MmMapIoSpace(VopBase, M450_VOP_LENGTH, MmNonCached);
    }

    Context->InitStatus = M450PgtInitialize(&Context->Pgt, M450_PGT_POOL_PAGES);
    if (NT_SUCCESS(Context->InitStatus))
    {
        Base.QuadPart = (LONGLONG)Context->RegistersBase;
        Context->InitStatus = M450HwStart(&Context->Hw, Base, Context->RegistersSize, Mali450CountPp(&Context->Tree));
    }
    Context->HwReady = NT_SUCCESS(Context->InitStatus);
    if (!Context->HwReady)
        DPRINT1("MALI-450: hardware unavailable 0x%08lx, display only\n", Context->InitStatus);
    else
    {
        HANDLE ClockThread;

        if (NT_SUCCESS(PsCreateSystemThread(&ClockThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, Mali450HighClockThread, Device)))
            ZwClose(ClockThread);
    }

    DueTime.QuadPart = -(LONGLONG)MALI450_WATCHDOG_PERIOD_MS * 10000;
    KeSetTimerEx(&Context->Watchdog, DueTime, MALI450_WATCHDOG_PERIOD_MS, &Context->WatchdogDpc);
    return Context;
}

static BOOLEAN
Mali450RangesOverlap(_In_ ULONGLONG A, _In_ ULONGLONG ASize, _In_ ULONGLONG B, _In_ ULONGLONG BSize)
{
    return A < B + BSize && B < A + ASize;
}

static NTSTATUS
Mali450BuildPacket(
    _In_ PSOFTGPU_DEVICE Device,
    _In_ PSOFTGPU_KMD_DEVICE KmdDevice,
    _In_ PMALI450_CONTEXT Context,
    _In_ const DXGKARG_RENDER *Render,
    _Out_ PM450_DMA_PACKET Packet)
{
    const M450_SUBMIT *Submit = Render->pCommand;
    ULONGLONG SlabBase = (ULONGLONG)Device->FrameBufferPhys.QuadPart;
    ULONGLONG SlabEnd;
    ULONGLONG PagesNeeded;
    ULONG Required;
    ULONG Index;
    ULONG Other;

    RtlZeroMemory(Packet, sizeof(*Packet));
    if (Submit->Version != M450_SUBMIT_VERSION || Submit->MappingCount == 0 ||
        Submit->MappingCount > M450_MAX_MAPPINGS)
    {
        return STATUS_INVALID_PARAMETER;
    }
    Required = FIELD_OFFSET(M450_SUBMIT, Mappings) + Submit->MappingCount * sizeof(M450_SUBMIT_MAPPING);
    if (Submit->Size < Required || Submit->Size > Render->CommandLength)
        return STATUS_INVALID_PARAMETER;
    if ((Submit->Job.Kind != M450_KIND_GP && Submit->Job.Kind != M450_KIND_PP && Submit->Job.Kind != M450_KIND_FLIP) ||
        (Submit->Job.Kind == M450_KIND_FLIP &&
         (Submit->MappingCount != 1 || (Submit->Job.Flags & ~(M450_FLIP_FLAG_RESTORE | M450_FLIP_FLAG_OVERLAY)) != 0)) ||
        (Submit->Job.Kind == M450_KIND_PP &&
         (Submit->Job.PpCount == 0 || Submit->Job.PpCount > Context->Hw.PpCount)) ||
        (Submit->Job.Kind == M450_KIND_GP &&
         (Submit->Job.Flags & ~(M450_GP_FLAG_VS | M450_GP_FLAG_PLBU)) != 0))
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Render->pAllocationList == NULL || Render->AllocationListSize == 0)
        return STATUS_INVALID_PARAMETER;
    if (Device->FrameBufferSize > MAXULONGLONG - SlabBase)
        return STATUS_INTEGER_OVERFLOW;
    SlabEnd = SlabBase + Device->FrameBufferSize;

    Packet->Magic = M450_DMA_PACKET_MAGIC;
    Packet->Size = sizeof(*Packet);
    Packet->Owner = (ULONGLONG)(ULONG_PTR)KmdDevice;
    Packet->MappingCount = Submit->MappingCount;
    Packet->Job = Submit->Job;

    for (Index = 0; Index < Submit->MappingCount; ++Index)
    {
        const M450_SUBMIT_MAPPING *Map = &Submit->Mappings[Index];
        const DXGK_ALLOCATIONLIST *Entry;
        PSOFTGPU_OPENALLOC Open;
        ULONGLONG Physical;

        if (Map->AllocationIndex >= Render->AllocationListSize || (Map->Flags & ~M450_MAP_ALL) != 0 ||
            !(Map->Flags & M450_MAP_READ) || Map->Size == 0 ||
            ((Map->GpuVa | Map->Offset | Map->Size) & (M450_PGT_PAGE_SIZE - 1)) != 0 ||
            Map->GpuVa >= M450_GPU_VA_LIMIT || Map->Size > M450_GPU_VA_LIMIT - Map->GpuVa)
        {
            return STATUS_INVALID_PARAMETER;
        }
        Entry = &Render->pAllocationList[Map->AllocationIndex];
        Open = (PSOFTGPU_OPENALLOC)Entry->hDeviceSpecificAllocation;
        if (Open == NULL || Open->Magic != SOFTGPU_OPENALLOC_MAGIC || Open->Device != KmdDevice ||
            Open->Size == 0 || Entry->SegmentId != SOFTGPU_SEGMENT_ID || Entry->PhysicalAddress.QuadPart <= 0)
        {
            return STATUS_INVALID_PARAMETER;
        }
        if ((Map->Flags & M450_MAP_WRITE) && !Entry->WriteOperation)
            return STATUS_INVALID_PARAMETER;
        if (Map->Offset > Open->Size || Map->Size > Open->Size - Map->Offset)
            return STATUS_INVALID_PARAMETER;

        Physical = (ULONGLONG)Entry->PhysicalAddress.QuadPart;
        if (Physical < SlabBase || Physical >= SlabEnd || Open->Size > SlabEnd - Physical)
            return STATUS_INVALID_ADDRESS;
        Physical += Map->Offset;
        if ((Physical & (M450_PGT_PAGE_SIZE - 1)) != 0 || Physical > 0x100000000ULL ||
            Map->Size > 0x100000000ULL - Physical)
        {
            return STATUS_INVALID_PARAMETER;
        }
        for (Other = 0; Other < Index; ++Other)
        {
            if (Mali450RangesOverlap(Map->GpuVa, Map->Size, Submit->Mappings[Other].GpuVa,
                                     Submit->Mappings[Other].Size))
            {
                return STATUS_INVALID_PARAMETER;
            }
        }
        Packet->Mappings[Index].GpuVa = Map->GpuVa;
        Packet->Mappings[Index].Physical = Physical;
        Packet->Mappings[Index].Size = Map->Size;
        Packet->Mappings[Index].Flags = Map->Flags;
    }
    PagesNeeded = M450PgtPagesForMappings(Packet->Mappings, Packet->MappingCount);
    return PagesNeeded <= Context->Pgt.Capacity ? STATUS_SUCCESS : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

/*
 * Crash-loop breaker. The adapter has never started on hardware, and a failure inside the graphics kernel would
 * repeat on every boot. AddDevice marks an attempt in the service key; the mark is cleared only after the system
 * has stayed up for MALI450_ATTEMPT_CLEAR_SECONDS. A mark that is still set on the next boot means the previous
 * attempt crashed or hung, so the driver sets Disabled and refuses the device until someone clears it
 * (reg delete ...\Services\mali_450 /v Disabled).
 */
#define MALI450_ATTEMPT_CLEAR_SECONDS 60

static NTSTATUS
Mali450ServiceKeyOpen(_Out_ PHANDLE Key)
{
    UNICODE_STRING Path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\mali_450");
    OBJECT_ATTRIBUTES Attributes;

    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwOpenKey(Key, KEY_READ | KEY_WRITE, &Attributes);
}

static ULONG
Mali450ReadFlag(_In_ HANDLE Key, _In_z_ PCWSTR Name)
{
    UNICODE_STRING Value;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PVOID)Buffer;
    ULONG Length;

    RtlInitUnicodeString(&Value, Name);
    if (NT_SUCCESS(ZwQueryValueKey(Key, &Value, KeyValuePartialInformation, Info, sizeof(Buffer), &Length)) &&
        Info->Type == REG_DWORD && Info->DataLength == sizeof(ULONG))
    {
        return *(PULONG)Info->Data;
    }
    return 0;
}

static VOID
Mali450WriteFlag(_In_ HANDLE Key, _In_z_ PCWSTR Name, _In_ ULONG Data)
{
    UNICODE_STRING Value;

    RtlInitUnicodeString(&Value, Name);
    ZwSetValueKey(Key, &Value, 0, REG_DWORD, &Data, sizeof(Data));
    ZwFlushKey(Key);
}

static VOID
NTAPI
Mali450AttemptClearThread(_In_ PVOID Context)
{
    LARGE_INTEGER Delay;
    HANDLE Key;

    UNREFERENCED_PARAMETER(Context);
    Delay.QuadPart = -10000000LL * MALI450_ATTEMPT_CLEAR_SECONDS;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    if (NT_SUCCESS(Mali450ServiceKeyOpen(&Key)))
    {
        Mali450WriteFlag(Key, L"StartAttempt", 0);
        ZwClose(Key);
        DPRINT1("MALI-450: survived %d s, attempt flag cleared\n", MALI450_ATTEMPT_CLEAR_SECONDS);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/*
 * GPU clock boost. U-Boot leaves the GPU at 288 MHz (GPLL/2); the Android kernel of this board runs it up to 400 MHz from a
 * 1200 MHz CPLL. Thirty seconds after the adapter started (Wi-Fi and the display are up by then) CPLL is moved from 594
 * to 1188 MHz with every user's rate kept (M450CpllScale) and the GPU is set to CPLL/3 = 396 MHz. For shader-bound
 * scenes this is about +30% (the fixed memory part of a frame does not change).
 *
 * The voltage of this clock is not known on this board, so a hang is possible: ClockAttempt is set before the change
 * and cleared 60 s later; if it is still set on the next boot, that boot died and HighClockOff is set, which keeps the
 * GPU at 288 MHz until the value is deleted (reg delete ...\Services\mali_450 /v HighClockOff). HighClockOff=1 set by
 * hand disables the boost.
 */
static VOID
NTAPI
Mali450HighClockThread(_In_ PVOID Parameter)
{
    PSOFTGPU_DEVICE Device = Parameter;
    LARGE_INTEGER Delay;
    HANDLE Key;
    ULONG Try;
    BOOLEAN Done = FALSE;

    Delay.QuadPart = -10000000LL * 30;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    if (!NT_SUCCESS(Mali450ServiceKeyOpen(&Key)))
        PsTerminateSystemThread(STATUS_SUCCESS);
    if (Mali450ReadFlag(Key, L"HighClockOff") != 0)
    {
        ZwClose(Key);
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    if (Mali450ReadFlag(Key, L"ClockAttempt") != 0)
    {
        DPRINT1("MALI-450: the previous GPU clock boost did not survive; keeping 288 MHz (HighClockOff set)\n");
        Mali450WriteFlag(Key, L"HighClockOff", 1);
        Mali450WriteFlag(Key, L"ClockAttempt", 0);
        ZwClose(Key);
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    Mali450WriteFlag(Key, L"ClockAttempt", 1);

    Delay.QuadPart = -10000000LL;
    for (Try = 0; Try < 60 && !Done; ++Try)
    {
        PMALI450_CONTEXT Context;
        KIRQL OldIrql;

        KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
        Context = Device->PlatformContext;
        if (Context != NULL && Context->HwReady && !Device->Stopped && !Context->HasRunning && Context->Head == Context->Tail)
        {
            ULONG Before, After;
            NTSTATUS Status;

            KeReleaseSpinLock(&Device->FenceLock, OldIrql);
            Status = M450CpllScale(&Context->Hw, &After);
            DPRINT1("MALI-450: CPLL boost status %08lx, CON0 %08lx\n", (ULONG)Status, After);
            KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
            if (NT_SUCCESS(Status) && !Context->HasRunning && Context->Head == Context->Tail)
            {
                Status = M450SetGpuClock(&Context->Hw, 0, 2, &Before, &After);   /* CPLL / 3 */
                DPRINT1("MALI-450: GPU clock %08lx -> %08lx (status %08lx)\n", Before, After, (ULONG)Status);
            }
            KeReleaseSpinLock(&Device->FenceLock, OldIrql);
            Done = TRUE;
            break;
        }
        KeReleaseSpinLock(&Device->FenceLock, OldIrql);
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }

    Delay.QuadPart = -10000000LL * MALI450_ATTEMPT_CLEAR_SECONDS;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    Mali450WriteFlag(Key, L"ClockAttempt", 0);
    ZwClose(Key);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS
SoftGpuPlatformValidatePdo(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    HANDLE Key;
    HANDLE Thread;

    if (PhysicalDeviceObject == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(Mali450ServiceKeyOpen(&Key)))
        return STATUS_SUCCESS;

    if (Mali450ReadFlag(Key, L"Disabled") != 0)
    {
        DPRINT1("MALI-450: disabled by the crash-loop breaker (delete the Disabled value to re-enable)\n");
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (Mali450ReadFlag(Key, L"StartAttempt") != 0)
    {
        DPRINT1("MALI-450: the previous start attempt did not finish; disabling the driver\n");
        Mali450WriteFlag(Key, L"Disabled", 1);
        Mali450WriteFlag(Key, L"StartAttempt", 0);
        ZwClose(Key);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Mali450WriteFlag(Key, L"StartAttempt", 1);
    ZwClose(Key);
    if (NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, Mali450AttemptClearThread, NULL)))
        ZwClose(Thread);
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformQueryStart(
    _In_ PSOFTGPU_DEVICE Device,
    _In_ PDXGK_INTERFACE DxgkInterface,
    _Out_ PSOFTGPU_PLATFORM_CONFIG Config)
{
    DXGK_DISPLAY_INFORMATION PostInfo;
    DXGK_DEVICE_INFO Information;
    PMALI450_CONTEXT Context;
    ULONGLONG PostLength;
    SIZE_T WorkingSetSize;
    NTSTATUS Status;

    if (Device == NULL || DxgkInterface == NULL || Config == NULL ||
        DxgkInterface->DxgkCbGetDeviceInformation == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    RtlZeroMemory(Config, sizeof(*Config));
    Config->Width = SOFTGPU_DEFAULT_WIDTH;
    Config->Height = SOFTGPU_DEFAULT_HEIGHT;
    Config->Format = SOFTGPU_DEFAULT_FORMAT;

#if defined(SOFTGPU_PLATFORM_RENDER_ONLY)
    /* The display adapter owns the firmware framebuffer; this adapter only renders. */
    RtlZeroMemory(&PostInfo, sizeof(PostInfo));
    PostLength = 0;
    Status = STATUS_SUCCESS;
#else
    Status = SoftGpuAcquirePostDisplay(DxgkInterface, &PostInfo, &PostLength);
    if (!NT_SUCCESS(Status))
        return Status;
#endif

    RtlZeroMemory(&Information, sizeof(Information));
    Status = DxgkInterface->DxgkCbGetDeviceInformation(DxgkInterface->DeviceHandle, &Information);
    if (!NT_SUCCESS(Status) || Information.PhysicalDeviceObject == NULL)
        return NT_SUCCESS(Status) ? STATUS_DEVICE_CONFIGURATION_ERROR : Status;

    Context = Device->PlatformContext;
    if (Context == NULL)
    {
        Context = Mali450CreateContext(Device, Information.PhysicalDeviceObject);
        if (Context == NULL)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        Device->PlatformContext = Context;
    }
    if (Context->HwReady && Context->ExtraInterruptCount == 0)
        Mali450ConnectExtraInterrupts(Context, Information.TranslatedResourceList);
    Context->ScreenPitch = 0;
    if (PostInfo.Width != 0)
    {
        Config->Width = PostInfo.Width;
        Config->Height = PostInfo.Height;
        Config->Format = PostInfo.ColorFormat;
        Config->ScanoutPhysicalAddress = PostInfo.PhysicAddress;
        Config->ScanoutPitch = PostInfo.Pitch;
        Config->ScanoutSize = PostLength;
        Context->ScreenPitch = PostInfo.Pitch;
    }
    Status = SoftGpu2dComputeAllocationSlabSize(
        Config->Width, Config->Height, MALI450_SURFACE_COUNT, MAXULONG_PTR, &WorkingSetSize);
    if (!NT_SUCCESS(Status))
        return Status;
    Config->MinimumAllocationSlabSize = min(max(WorkingSetSize, (SIZE_T)MALI450_MIN_SLAB_SIZE),
                                            (SIZE_T)SOFTGPU_MAX_ALLOCATION_SLAB_SIZE);
    return STATUS_SUCCESS;
}

ULONG
SoftGpuPlatformDmaBufferPrivateDataSize(VOID)
{
    return sizeof(M450_DMA_PACKET);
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
    UNREFERENCED_PARAMETER(Device);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformStopScanout(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI450_CONTEXT Context;

    if (Device == NULL || Device->PlatformContext == NULL)
        return STATUS_SUCCESS;
    Context = Device->PlatformContext;
    Device->PlatformContext = NULL;
    Mali450Release(Context);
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
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(PrimaryAddress);
    UNREFERENCED_PARAMETER(Pitch);
    UNREFERENCED_PARAMETER(Width);
    UNREFERENCED_PARAMETER(Height);
    UNREFERENCED_PARAMETER(Visible);
    return STATUS_NOT_SUPPORTED;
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

VOID
SoftGpuPlatformInitializeTiming(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    if (Device != NULL)
        InterlockedExchange(&Device->ScanoutVBlankAvailable, 0);
}

BOOLEAN
SoftGpuPlatformWaitForVerticalBlank(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return FALSE;
}

NTSTATUS
SoftGpuPlatformQueryScanLine(
    _In_ PSOFTGPU_DEVICE Device,
    _Inout_ PDXGKARG_GETSCANLINE GetScanLine)
{
    if (Device == NULL || GetScanLine == NULL || GetScanLine->VidPnTargetId != 0)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformQueryDescriptor(
    _In_ PSOFTGPU_DEVICE Device,
    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    if (Device == NULL || DeviceDescriptor == NULL)
        return STATUS_INVALID_PARAMETER;
    return STATUS_MONITOR_NO_DESCRIPTOR;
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
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(On);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformRender(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ PSOFTGPU_KMD_DEVICE KmdDevice,
    _Inout_ PDXGKARG_RENDER Render)
{
    const M450_SUBMIT *Submit;
    PMALI450_CONTEXT Context;
    NTSTATUS Status;

    if (Device == NULL || KmdDevice == NULL || Render == NULL || Render->pCommand == NULL ||
        Render->CommandLength < FIELD_OFFSET(M450_SUBMIT, Mappings))
    {
        return STATUS_INVALID_PARAMETER;
    }
    Submit = Render->pCommand;
    if (Submit->Magic != M450_SUBMIT_MAGIC)
        return STATUS_NOT_SUPPORTED;
    Context = Device->PlatformContext;
    if (Context == NULL || !Context->HwReady)
        return STATUS_DEVICE_NOT_READY;
    if (Render->pDmaBuffer == NULL || Render->DmaSize < 16 || Render->pDmaBufferPrivateData == NULL ||
        Render->DmaBufferPrivateDataSize < sizeof(M450_DMA_PACKET))
    {
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }

    Status = Mali450BuildPacket(Device, KmdDevice, Context, Render, Render->pDmaBufferPrivateData);
    if (!NT_SUCCESS(Status))
        return Status;
    Render->pDmaBufferPrivateData = (PUCHAR)Render->pDmaBufferPrivateData + sizeof(M450_DMA_PACKET);
    Render->pDmaBuffer = (PUCHAR)Render->pDmaBuffer + 16;
    Render->MultipassOffset = 0;
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformSubmitCommand(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ const DXGKARG_SUBMITCOMMAND *SubmitCommand)
{
    PMALI450_CONTEXT Context;
    PMALI450_RING_ENTRY Entry;
    M450_DMA_PACKET Packet;
    BOOLEAN IsPacket = FALSE;
    BOOLEAN IsNop = FALSE;
    ULONG PrivateStart;
    ULONG PrivateEnd;

    if (Device == NULL || SubmitCommand == NULL)
        return STATUS_INVALID_PARAMETER;
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    Context = Device->PlatformContext;
    if (Context == NULL || !Context->HwReady || SubmitCommand->NodeOrdinal != 0 ||
        SubmitCommand->EngineOrdinal != 0 || SubmitCommand->Flags.NullRendering)
    {
        return STATUS_NOT_SUPPORTED;
    }

    RtlZeroMemory(&Packet, sizeof(Packet));
    PrivateStart = SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset;
    PrivateEnd = SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset;
    if (SubmitCommand->pDmaBufferPrivateData != NULL && PrivateStart <= PrivateEnd &&
        PrivateEnd <= SubmitCommand->DmaBufferPrivateDataSize && sizeof(Packet) <= PrivateEnd - PrivateStart)
    {
        RtlCopyMemory(&Packet, (const UCHAR *)SubmitCommand->pDmaBufferPrivateData + PrivateStart,
                      sizeof(Packet));
        IsPacket = Packet.Magic == M450_DMA_PACKET_MAGIC;
    }

    if (!IsPacket)
    {
        PUCHAR Mapping;
        ULONG Start = SubmitCommand->DmaBufferSubmissionStartOffset;
        ULONG End = SubmitCommand->DmaBufferSubmissionEndOffset;

        if (End < Start || End > SubmitCommand->DmaBufferSize)
            return STATUS_INVALID_PARAMETER;
        Mapping = MmMapIoSpace(SubmitCommand->DmaBufferPhysicalAddress, End, MmCached);
        if (Mapping == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        IsNop = Mali450IsNopStream(Mapping + Start, End - Start);
        MmUnmapIoSpace(Mapping, End);
        if (!IsNop)
            return STATUS_NOT_SUPPORTED;
    }
    else if (Packet.Size != sizeof(Packet) || Packet.MappingCount == 0 || Packet.MappingCount > M450_MAX_MAPPINGS)
    {
        return STATUS_ILLEGAL_INSTRUCTION;
    }

    if (Context->Tail - Context->Head >= MALI450_RING_SIZE)
        return STATUS_DEVICE_BUSY;

    Entry = &Context->Ring[Context->Tail % MALI450_RING_SIZE];
    Entry->Fence = SubmitCommand->SubmissionFenceId;
    Entry->Nop = IsNop;
    Entry->State = Mali450EntryQueued;
    Entry->Result = STATUS_SUCCESS;
    Entry->Packet = Packet;
    ++Context->Tail;
    Device->Engines[SOFTGPU_NODE_3D].CurrentFence = SubmitCommand->SubmissionFenceId;
    Mali450ProcessLocked(Device);
    return STATUS_SUCCESS;
}

BOOLEAN
SoftGpuPlatformInterruptRoutine(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI450_CONTEXT Context;

    if (Device == NULL)
        return FALSE;
    Context = Device->PlatformContext;
    if (Context == NULL || !Context->HwReady)
        return FALSE;
    InterlockedIncrement(&Context->IsrCalls);
    if (!M450HwInterrupt(&Context->Hw))
        return FALSE;
    InterlockedIncrement(&Context->IsrHandled);
    if (Device->DxgkInterface.DxgkCbQueueDpc != NULL)
        Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
    return TRUE;
}

VOID
SoftGpuPlatformDpcRoutine(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI450_CONTEXT Context;
    KIRQL OldIrql;

    if (Device == NULL)
        return;
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context = Device->PlatformContext;
    if (Context != NULL && Context->HwReady && !Device->Stopped)
        {
            InterlockedIncrement(&Context->DpcCalls);
            Mali450ProcessLocked(Device);
        }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (Device->DxgkInterface.DxgkCbNotifyDpc != NULL)
        Device->DxgkInterface.DxgkCbNotifyDpc(Device->DxgkInterface.DeviceHandle);
}

NTSTATUS
SoftGpuPlatformEscape(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ CONST DXGKARG_ESCAPE *Escape)
{
    PSOFTGPU_KMD_DEVICE KmdDevice;
    PMALI450_CONTEXT Context;
    PM450_ESCAPE_INFO Info;

    if (Device != NULL && Escape != NULL && Escape->pPrivateDriverData != NULL &&
        Escape->PrivateDriverDataSize >= sizeof(M450_CLOCK_ESCAPE) && !Escape->Flags.DriverKnownEscape &&
        ((PM450_CLOCK_ESCAPE)Escape->pPrivateDriverData)->Magic == M450_CLOCK_MAGIC)
    {
        PM450_CLOCK_ESCAPE Clock = Escape->pPrivateDriverData;
        KIRQL ClockIrql;
        NTSTATUS ClockStatus;

        Context = Device->PlatformContext;
        if (Context == NULL || !Context->HwReady)
            return STATUS_DEVICE_NOT_READY;
        if (Clock->Reserved[2] == 2)
        {
            /* CPLL 594 -> 1188 MHz (see M450CpllScale); the GPU must be idle, it is not on this PLL anyway. */
            Clock->Status = M450CpllScale(&Context->Hw, &Clock->Before);
            Clock->After = READ_REGISTER_ULONG((PULONG)(Context->Hw.Cru + 0x40));
            DPRINT1("MALI-450: CPLL scale: status %08lx, CPLL CON0 %08lx\n", (ULONG)Clock->Status, Clock->After);
            return STATUS_SUCCESS;
        }
        if (Clock->Reserved[2] == 1)
        {
            KIRQL StatIrql;

            KeAcquireSpinLock(&Device->FenceLock, &StatIrql);
            KeQueryPerformanceCounter(&Context->QpcFreq);
            Clock->Stats[0] = (ULONGLONG)Context->QpcFreq.QuadPart;
            Clock->Stats[1] = Context->StatGpTicks;
            Clock->Stats[2] = Context->StatGpJobs;
            Clock->Stats[3] = Context->StatPpTicks;
            Clock->Stats[4] = Context->StatPpJobs;
            Clock->Stats[5] = Context->StatFlips;
            Clock->Stats[6] = Context->StatGapTicks;
            Clock->Stats[7] = Context->StatGapSamples;
            Context->StatGpTicks = Context->StatGpJobs = Context->StatPpTicks = Context->StatPpJobs = 0;
            Context->StatFlips = Context->StatGapTicks = Context->StatGapSamples = 0;
            KeReleaseSpinLock(&Device->FenceLock, StatIrql);
            Clock->Status = STATUS_SUCCESS;
            return STATUS_SUCCESS;
        }
        if (Clock->Reserved[0] != 0)
        {
            /* Read-only CRU peek: Reserved[0] = offset + 1, the value comes back in Reserved[1]. */
            ULONG Offset = Clock->Reserved[0] - 1;

            if (Clock->Reserved[3] == 2 && (Offset & 3) == 0 && Offset < 0x40)
            {
                /* PWM block peek (PWM0 at +0x00 drives vdd_arm, PWM1 at +0x10 vdd_log); read only. */
                PHYSICAL_ADDRESS PwmBase;
                PUCHAR Pwm;

                PwmBase.QuadPart = 0xFF1B0000ULL;
                Pwm = MmMapIoSpace(PwmBase, 0x40, MmNonCached);
                if (Pwm != NULL)
                {
                    Clock->Reserved[1] = READ_REGISTER_ULONG((PULONG)(Pwm + Offset));
                    MmUnmapIoSpace(Pwm, 0x40);
                    Clock->Status = STATUS_SUCCESS;
                }
                else
                    Clock->Status = STATUS_INSUFFICIENT_RESOURCES;
            }
            else if (Clock->Reserved[3] == 1 && Context->Vop != NULL && (Offset & 3) == 0 && Offset < 0x800)
            {
                Clock->Reserved[1] = READ_REGISTER_ULONG((PULONG)(Context->Vop + Offset));   /* VOP peek */
                Clock->Status = STATUS_SUCCESS;
            }
            else if (Clock->Reserved[3] == 0 && Context->Hw.Cru != NULL && (Offset & 3) == 0 && Offset < 0x400)
            {
                Clock->Reserved[1] = READ_REGISTER_ULONG((PULONG)(Context->Hw.Cru + Offset));
                Clock->Status = STATUS_SUCCESS;
            }
            else
                Clock->Status = STATUS_INVALID_PARAMETER;
            return STATUS_SUCCESS;
        }
        KeAcquireSpinLock(&Device->FenceLock, &ClockIrql);
        if (Context->HasRunning || Context->Head != Context->Tail)
            ClockStatus = STATUS_DEVICE_BUSY;
        else
            ClockStatus = M450SetGpuClock(&Context->Hw, Clock->Mux, Clock->Div, &Clock->Before, &Clock->After);
        KeReleaseSpinLock(&Device->FenceLock, ClockIrql);
        Clock->Status = ClockStatus;
        DPRINT1("MALI-450: GPU clock request mux %lx div %lu: status %08lx, clksel44 %08lx -> %08lx\n", Clock->Mux,
                Clock->Div, (ULONG)ClockStatus, Clock->Before, Clock->After);
        return STATUS_SUCCESS;
    }
    if (Device == NULL || Escape == NULL || Escape->hDevice == NULL || Escape->hContext != NULL ||
        Escape->pPrivateDriverData == NULL || Escape->PrivateDriverDataSize < sizeof(M450_ESCAPE_INFO) ||
        Escape->Flags.DriverKnownEscape)
    {
        return STATUS_NOT_SUPPORTED;
    }
    Info = Escape->pPrivateDriverData;
    if (Info->Magic != M450_ESCAPE_MAGIC)
        return STATUS_NOT_SUPPORTED;
    KmdDevice = (PSOFTGPU_KMD_DEVICE)Escape->hDevice;
    if (KmdDevice->Magic != SOFTGPU_KMD_DEVICE_MAGIC || KmdDevice->Adapter != Device)
        return STATUS_INVALID_PARAMETER;
    Context = Device->PlatformContext;
    if (Context == NULL)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(Info, sizeof(*Info));
    Info->Magic = M450_ESCAPE_MAGIC;
    Info->Size = sizeof(*Info);
    Info->AbiVersion = M450_ESCAPE_ABI_VERSION;
    Info->InitializationStatus = Context->InitStatus;
    if (Context->HwReady)
    {
        Info->Caps = M450_CAP_HARDWARE_READY | M450_CAP_JOB_SUBMIT;
        Info->GpVersion = Context->Hw.GpVersion;
        Info->PpVersion = Context->Hw.PpVersion;
        Info->PpCount = Context->Hw.PpCount;
        Info->L2Size = Context->Hw.L2Size;
    }
    Info->ScreenWidth = Device->Width;
    Info->ScreenHeight = Device->Height;
    Info->ScreenPitch = Context->ScreenPitch;
    return STATUS_SUCCESS;
}

VOID
SoftGpuPlatformDestroyDevice(_Inout_ PSOFTGPU_KMD_DEVICE KmdDevice)
{
    PSOFTGPU_DEVICE Device;
    PMALI450_CONTEXT Context;
    KIRQL OldIrql;

    /* A process that exits while its buffer is on screen must not leave the desktop hidden. */
    if (KmdDevice == NULL || KmdDevice->Adapter == NULL)
        return;
    Device = KmdDevice->Adapter;
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context = Device->PlatformContext;
    if (Context != NULL && Context->FlipActive && Context->FlipOwner == (ULONGLONG)(ULONG_PTR)KmdDevice)
        Mali450RestoreScanoutLocked(Context);
    if (Context != NULL && Context->OverlayActive && Context->OverlayOwner == (ULONGLONG)(ULONG_PTR)KmdDevice)
        Mali450OverlayOffLocked(Context);
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
}

NTSTATUS
SoftGpuPlatformOpenAllocation(
    _Inout_ PSOFTGPU_OPENALLOC OpenAllocation)
{
    if (OpenAllocation == NULL || OpenAllocation->Magic != SOFTGPU_OPENALLOC_MAGIC)
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

VOID
SoftGpuPlatformCloseAllocation(
    _Inout_ PSOFTGPU_OPENALLOC OpenAllocation)
{
    UNREFERENCED_PARAMETER(OpenAllocation);
}
