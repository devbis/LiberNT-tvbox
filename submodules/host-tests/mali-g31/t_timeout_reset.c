/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A timeout reset stops the GPU, forgets its jobs and lets the next job run
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "softgpu.h"
#include "mali_hw.h"
#include "mali_sched.h"
#include "mali_pgt.h"
#include "mali_jobmap.h"
#include "mali_perf.h"
#include <hostrt.h>

#define DPRINT1(...) ((void)0)
#define MALI_JOB_LOG_LIMIT 0

#include "mali_ring.h"

static SOFTGPU_DEVICE Device;
static MALI_CONTEXT Context;
static ULONG MaliJobLogCount;
static ULONG Resets, Started, StartedFence, Notified, Dpcs;
static NTSTATUS ResetStatus;
static BOOLEAN ResetAgain;

static VOID RequestReset(VOID);

NTSTATUS MaliHwReset(PMALI_HW Hw)
{
    HOST_CHECK(HostIrql == PASSIVE_LEVEL);
    HOST_CHECK_MSG(Context.ResetPending, "nothing keeps a job from starting during the reset");
    Resets++;
    return ResetStatus;
}

ULONG MaliHwTakeJobEvents(PMALI_HW Hw) { return 0; }
ULONG MaliHwTakeMmuEvents(PMALI_HW Hw) { return 0; }
ULONG MaliHwTakeGpuEvents(PMALI_HW Hw) { return 0; }
ULONG MaliHwJobStatus(PMALI_HW Hw, ULONG Slot) { return 0; }
VOID MaliHwCleanCaches(PMALI_HW Hw) { }
VOID MaliHwStopJob(PMALI_HW Hw, ULONG Slot, BOOLEAN Hard) { }

static VOID MaliInvalidateWritten(PMALI_CONTEXT Mali, const MALI_DMA_PACKET *Packet) { }

static NTSTATUS MaliStartEntry(PMALI_CONTEXT Mali, const MALI_DMA_PACKET *Packet)
{
    Started++;
    StartedFence = (ULONG)Packet->JobChain;
    return STATUS_SUCCESS;
}

static BOOLEAN MaliNotify(PSOFTGPU_DEVICE Adapter, ULONG Fence, NTSTATUS Status)
{
    Notified++;
    return TRUE;
}

static BOOLEAN APIENTRY QueueDpc(HANDLE Handle) { Dpcs++; return TRUE; }

NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    HOST_CHECK(Object == &Context.ResetIdle && HostIrql == PASSIVE_LEVEL);
    HostRunWorkItems();
    HOST_CHECK_MSG(KeReadStateEvent(&Context.ResetIdle), "waited for a reset that nobody runs");
    if (ResetAgain)
    {
        ResetAgain = FALSE;
        RequestReset();
    }
    return STATUS_SUCCESS;
}

#include "mali_reset.h"

static VOID RequestReset(VOID)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device.FenceLock, &OldIrql);
    MaliRequestResetLocked(&Context);
    KeReleaseSpinLock(&Device.FenceLock, OldIrql);
}

static VOID Process(VOID)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device.FenceLock, &OldIrql);
    MaliProcessCore(&Device);
    KeReleaseSpinLock(&Device.FenceLock, OldIrql);
}

static VOID Submit(ULONG Fence)
{
    PMALI_RING_ENTRY Entry = &Context.Ring[Context.Tail++ % MALI_RING_SIZE];

    RtlZeroMemory(Entry, sizeof(*Entry));
    Entry->Fence = Fence;
    Entry->Packet.JobChain = Fence;
    Process();
}

static VOID Start(VOID)
{
    RtlZeroMemory(&Device, sizeof(Device));
    RtlZeroMemory(&Context, sizeof(Context));
    KeInitializeSpinLock(&Device.FenceLock);
    KeInitializeEvent(&Context.ResetIdle, NotificationEvent, TRUE);
    KeInitializeEvent(&Context.Perf.Done, NotificationEvent, FALSE);
    Device.PlatformContext = &Context;
    Device.DxgkInterface.DxgkCbQueueDpc = QueueDpc;
    Context.Device = &Device;
    Context.HwReady = TRUE;
    Resets = Started = StartedFence = Notified = Dpcs = 0;
    ResetStatus = STATUS_SUCCESS;
}

static VOID TestHungJob(VOID)
{
    Start();
    Submit(1);
    Submit(2);
    HOST_CHECK(Started == 1 && StartedFence == 1);

    HOST_CHECK(SoftGpuPlatformResetFromTimeout(&Device) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Resets == 1, "the GPU was reset %u times", Resets);
    HOST_CHECK(!Context.ResetPending && !Context.HwFailed && KeReadStateEvent(&Context.ResetIdle));
    HOST_CHECK_MSG(Dpcs == 1, "work submitted meanwhile waits for the watchdog");

    HostSetInterruptTime(HostGetInterruptTime() + 2 * MALI_JOB_TIMEOUT_100NS);
    Process();
    HOST_CHECK_MSG(Started == 1 && Notified == 0, "a job from before the reset is still alive");

    Submit(3);
    HOST_CHECK_MSG(Started == 2 && StartedFence == 3, "the job after the reset did not start");
}

static VOID TestResetUnderWay(VOID)
{
    Start();
    Submit(1);
    RequestReset();
    HOST_CHECK(SoftGpuPlatformResetFromTimeout(&Device) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Resets == 2 && HostQueuedWorkItems() == 0, "the driver's own reset was not waited for");
    Submit(2);
    HOST_CHECK(StartedFence == 2 && Notified == 0);

    Start();
    ResetAgain = TRUE;
    HOST_CHECK(SoftGpuPlatformResetFromTimeout(&Device) == STATUS_SUCCESS);
    HOST_CHECK_MSG(Resets == 2 && HostQueuedWorkItems() == 0, "a reset requested after the wait runs at the same time");
}

static VOID TestFailure(VOID)
{
    Start();
    Submit(1);
    ResetStatus = STATUS_IO_TIMEOUT;
    HOST_CHECK_MSG(SoftGpuPlatformResetFromTimeout(&Device) == STATUS_IO_TIMEOUT, "a GPU that may still run was reported as stopped");
    HOST_CHECK(Context.HwFailed);
    Submit(2);
    HOST_CHECK_MSG(Started == 1, "a job was started on a GPU that did not come back");
}

static VOID TestNoHardware(VOID)
{
    Start();
    Context.HwReady = FALSE;
    HOST_CHECK(SoftGpuPlatformResetFromTimeout(&Device) == STATUS_SUCCESS && Resets == 0);
    Device.PlatformContext = NULL;
    HOST_CHECK(SoftGpuPlatformResetFromTimeout(&Device) == STATUS_SUCCESS && Resets == 0);
}

int main(void)
{
    TestHungJob();
    TestResetUnderWay();
    TestFailure();
    TestNoHardware();
    return HOST_CHECK_DONE();
}
