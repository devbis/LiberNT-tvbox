/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali-G31 hardware 3D platform provider for the software GPU engine
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "softgpu.h"
#include "softgpu_2d_core.h"
#include "mali_hw.h"
#include "mali_sched.h"
#include "mali_pgt.h"
#include "mali_jobmap.h"
#include "mali_gov.h"
#include "mali_perf.h"
#include "mali_cache.h"

#define NDEBUG
#include <debug.h>

C_ASSERT(MALI_GOV_LEVEL_COUNT == MALI_HW_LEVEL_COUNT);

#define MALI_TAG                    'ilaM'
#define MALI_RING_SIZE              16UL
#define MALI_WATCHDOG_PERIOD_MS     100
#define MALI_IDLE_TICKS_TO_POWEROFF 30
#define MALI_JOB_TIMEOUT_100NS      (5ULL * 10000000ULL)
#define MALI_CLEAN_LIMIT            0x1000000ULL
#define MALI_MIN_SLAB_SIZE          (192UL * 1024UL * 1024UL)
#define MALI_WORKING_SURFACE_COUNT  4UL

typedef enum _MALI_ENTRY_STATE
{
    MaliEntryQueued,
    MaliEntryRunning,
    MaliEntryDone
} MALI_ENTRY_STATE;

typedef struct _MALI_RING_ENTRY
{
    ULONG Fence;
    BOOLEAN Nop;
    MALI_ENTRY_STATE State;
    NTSTATUS Result;
    ULONGLONG StartTime;
    MALI_DMA_PACKET Packet;
} MALI_RING_ENTRY, *PMALI_RING_ENTRY;

#define MALI_PERF_WAIT_100NS        (10000000LL)
#define MALI_PERF_POLL_100NS        (10000LL)

typedef struct _MALI_PERF
{
    MALI_PERF_STATE State;
    PVOID Buffer;
    PHYSICAL_ADDRESS Physical;
    ULONG Bytes;
    ULONG SetSel;
    PVOID Owner;
    MALI_PGT Pgt;
    KEVENT Done;
} MALI_PERF;

typedef struct _MALI_CONTEXT
{
    MALI_HW Hw;
    MALI_PGT Pgt[MALI_JOB_SLOT_COUNT];
    MALI_JOBMAP JobMap[MALI_JOB_SLOT_COUNT];
    MALI_PERF Perf;
    PMALI_RING_ENTRY SlotEntry[MALI_JOB_SLOT_COUNT];
    PSOFTGPU_DEVICE Device;
    NTSTATUS InitStatus;
    BOOLEAN HwReady;
    BOOLEAN HwFailed;
    BOOLEAN ResetPending;
    ULONG Head;
    ULONG Tail;
    ULONG NotifiedFaultFence;
    ULONG ScreenPitch;
    ULONG IdleTicks;
    ULONGLONG BusyMark;
    ULONGLONG BusyAccum;
    ULONGLONG WindowStart;
    BOOLEAN BusyNow;
    KTIMER Watchdog;
    KDPC WatchdogDpc;
    WORK_QUEUE_ITEM ResetItem;
    KEVENT ResetIdle;
    MALI_RING_ENTRY Ring[MALI_RING_SIZE];
} MALI_CONTEXT, *PMALI_CONTEXT;

typedef struct _MALI_NOTIFICATION
{
    PSOFTGPU_DEVICE Device;
    ULONG Fence;
    NTSTATUS Status;
} MALI_NOTIFICATION;

static BOOLEAN
MaliIsNopStream(_In_reads_bytes_(Length) const VOID *Buffer, _In_ ULONG Length)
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
MaliNotifySynchronized(_In_ PVOID Parameter)
{
    MALI_NOTIFICATION *Notification = Parameter;
    PSOFTGPU_DEVICE Device = Notification->Device;
    PMALI_CONTEXT Context = Device->PlatformContext;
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
MaliNotify(_Inout_ PSOFTGPU_DEVICE Device, _In_ ULONG Fence, _In_ NTSTATUS Status)
{
    MALI_NOTIFICATION Notification;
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
        Device->DxgkInterface.DeviceHandle, MaliNotifySynchronized, &Notification, 0, &Published);
    return NT_SUCCESS(Status) && Published;
}

static NTSTATUS
MaliRunReset(_Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context = Device->PlatformContext;
    NTSTATUS Status;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Context->ResetPending);
    Status = MaliHwReset(&Context->Hw);
    if (!NT_SUCCESS(Status))
        DPRINT1("MALI-G31: reset failed 0x%08lx\n", Status);

    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context->HwFailed = !NT_SUCCESS(Status);
    MaliPerfOnReset(&Context->Perf.State);
    KeSetEvent(&Context->Perf.Done, IO_NO_INCREMENT, FALSE);
    Context->ResetPending = FALSE;
    KeSetEvent(&Context->ResetIdle, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (Device->DxgkInterface.DxgkCbQueueDpc != NULL)
        Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
    return Status;
}

static VOID NTAPI
MaliResetWorker(_In_ PVOID Parameter)
{
    (VOID)MaliRunReset(Parameter);
}

static VOID
MaliRequestResetLocked(_Inout_ PMALI_CONTEXT Context)
{
    if (Context->ResetPending)
        return;
    Context->ResetPending = TRUE;
    KeClearEvent(&Context->ResetIdle);
    ExInitializeWorkItem(&Context->ResetItem, MaliResetWorker, Context->Device);
    ExQueueWorkItem(&Context->ResetItem, DelayedWorkQueue);
}

/* An interrupt handler may translate an address too, and there is one PAR_EL1 for each processor. */
static BOOLEAN
MaliCpuCaches(_In_ PVOID Va)
{
    ULONGLONG Daif, Par;

    __asm__ volatile("mrs %0, daif\n\tmsr daifset, #2\n\tat s1e1r, %2\n\tisb\n\tmrs %1, par_el1\n\tmsr daif, %0"
                     : "=&r"(Daif), "=&r"(Par) : "r"(Va) : "memory");
    ASSERT((Par & MALI_PAR_FAULT) == 0);
    return mali_par_is_cached(Par);
}

typedef struct _MALI_MAP_WALK
{
    PMALI_PGT Pgt;
    ULONGLONG GpuVa;
    ULONG Flags;
} MALI_MAP_WALK;

/* Maps the pages of one aperture range into the slot's page table, one contiguous run at a time. */
static NTSTATUS
MaliMapAperturePages(
    _In_ PVOID Context,
    _In_ ULONGLONG Offset,
    _In_ PUCHAR SystemVa,
    _In_reads_(Count) const ULONG_PTR *Pfns,
    _In_ ULONG Count)
{
    MALI_MAP_WALK *Walk = Context;
    ULONG First = 0;

    UNREFERENCED_PARAMETER(SystemVa);
    while (First < Count)
    {
        ULONG Last = First + 1;
        NTSTATUS Status;

        while (Last < Count && Pfns[Last] == Pfns[Last - 1] + 1)
            ++Last;
        Status = MaliPgtMap(Walk->Pgt, Walk->GpuVa + Offset + ((ULONGLONG)First << PAGE_SHIFT),
                            (ULONGLONG)Pfns[First] << PAGE_SHIFT, (ULONGLONG)(Last - First) << PAGE_SHIFT, Walk->Flags);
        if (!NT_SUCCESS(Status))
            return Status;
        First = Last;
    }
    return STATUS_SUCCESS;
}

static ULONGLONG
MaliStampMapping(_In_ PVOID Context, _In_ const MALI_DMA_MAPPING *Mapping)
{
    return SoftGpuApertureQueryStamp(Context, Mapping->Physical, Mapping->Size);
}

static NTSTATUS
MaliWriteMapping(_In_ PVOID Context, _Inout_ PMALI_PGT Pgt, _In_ const MALI_DMA_MAPPING *Mapping)
{
    MALI_MAP_WALK Walk = {Pgt, Mapping->GpuVa, Mapping->Flags};

    /* Mapping->Physical is a segment (aperture) address; its pages are scattered in system memory. */
    return SoftGpuApertureEnumeratePages(Context, Mapping->Physical, Mapping->Size, MaliMapAperturePages, &Walk);
}

/* A segment range has one CPU mapping with one memory type. */
static NTSTATUS
MaliCleanPages(
    _In_ PVOID Context,
    _In_ ULONGLONG Offset,
    _In_ PUCHAR SystemVa,
    _In_reads_(Count) const ULONG_PTR *Pfns,
    _In_ ULONG Count)
{
    SIZE_T Bytes = (SIZE_T)Count << PAGE_SHIFT;
    SIZE_T Off;

    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Offset);
    UNREFERENCED_PARAMETER(Pfns);
    if (!MaliCpuCaches(SystemVa))
        return STATUS_SUCCESS;
    for (Off = 0; Off < Bytes; Off += 64)
        __asm__ volatile("dc civac, %0" : : "r"(SystemVa + Off) : "memory");
    return STATUS_SUCCESS;
}

#define MALI_JOB_LOG_LIMIT 16
static ULONG MaliJobLogCount;

static NTSTATUS
MaliStartEntry(_Inout_ PMALI_CONTEXT Context, _In_ const MALI_DMA_PACKET *Packet)
{
    PMALI_PGT Pgt = &Context->Pgt[Packet->JobSlot];
    NTSTATUS Status;
    ULONG Index;
    ULONG Mapped;
    LARGE_INTEGER Freq;
    LONGLONG TMap, TClean, TStart;

    ASSERT(Packet->JobSlot < MALI_JOB_SLOT_COUNT);
    ASSERT(Context->SlotEntry[Packet->JobSlot] == NULL);
    Status = MaliHwPowerOn(&Context->Hw);
    if (!NT_SUCCESS(Status))
        return Status;
    Context->IdleTicks = 0;
    TMap = KeQueryPerformanceCounter(&Freq).QuadPart;
    Status = MaliJobMapUpdate(&Context->JobMap[Packet->JobSlot], Pgt, Packet->Mappings, Packet->MappingCount, MaliStampMapping,
                              MaliWriteMapping, Context->Device, &Mapped);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MALI-G31: job mapping failed 0x%08lx after %lu of %lu\n", Status, Mapped, Packet->MappingCount);
        return Status;
    }
    TClean = KeQueryPerformanceCounter(&Freq).QuadPart;
    for (Index = 0; Index < Packet->MappingCount; ++Index)
    {
        const MALI_DMA_MAPPING *Mapping = &Packet->Mappings[Index];

        if (Mapping->Size > MALI_CLEAN_LIMIT)
            continue;
        Status = SoftGpuApertureEnumeratePages(Context->Device, Mapping->Physical, Mapping->Size, MaliCleanPages, NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    MaliPgtSync(Pgt);
    Status = MaliHwAsProgram(&Context->Hw, Packet->JobSlot, MaliPgtRootPhysical(Pgt));
    if (!NT_SUCCESS(Status))
        return Status;
    TStart = KeQueryPerformanceCounter(&Freq).QuadPart;
    if (MaliJobLogCount < MALI_JOB_LOG_LIMIT)
        DPRINT1("MALI-G31: start phases: map %lu us (%lu of %lu), clean %lu us\n", (ULONG)((TClean - TMap) * 1000000 / Freq.QuadPart), Mapped, Packet->MappingCount,
                (ULONG)((TStart - TClean) * 1000000 / Freq.QuadPart));
    return MaliHwStartJob(&Context->Hw, Packet->JobSlot, Packet->JobSlot, Packet->JobChain);
}

static BOOLEAN
MaliAnyRunning(_In_ const MALI_CONTEXT *Context)
{
    ULONG Slot;

    for (Slot = 0; Slot < MALI_JOB_SLOT_COUNT; ++Slot)
    {
        if (Context->SlotEntry[Slot] != NULL)
            return TRUE;
    }
    return FALSE;
}

/* The GPU wrote behind the CPU caches: drop whatever the CPU fetched from the buffers the job writes. */
static VOID
MaliInvalidateWritten(_In_ PMALI_CONTEXT Context, _In_ const MALI_DMA_PACKET *Packet)
{
    ULONG Index;

    for (Index = 0; Index < Packet->MappingCount; ++Index)
    {
        const MALI_DMA_MAPPING *Mapping = &Packet->Mappings[Index];

        if ((Mapping->Flags & MALI_MAP_WRITE) && Mapping->Size <= MALI_CLEAN_LIMIT)
            (VOID)SoftGpuApertureEnumeratePages(Context->Device, Mapping->Physical, Mapping->Size, MaliCleanPages, NULL);
    }
    __asm__ volatile("dsb sy" : : : "memory");
}

static VOID
MaliFinishEntry(_Inout_ PMALI_CONTEXT Context, _Inout_ PMALI_RING_ENTRY Entry, _In_ NTSTATUS Result)
{
    ASSERT(Entry->State == MaliEntryRunning);
    MaliInvalidateWritten(Context, &Entry->Packet);
    /* The first jobs and every failure are logged: this is the record of what the GPU was asked to run and how it ended. */
    if (MaliJobLogCount < MALI_JOB_LOG_LIMIT || !NT_SUCCESS(Result))
    {
        ++MaliJobLogCount;
        DPRINT1("MALI-G31: job done fence %lu slot %lu result 0x%08lx js_status 0x%08lx %lu ms\n", Entry->Fence,
                (ULONG)Entry->Packet.JobSlot, (ULONG)Result, MaliHwJobStatus(&Context->Hw, Entry->Packet.JobSlot),
                (ULONG)((KeQueryInterruptTime() - Entry->StartTime) / 10000));
    }
    Entry->State = MaliEntryDone;
    Entry->Result = Result;
    Context->SlotEntry[Entry->Packet.JobSlot] = NULL;
}

/* Called with FenceLock held. */
static VOID
MaliProcessCore(_Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context = Device->PlatformContext;
    PMALI_RING_ENTRY Entry;
    ULONGLONG Now;
    ULONG Job;
    ULONG Mmu;
    ULONG Gpu;
    ULONG Slot;
    ULONG Index;
    ULONG Blocked;
    BOOLEAN EarlierBusy;
    NTSTATUS Result;
    MALI_PERF_ACTION PerfAction;
    BOOLEAN Faulted = FALSE;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    if (Context == NULL)
        return;

    Job = MaliHwTakeJobEvents(&Context->Hw);
    Mmu = MaliHwTakeMmuEvents(&Context->Hw);
    Gpu = MaliHwTakeGpuEvents(&Context->Hw);
    Now = KeQueryInterruptTime();

    PerfAction = MaliPerfOnGpuEvents(&Context->Perf.State, Gpu);
    if (PerfAction == MaliPerfActionClean)
        MaliHwCleanCaches(&Context->Hw);
    else if (PerfAction == MaliPerfActionDone)
        KeSetEvent(&Context->Perf.Done, IO_NO_INCREMENT, FALSE);

    for (Slot = 0; Slot < MALI_JOB_SLOT_COUNT; ++Slot)
    {
        Entry = Context->SlotEntry[Slot];
        if (Entry == NULL)
            continue;
        if (Job & MALI_JOB_INT_ERR(Slot))
        {
            MaliFinishEntry(Context, Entry, STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE);
            Faulted = TRUE;
        }
        else if (Mmu & (MALI_MMU_INT_PAGE_FAULT(Slot) | MALI_MMU_INT_BUS_FAULT(Slot)))
        {
            MaliFinishEntry(Context, Entry, STATUS_ACCESS_VIOLATION);
            Faulted = TRUE;
        }
        else if (Job & MALI_JOB_INT_DONE(Slot))
        {
            MaliFinishEntry(Context, Entry, STATUS_SUCCESS);
        }
        else if (Now - Entry->StartTime > MALI_JOB_TIMEOUT_100NS)
        {
            MaliFinishEntry(Context, Entry, STATUS_IO_TIMEOUT);
            Faulted = TRUE;
        }
        if (Entry->State == MaliEntryDone && !NT_SUCCESS(Entry->Result))
            MaliHwStopJob(&Context->Hw, Slot, TRUE);
    }

    if (!Faulted && (Gpu & (MALI_GPU_IRQ_FAULT | MALI_GPU_IRQ_MULTIPLE_FAULT)) && MaliAnyRunning(Context))
        Faulted = TRUE;

    if (Faulted)
    {
        for (Slot = 0; Slot < MALI_JOB_SLOT_COUNT; ++Slot)
        {
            Entry = Context->SlotEntry[Slot];
            if (Entry == NULL)
                continue;
            MaliHwStopJob(&Context->Hw, Slot, TRUE);
            MaliFinishEntry(Context, Entry, STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE);
        }
        MaliRequestResetLocked(Context);
    }

    while (Context->Head != Context->Tail)
    {
        Entry = &Context->Ring[Context->Head % MALI_RING_SIZE];
        if (Entry->State == MaliEntryQueued && Entry->Nop)
        {
            Entry->State = MaliEntryDone;
            Entry->Result = STATUS_SUCCESS;
        }
        if (Entry->State != MaliEntryDone)
            break;
        /*
         * A failed job is only reported once the reset that follows it has stopped the GPU: the scheduler is free to
         * release or reuse the job's buffers as soon as it sees the fault, and a HARD_STOP alone does not prove the
         * GPU has stopped touching them.  The reset worker queues a DPC when it finishes.
         */
        if (!NT_SUCCESS(Entry->Result) && Context->ResetPending)
            break;
        if (!MaliNotify(Device, Entry->Fence, Entry->Result))
            return;
        ++Context->Head;
    }

    if (Context->ResetPending)
        return;

    Blocked = 0;
    EarlierBusy = FALSE;
    for (Index = Context->Head; Index != Context->Tail; ++Index)
    {
        Entry = &Context->Ring[Index % MALI_RING_SIZE];
        if (Entry->State == MaliEntryRunning)
        {
            EarlierBusy = TRUE;
            continue;
        }
        if (!MaliSchedMayStart(EarlierBusy, Entry->State == MaliEntryQueued, Entry->Nop))
            continue;
        Slot = Entry->Packet.JobSlot;
        if (Context->HwFailed)
        {
            Entry->State = MaliEntryDone;
            Entry->Result = STATUS_DEVICE_NOT_READY;
            continue;
        }
        if ((Blocked & (1UL << Slot)) || Context->SlotEntry[Slot] != NULL)
        {
            Blocked |= 1UL << Slot;
            continue;
        }
        Result = MaliStartEntry(Context, &Entry->Packet);
        if (NT_SUCCESS(Result))
        {
            Entry->State = MaliEntryRunning;
            Entry->StartTime = KeQueryInterruptTime();
            if (MaliJobLogCount < MALI_JOB_LOG_LIMIT)
            {
                DPRINT1("MALI-G31: job start fence %lu slot %lu chain 0x%llx, %lu mapping(s)\n", Entry->Fence,
                        (ULONG)Slot, (ULONGLONG)Entry->Packet.JobChain, (ULONG)Entry->Packet.MappingCount);
            }
            Context->SlotEntry[Slot] = Entry;
            EarlierBusy = TRUE;
            continue;
        }
        MaliHwStopJob(&Context->Hw, Slot, TRUE);
        Entry->State = MaliEntryDone;
        Entry->Result = Result;
        if (!MaliAnyRunning(Context))
        {
            MaliRequestResetLocked(Context);
            break;
        }
    }
}

static VOID
MaliPerfFree(_In_opt_ PVOID Buffer, _In_ ULONG Bytes, _Inout_ PMALI_PGT Pgt)
{
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    if (Buffer != NULL)
        MmFreeContiguousMemorySpecifyCache(Buffer, Bytes, MmNonCached);
    MaliPgtDestroy(Pgt);
}

static PVOID
MaliPerfAllocate(_Out_ PMALI_PGT Pgt, _In_ ULONG Bytes, _Out_ PPHYSICAL_ADDRESS Physical)
{
    PHYSICAL_ADDRESS Low;
    PHYSICAL_ADDRESS High;
    PHYSICAL_ADDRESS Boundary;
    PVOID Buffer;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFULL;
    Boundary.QuadPart = 0;
    Buffer = MmAllocateContiguousMemorySpecifyCache(Bytes, Low, High, Boundary, MmNonCached);
    if (Buffer == NULL)
        return NULL;
    RtlZeroMemory(Buffer, Bytes);
    *Physical = MmGetPhysicalAddress(Buffer);
    if (!NT_SUCCESS(MaliPgtInitialize(Pgt, max(4UL, MaliPgtPagesForMapping(MALI_PERF_GPU_VA, Bytes)))))
    {
        MmFreeContiguousMemorySpecifyCache(Buffer, Bytes, MmNonCached);
        return NULL;
    }
    return Buffer;
}

static NTSTATUS
MaliPerfStart(
    _Inout_ PSOFTGPU_DEVICE Device,
    _Inout_ PMALI_CONTEXT Context,
    _In_ PVOID Owner,
    _In_ ULONG SetSel,
    _In_reads_(MALI_PERF_MASK_COUNT) const ULONG *Masks)
{
    MALI_PGT Pgt;
    PHYSICAL_ADDRESS Physical;
    PVOID Buffer;
    ULONG Bytes;
    NTSTATUS Status;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (!Context->HwReady || SetSel > 1 || !(Context->Hw.Info.AsPresent & (1UL << MALI_PERF_AS)))
        return STATUS_NOT_SUPPORTED;
    Bytes = ROUND_TO_PAGES(MaliPerfDumpBytes(Context->Hw.Info.MemFeatures, Context->Hw.Info.ShaderPresent));
    Buffer = MaliPerfAllocate(&Pgt, Bytes, &Physical);
    if (Buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Status = Context->HwFailed || Context->ResetPending ? STATUS_DEVICE_NOT_READY : MaliPerfEnableState(&Context->Perf.State);
    if (NT_SUCCESS(Status))
        Status = MaliPgtMap(&Pgt, MALI_PERF_GPU_VA, Physical.QuadPart, Bytes, MALI_MAP_READ | MALI_MAP_WRITE);
    if (NT_SUCCESS(Status))
        MaliPgtSync(&Pgt);
    if (NT_SUCCESS(Status))
        Status = MaliHwPowerOn(&Context->Hw);
    if (NT_SUCCESS(Status))
        Status = MaliHwAsProgram(&Context->Hw, MALI_PERF_AS, MaliPgtRootPhysical(&Pgt));
    if (NT_SUCCESS(Status))
    {
        MaliHwPerfEnable(&Context->Hw, MALI_PERF_AS, SetSel, Masks);
        Context->Perf.Buffer = Buffer;
        Context->Perf.Physical = Physical;
        Context->Perf.Bytes = Bytes;
        Context->Perf.SetSel = SetSel;
        Context->Perf.Owner = Owner;
        Context->Perf.Pgt = Pgt;
    }
    else if (Context->Perf.State == MaliPerfIdle && Context->Perf.Buffer == NULL)
    {
        Context->Perf.State = MaliPerfOff;
    }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (!NT_SUCCESS(Status))
        MaliPerfFree(Buffer, Bytes, &Pgt);
    return Status;
}

static NTSTATUS
MaliPerfDump(
    _Inout_ PSOFTGPU_DEVICE Device,
    _Inout_ PMALI_CONTEXT Context,
    _In_ PVOID Owner,
    _Out_writes_bytes_(Capacity) PUCHAR Out,
    _In_ ULONG Capacity,
    _Out_ PULONG Written)
{
    LARGE_INTEGER Timeout;
    ULONGLONG Deadline;
    NTSTATUS Status;
    KIRQL OldIrql;
    BOOLEAN Event;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    *Written = 0;
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    if (Context->Perf.State != MaliPerfOff && Context->Perf.Owner != Owner)
        Status = STATUS_ACCESS_DENIED;
    else if (Capacity < MaliPerfDumpBytes(Context->Hw.Info.MemFeatures, Context->Hw.Info.ShaderPresent))
        Status = STATUS_BUFFER_TOO_SMALL;
    else
        Status = MaliPerfRequestSample(&Context->Perf.State);
    if (NT_SUCCESS(Status))
    {
        KeClearEvent(&Context->Perf.Done);
        MaliHwPerfSample(&Context->Hw, MALI_PERF_GPU_VA);
    }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (!NT_SUCCESS(Status))
        return Status;

    Deadline = KeQueryInterruptTime() + MALI_PERF_WAIT_100NS;
    Timeout.QuadPart = -MALI_PERF_POLL_100NS;
    for (;;)
    {
        Status = KeWaitForSingleObject(&Context->Perf.Done, Executive, KernelMode, FALSE, &Timeout);
        if (Status != STATUS_TIMEOUT || KeQueryInterruptTime() >= Deadline)
            break;
        KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
        Event = !Context->ResetPending && MaliHwPollGpu(&Context->Hw);
        KeReleaseSpinLock(&Device->FenceLock, OldIrql);
        if (Event && Device->DxgkInterface.DxgkCbQueueDpc != NULL)
            Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
    }
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    if (Status == STATUS_TIMEOUT)
    {
        if (MaliPerfInFlight(Context->Perf.State))
            Context->Perf.State = MaliPerfDead;
        Status = STATUS_IO_TIMEOUT;
    }
    else if (Context->Perf.State != MaliPerfIdle)
    {
        Status = STATUS_DEVICE_NOT_READY;
    }
    else
    {
        *Written = MaliPerfDumpBytes(Context->Hw.Info.MemFeatures, Context->Hw.Info.ShaderPresent);
        RtlCopyMemory(Out, Context->Perf.Buffer, *Written);
        Status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    return Status;
}

static NTSTATUS
MaliPerfStop(_Inout_ PSOFTGPU_DEVICE Device, _Inout_ PMALI_CONTEXT Context, _In_ PVOID Owner)
{
    MALI_PGT Pgt;
    PVOID Buffer;
    ULONG Bytes;
    NTSTATUS Status;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    if (Context->Perf.State != MaliPerfOff && Context->Perf.Owner != Owner)
        Status = STATUS_ACCESS_DENIED;
    else
        Status = MaliPerfDisableState(&Context->Perf.State);
    if (NT_SUCCESS(Status))
    {
        MaliHwPerfDisable(&Context->Hw);
        MaliHwAsDisable(&Context->Hw, MALI_PERF_AS);
        Buffer = Context->Perf.Buffer;
        Bytes = Context->Perf.Bytes;
        Pgt = Context->Perf.Pgt;
        Context->Perf.Buffer = NULL;
        Context->Perf.Bytes = 0;
        Context->Perf.Owner = NULL;
        RtlZeroMemory(&Context->Perf.Pgt, sizeof(Context->Perf.Pgt));
    }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (NT_SUCCESS(Status))
        MaliPerfFree(Buffer, Bytes, &Pgt);
    return Status;
}

static VOID
MaliAccountBusy(_Inout_ PMALI_CONTEXT Context)
{
    ULONGLONG Now = KeQueryInterruptTime();

    if (Context->BusyNow)
        Context->BusyAccum += Now - Context->BusyMark;
    Context->BusyMark = Now;
    Context->BusyNow = MaliAnyRunning(Context);
}

/* Called with FenceLock held. */
static VOID
MaliProcessLocked(_Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context = Device->PlatformContext;

    if (Context == NULL)
        return;
    MaliAccountBusy(Context);
    MaliProcessCore(Device);
    MaliAccountBusy(Context);
}

static VOID
MaliGovernLocked(_Inout_ PMALI_CONTEXT Context)
{
    ULONGLONG Now;
    ULONGLONG Total;
    BOOLEAN Pending;

    MaliAccountBusy(Context);
    Now = Context->BusyMark;
    Total = Now - Context->WindowStart;
    Pending = Context->BusyNow || Context->ResetPending || Context->Perf.State != MaliPerfOff ||
              Context->Head != Context->Tail;
    MaliHwSetLevel(&Context->Hw, MaliGovPickLevel(Context->BusyAccum, Total, Context->Hw.Level));
    Context->BusyAccum = 0;
    Context->WindowStart = Now;
    if (Pending)
    {
        Context->IdleTicks = 0;
    }
    else if (Context->IdleTicks < MALI_IDLE_TICKS_TO_POWEROFF && ++Context->IdleTicks == MALI_IDLE_TICKS_TO_POWEROFF)
    {
        MaliHwPowerOff(&Context->Hw);
    }
}

static VOID NTAPI
MaliWatchdogDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PSOFTGPU_DEVICE Device = DeferredContext;
    PMALI_CONTEXT Context;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    if (Device == NULL)
        return;
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context = Device->PlatformContext;
    if (Context != NULL && !Device->Stopped && Context->InitStatus == STATUS_SUCCESS)
    {
        MaliGovernLocked(Context);
    }
    if (Context != NULL && !Device->Stopped &&
        (MaliAnyRunning(Context) || Context->Head != Context->Tail || MaliPerfInFlight(Context->Perf.State)))
    {
        if (MaliAnyRunning(Context))
            MaliHwPollRaw(&Context->Hw);
        MaliProcessLocked(Device);
    }
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    if (Device->DxgkInterface.DxgkCbNotifyDpc != NULL)
        Device->DxgkInterface.DxgkCbNotifyDpc(Device->DxgkInterface.DeviceHandle);
}

static VOID
MaliRelease(_In_ PSOFTGPU_DEVICE Device, _In_ PMALI_CONTEXT Context)
{
    ULONG Slot;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    KeCancelTimer(&Context->Watchdog);
    KeFlushQueuedDpcs();
    KeWaitForSingleObject(&Context->ResetIdle, Executive, KernelMode, FALSE, NULL);
    if (Context->Perf.State != MaliPerfOff)
        MaliHwPerfDisable(&Context->Hw);
    MaliPerfFree(Context->Perf.Buffer, Context->Perf.Bytes, &Context->Perf.Pgt);
    MaliHwStop(&Context->Hw);
    for (Slot = 0; Slot < MALI_JOB_SLOT_COUNT; ++Slot)
        MaliPgtDestroy(&Context->Pgt[Slot]);
    ExFreePoolWithTag(Context, MALI_TAG);
    UNREFERENCED_PARAMETER(Device);
}

static PMALI_CONTEXT
MaliCreateContext(_In_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context;
    PHYSICAL_ADDRESS Base;
    LARGE_INTEGER DueTime;
    ULONG Slot;

    Context = ExAllocatePoolZero(NonPagedPool, sizeof(*Context), MALI_TAG);
    if (Context == NULL)
        return NULL;
    Context->Device = Device;
    KeInitializeEvent(&Context->ResetIdle, NotificationEvent, TRUE);
    KeInitializeEvent(&Context->Perf.Done, NotificationEvent, FALSE);
    KeInitializeTimerEx(&Context->Watchdog, SynchronizationTimer);
    KeInitializeDpc(&Context->WatchdogDpc, MaliWatchdogDpc, Device);

    Context->InitStatus = STATUS_SUCCESS;
    for (Slot = 0; Slot < MALI_JOB_SLOT_COUNT && NT_SUCCESS(Context->InitStatus); ++Slot)
        Context->InitStatus = MaliPgtInitialize(&Context->Pgt[Slot], MALI_PGT_POOL_PAGES);
    if (NT_SUCCESS(Context->InitStatus))
    {
        Base.QuadPart = MALI_G31_MMIO_BASE;
        Context->InitStatus = MaliHwStart(&Context->Hw, Base, MALI_G31_MMIO_SIZE);
    }
    Context->HwReady = NT_SUCCESS(Context->InitStatus);
    if (!Context->HwReady)
        DPRINT1("MALI-G31: hardware unavailable 0x%08lx, display only\n", Context->InitStatus);

    DueTime.QuadPart = -(LONGLONG)MALI_WATCHDOG_PERIOD_MS * 10000;
    KeSetTimerEx(&Context->Watchdog, DueTime, MALI_WATCHDOG_PERIOD_MS, &Context->WatchdogDpc);
    return Context;
}

NTSTATUS
SoftGpuPlatformValidatePdo(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    return PhysicalDeviceObject != NULL ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
SoftGpuPlatformQueryStart(
    _In_ PSOFTGPU_DEVICE Device,
    _In_ PDXGK_INTERFACE DxgkInterface,
    _Out_ PSOFTGPU_PLATFORM_CONFIG Config)
{
    PMALI_CONTEXT Context;
    SIZE_T WorkingSetSize;
    NTSTATUS Status;

    if (Device == NULL || DxgkInterface == NULL || Config == NULL)
        return STATUS_INVALID_PARAMETER;
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    RtlZeroMemory(Config, sizeof(*Config));
    Config->Width = SOFTGPU_DEFAULT_WIDTH;
    Config->Height = SOFTGPU_DEFAULT_HEIGHT;
    Config->Format = SOFTGPU_DEFAULT_FORMAT;
    Config->RenderOnly = TRUE;

    Context = Device->PlatformContext;
    if (Context == NULL)
    {
        Context = MaliCreateContext(Device);
        if (Context == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        Device->PlatformContext = Context;
    }
    Context->ScreenPitch = 0;

    Status = SoftGpu2dComputeAllocationSlabSize(
        Config->Width, Config->Height, MALI_WORKING_SURFACE_COUNT, MAXULONG_PTR, &WorkingSetSize);
    if (!NT_SUCCESS(Status))
        return Status;
    Config->MinimumAllocationSlabSize = min(max(WorkingSetSize, (SIZE_T)MALI_MIN_SLAB_SIZE),
                                            (SIZE_T)SOFTGPU_MAX_ALLOCATION_SLAB_SIZE);
    return STATUS_SUCCESS;
}

ULONG
SoftGpuPlatformDmaBufferPrivateDataSize(VOID)
{
    return sizeof(MALI_DMA_PACKET);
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
    PMALI_CONTEXT Context;

    if (Device == NULL || Device->PlatformContext == NULL)
        return STATUS_SUCCESS;
    Context = Device->PlatformContext;
    Device->PlatformContext = NULL;
    MaliRelease(Device, Context);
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
SoftGpuPlatformQueryDescriptor(
    _In_ PSOFTGPU_DEVICE Device,
    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(DeviceDescriptor);
    return STATUS_MONITOR_NO_DESCRIPTOR;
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

static BOOLEAN
MaliRangesOverlap(_In_ ULONGLONG A, _In_ ULONGLONG ASize, _In_ ULONGLONG B, _In_ ULONGLONG BSize)
{
    return A < B + BSize && B < A + ASize;
}

/* A rejected Render leaves no trace otherwise; the UMD only sees an I/O error */
static NTSTATUS
MaliReject(
    _In_ ULONG Line,
    _In_ NTSTATUS Status)
{
    DPRINT1("MALI-G31: Render rejected at platform_mali.c:%lu status 0x%08lx\n", Line, (ULONG)Status);
    return Status;
}

static NTSTATUS
MaliBuildPacket(
    _In_ PSOFTGPU_DEVICE Device,
    _In_ PSOFTGPU_KMD_DEVICE KmdDevice,
    _In_ PMALI_CONTEXT Context,
    _In_ const DXGKARG_RENDER *Render,
    _Out_ PMALI_DMA_PACKET Packet)
{
    const MALI_SUBMIT *Submit = Render->pCommand;
    ULONGLONG SegmentSize = SoftGpuSegmentSize(Device);
    ULONGLONG PagesNeeded = 1;
    BOOLEAN ChainMapped = FALSE;
    ULONG Required;
    ULONG Index;
    ULONG Other;

    RtlZeroMemory(Packet, sizeof(*Packet));
    if (Submit->Version != MALI_SUBMIT_VERSION || Submit->MappingCount == 0 ||
        Submit->MappingCount > MALI_MAX_MAPPINGS || Submit->Flags != 0)
    {
        return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
    }
    Required = FIELD_OFFSET(MALI_SUBMIT, Mappings) + Submit->MappingCount * sizeof(MALI_SUBMIT_MAPPING);
    if (Submit->Size < Required || Submit->Size > Render->CommandLength)
        return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
    if (Submit->JobSlot >= MALI_JOB_SLOT_COUNT || !(Context->Hw.Info.JsPresent & (1UL << Submit->JobSlot)) ||
        !(Context->Hw.Info.AsPresent & (1UL << Submit->JobSlot)) ||
        Submit->JobChain == 0 || Submit->JobChain >= MALI_GPU_VA_LIMIT)
    {
        return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
    }
    if (Render->pAllocationList == NULL || Render->AllocationListSize == 0)
        return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);

    Packet->Magic = MALI_DMA_PACKET_MAGIC;
    Packet->Size = sizeof(*Packet);
    Packet->JobSlot = Submit->JobSlot;
    Packet->MappingCount = Submit->MappingCount;
    Packet->JobChain = Submit->JobChain;

    for (Index = 0; Index < Submit->MappingCount; ++Index)
    {
        const MALI_SUBMIT_MAPPING *Map = &Submit->Mappings[Index];
        const DXGK_ALLOCATIONLIST *Entry;
        PSOFTGPU_OPENALLOC Open;
        ULONGLONG Physical;

        if (Map->AllocationIndex >= Render->AllocationListSize || (Map->Flags & ~MALI_MAP_ALL) != 0 ||
            !(Map->Flags & MALI_MAP_READ) || Map->Size == 0 ||
            ((Map->GpuVa | Map->Offset | Map->Size) & (MALI_PGT_PAGE_SIZE - 1)) != 0 ||
            Map->GpuVa >= MALI_GPU_VA_LIMIT || Map->Size > MALI_GPU_VA_LIMIT - Map->GpuVa)
        {
            return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
        }
        Entry = &Render->pAllocationList[Map->AllocationIndex];
        Open = (PSOFTGPU_OPENALLOC)Entry->hDeviceSpecificAllocation;
        if (Open == NULL || Open->Magic != SOFTGPU_OPENALLOC_MAGIC || Open->Device != KmdDevice ||
            Open->Size == 0 || Entry->SegmentId != SOFTGPU_SEGMENT_ID || Entry->PhysicalAddress.QuadPart <= 0)
        {
            return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
        }
        if ((Map->Flags & MALI_MAP_WRITE) && !Entry->WriteOperation)
            return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
        if (Map->Offset > Open->Size || Map->Size > Open->Size - Map->Offset)
            return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);

        Physical = (ULONGLONG)Entry->PhysicalAddress.QuadPart;
        if (Physical < SOFTGPU_APERTURE_BASE || Physical - SOFTGPU_APERTURE_BASE >= SegmentSize ||
            Open->Size > SegmentSize - (Physical - SOFTGPU_APERTURE_BASE))
        {
            return MaliReject(__LINE__, STATUS_INVALID_ADDRESS);
        }
        Physical += Map->Offset;
        if ((Physical & (MALI_PGT_PAGE_SIZE - 1)) != 0)
            return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);

        for (Other = 0; Other < Index; ++Other)
        {
            if (MaliRangesOverlap(Map->GpuVa, Map->Size, Submit->Mappings[Other].GpuVa,
                                  Submit->Mappings[Other].Size))
            {
                return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
            }
        }
        if (Submit->JobChain >= Map->GpuVa && Submit->JobChain - Map->GpuVa < Map->Size)
            ChainMapped = TRUE;

        Packet->Mappings[Index].GpuVa = Map->GpuVa;
        Packet->Mappings[Index].Physical = Physical;
        Packet->Mappings[Index].Size = Map->Size;
        Packet->Mappings[Index].Flags = Map->Flags;
    }
    PagesNeeded += MaliPgtPagesForMappings(Packet->Mappings, Packet->MappingCount);
    if (PagesNeeded > Context->Pgt[Submit->JobSlot].Capacity)
        return MaliReject(__LINE__, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    return ChainMapped ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
SoftGpuPlatformRender(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ PSOFTGPU_KMD_DEVICE KmdDevice,
    _Inout_ PDXGKARG_RENDER Render)
{
    const MALI_SUBMIT *Submit;
    PMALI_CONTEXT Context;
    NTSTATUS Status;

    if (Device == NULL || KmdDevice == NULL || Render == NULL || Render->pCommand == NULL ||
        Render->CommandLength < FIELD_OFFSET(MALI_SUBMIT, Mappings))
    {
        return MaliReject(__LINE__, STATUS_INVALID_PARAMETER);
    }
    Submit = Render->pCommand;
    if (Submit->Magic != MALI_SUBMIT_MAGIC)
        return MaliReject(__LINE__, STATUS_NOT_SUPPORTED);
    Context = Device->PlatformContext;
    if (Context == NULL || !Context->HwReady)
        return MaliReject(__LINE__, STATUS_DEVICE_NOT_READY);
    if (Render->pDmaBuffer == NULL || Render->DmaSize < 16 || Render->pDmaBufferPrivateData == NULL ||
        Render->DmaBufferPrivateDataSize < sizeof(MALI_DMA_PACKET))
    {
        return MaliReject(__LINE__, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    }

    Status = MaliBuildPacket(Device, KmdDevice, Context, Render, Render->pDmaBufferPrivateData);
    if (!NT_SUCCESS(Status))
        return Status;
    Render->pDmaBufferPrivateData = (PUCHAR)Render->pDmaBufferPrivateData + sizeof(MALI_DMA_PACKET);
    Render->pDmaBuffer = (PUCHAR)Render->pDmaBuffer + 16;
    Render->MultipassOffset = 0;
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformSubmitCommand(
    _Inout_ PSOFTGPU_DEVICE Device,
    _In_ const DXGKARG_SUBMITCOMMAND *SubmitCommand)
{
    PMALI_CONTEXT Context;
    PMALI_RING_ENTRY Entry;
    MALI_DMA_PACKET Packet;
    BOOLEAN IsPacket = FALSE;
    BOOLEAN IsNop = FALSE;
    ULONG PrivateStart;
    ULONG PrivateEnd;

    if (Device == NULL || SubmitCommand == NULL)
        return STATUS_INVALID_PARAMETER;
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    Context = Device->PlatformContext;
    if (Context == NULL || !Context->HwReady || SubmitCommand->NodeOrdinal != 0 ||
        SubmitCommand->EngineOrdinal != 0)
    {
        return STATUS_NOT_SUPPORTED;
    }
    if (SubmitCommand->Flags.NullRendering)
        return STATUS_NOT_SUPPORTED;

    RtlZeroMemory(&Packet, sizeof(Packet));
    PrivateStart = SubmitCommand->DmaBufferPrivateDataSubmissionStartOffset;
    PrivateEnd = SubmitCommand->DmaBufferPrivateDataSubmissionEndOffset;
    if (SubmitCommand->pDmaBufferPrivateData != NULL && PrivateStart <= PrivateEnd &&
        PrivateEnd <= SubmitCommand->DmaBufferPrivateDataSize && sizeof(Packet) <= PrivateEnd - PrivateStart)
    {
        RtlCopyMemory(&Packet, (const UCHAR *)SubmitCommand->pDmaBufferPrivateData + PrivateStart,
                      sizeof(Packet));
        IsPacket = Packet.Magic == MALI_DMA_PACKET_MAGIC;
    }

    if (!IsPacket)
    {
        PUCHAR Mapping;
        ULONG Start = SubmitCommand->DmaBufferSubmissionStartOffset;
        ULONG End = SubmitCommand->DmaBufferSubmissionEndOffset;

        if (End < Start || End > SubmitCommand->DmaBufferSize)
            return STATUS_INVALID_PARAMETER;
        if (MaliSchedIsFenceOnly(Start, End))
        {
            IsNop = TRUE;
        }
        else
        {
            Mapping = MmMapIoSpace(SubmitCommand->DmaBufferPhysicalAddress, End, MmCached);
            if (Mapping == NULL)
                return STATUS_INSUFFICIENT_RESOURCES;
            IsNop = MaliIsNopStream(Mapping + Start, End - Start);
            MmUnmapIoSpace(Mapping, End);
            if (!IsNop)
                return STATUS_NOT_SUPPORTED;
        }
    }
    else if (Packet.Size != sizeof(Packet) || Packet.MappingCount == 0 || Packet.MappingCount > MALI_MAX_MAPPINGS ||
             Packet.JobSlot >= MALI_JOB_SLOT_COUNT || Packet.JobChain == 0)
    {
        return STATUS_ILLEGAL_INSTRUCTION;
    }

    if (Context->Tail - Context->Head >= MALI_RING_SIZE)
        return STATUS_DEVICE_BUSY;

    Entry = &Context->Ring[Context->Tail % MALI_RING_SIZE];
    Entry->Fence = SubmitCommand->SubmissionFenceId;
    Entry->Nop = IsNop;
    Entry->State = MaliEntryQueued;
    Entry->Result = STATUS_SUCCESS;
    Entry->Packet = Packet;
    ++Context->Tail;
    Device->Engines[SOFTGPU_NODE_3D].CurrentFence = SubmitCommand->SubmissionFenceId;
    MaliProcessLocked(Device);
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformResetFromTimeout(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context = Device->PlatformContext;
    ULONG Dropped;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Context == NULL || !Context->HwReady)
        return STATUS_SUCCESS;

    for (;;)
    {
        KeWaitForSingleObject(&Context->ResetIdle, Executive, KernelMode, FALSE, NULL);
        KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
        if (!Context->ResetPending)
            break;
        KeReleaseSpinLock(&Device->FenceLock, OldIrql);
    }
    Context->ResetPending = TRUE;
    KeClearEvent(&Context->ResetIdle);
    Dropped = Context->Tail - Context->Head;
    ASSERT(Dropped <= MALI_RING_SIZE);
    Context->Head = Context->Tail;
    RtlZeroMemory(Context->SlotEntry, sizeof(Context->SlotEntry));
    KeReleaseSpinLock(&Device->FenceLock, OldIrql);

    DPRINT1("MALI-G31: timeout reset drops %lu job(s)\n", Dropped);
    return MaliRunReset(Device);
}

BOOLEAN
SoftGpuPlatformInterruptRoutine(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context;

    if (Device == NULL)
        return FALSE;
    Context = Device->PlatformContext;
    if (Context == NULL || !Context->HwReady)
        return FALSE;
    if (!MaliHwInterrupt(&Context->Hw))
        return FALSE;
    if (Device->DxgkInterface.DxgkCbQueueDpc != NULL)
        Device->DxgkInterface.DxgkCbQueueDpc(Device->DxgkInterface.DeviceHandle);
    return TRUE;
}

VOID
SoftGpuPlatformDpcRoutine(
    _Inout_ PSOFTGPU_DEVICE Device)
{
    PMALI_CONTEXT Context;
    KIRQL OldIrql;

    if (Device == NULL)
        return;
    KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
    Context = Device->PlatformContext;
    if (Context != NULL && Context->HwReady && !Device->Stopped)
        MaliProcessLocked(Device);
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
    PMALI_CONTEXT Context;
    PMALI_ESCAPE_INFO Info;
    PMALI_ESCAPE_PERF Perf;

    if (Device == NULL || Escape == NULL || Escape->hDevice == NULL || Escape->hContext != NULL ||
        Escape->pPrivateDriverData == NULL || Escape->PrivateDriverDataSize < FIELD_OFFSET(MALI_ESCAPE_PERF, Data) ||
        Escape->Flags.DriverKnownEscape)
    {
        return STATUS_NOT_SUPPORTED;
    }
    Info = Escape->pPrivateDriverData;
    if (Info->Magic != MALI_ESCAPE_MAGIC ||
        (Info->Op != MALI_ESCAPE_OP_QUERY_INFO && Info->Op != MALI_ESCAPE_OP_PERF))
    {
        return STATUS_NOT_SUPPORTED;
    }
    KmdDevice = (PSOFTGPU_KMD_DEVICE)Escape->hDevice;
    if (KmdDevice->Magic != SOFTGPU_KMD_DEVICE_MAGIC || KmdDevice->Adapter != Device)
        return STATUS_INVALID_PARAMETER;
    Context = Device->PlatformContext;
    if (Context == NULL)
        return STATUS_DEVICE_NOT_READY;
    if (Info->Op == MALI_ESCAPE_OP_PERF)
    {
        ULONG Capacity = Escape->PrivateDriverDataSize - FIELD_OFFSET(MALI_ESCAPE_PERF, Data);

        Perf = Escape->pPrivateDriverData;
        Perf->DataBytes = 0;
        switch (Perf->Cmd)
        {
            case MALI_PERF_CMD_START:
                {
                    ULONG All[MALI_PERF_MASK_COUNT] = {
                        MALI_PERFCNT_ENABLE_ALL, MALI_PERFCNT_ENABLE_ALL, MALI_PERFCNT_ENABLE_ALL, MALI_PERFCNT_ENABLE_ALL};

                    Perf->Status = MaliPerfStart(
                        Device, Context, KmdDevice, Perf->SetSel, (Perf->Flags & MALI_PERF_FLAG_MASKS) ? Perf->Masks : All);
                }
                break;
            case MALI_PERF_CMD_DUMP:
                Perf->Status = MaliPerfDump(Device, Context, KmdDevice, Perf->Data, Capacity, &Perf->DataBytes);
                break;
            case MALI_PERF_CMD_STOP:
                Perf->Status = MaliPerfStop(Device, Context, KmdDevice);
                break;
            default:
                Perf->Status = STATUS_INVALID_PARAMETER;
                break;
        }
        return STATUS_SUCCESS;
    }
    if (Escape->PrivateDriverDataSize < sizeof(MALI_ESCAPE_INFO))
        return STATUS_NOT_SUPPORTED;

    RtlZeroMemory(Info, sizeof(*Info));
    Info->Magic = MALI_ESCAPE_MAGIC;
    Info->Op = MALI_ESCAPE_OP_QUERY_INFO;
    Info->Size = sizeof(*Info);
    Info->AbiVersion = MALI_ESCAPE_ABI_VERSION;
    Info->InitializationStatus = Context->InitStatus;
    if (Context->HwReady)
    {
        Info->Caps = MALI_CAP_HARDWARE_READY | MALI_CAP_JOB_SUBMIT | MALI_CAP_PER_SUBMIT_MMU;
        if (Context->Hw.Info.AsPresent & (1UL << MALI_PERF_AS))
            Info->Caps |= MALI_CAP_PERFCNT;
        Info->GpuId = Context->Hw.Info.GpuId;
        Info->L2Features = Context->Hw.Info.L2Features;
        Info->CoreFeatures = Context->Hw.Info.CoreFeatures;
        Info->TilerFeatures = Context->Hw.Info.TilerFeatures;
        Info->MemFeatures = Context->Hw.Info.MemFeatures;
        Info->MmuFeatures = Context->Hw.Info.MmuFeatures;
        Info->AsPresent = Context->Hw.Info.AsPresent;
        Info->JsPresent = Context->Hw.Info.JsPresent;
        Info->ThreadMaxThreads = Context->Hw.Info.ThreadMaxThreads;
        Info->ThreadFeatures = Context->Hw.Info.ThreadFeatures;
        Info->ThreadMaxWorkgroup = Context->Hw.Info.ThreadMaxWorkgroup;
        Info->ThreadMaxBarrier = Context->Hw.Info.ThreadMaxBarrier;
        RtlCopyMemory(Info->TextureFeatures, Context->Hw.Info.TextureFeatures, sizeof(Info->TextureFeatures));
        Info->AfbcFeatures = Context->Hw.Info.AfbcFeatures;
        Info->ShaderPresent = Context->Hw.Info.ShaderPresent;
        Info->TilerPresent = Context->Hw.Info.TilerPresent;
        Info->L2Present = Context->Hw.Info.L2Present;
    }
    Info->ScreenWidth = Device->Width;
    Info->ScreenHeight = Device->Height;
    Info->ScreenPitch = Context->ScreenPitch;
    return STATUS_SUCCESS;
}

VOID
SoftGpuPlatformDestroyDevice(_Inout_ PSOFTGPU_KMD_DEVICE KmdDevice)
{
    PSOFTGPU_DEVICE Device = KmdDevice->Adapter;
    PMALI_CONTEXT Context = Device->PlatformContext;
    LARGE_INTEGER Delay;
    ULONG Attempt;
    BOOLEAN Owns;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Context == NULL)
        return;
    Delay.QuadPart = -100000;
    for (Attempt = 0; Attempt < 100; Attempt++)
    {
        KeAcquireSpinLock(&Device->FenceLock, &OldIrql);
        Owns = Context->Perf.State != MaliPerfOff && Context->Perf.Owner == KmdDevice;
        KeReleaseSpinLock(&Device->FenceLock, OldIrql);
        if (!Owns || MaliPerfStop(Device, Context, KmdDevice) != STATUS_DEVICE_BUSY)
            break;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
}
