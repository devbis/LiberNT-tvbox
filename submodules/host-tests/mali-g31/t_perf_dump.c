/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A counter dump completes on an idle GPU, whose interrupt line is not connected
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

#define DUMP_BYTES (4 * 256)

static SOFTGPU_DEVICE Device;
static MALI_CONTEXT Context;
static ULONG MaliJobLogCount;
static ULONG Raw, Pending, Samples, Cleans, Waits;
static BOOLEAN DeadGpu, ResetInWait;
static UCHAR Counters[DUMP_BYTES], Out[DUMP_BYTES];

static VOID MaliProcessCore(PSOFTGPU_DEVICE Device);

VOID MaliHwPerfSample(PMALI_HW Hw, ULONGLONG GpuVa)
{
    HOST_CHECK(GpuVa == MALI_PERF_GPU_VA);
    Samples++;
    if (!DeadGpu)
        Raw |= MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE;
}

VOID MaliHwCleanCaches(PMALI_HW Hw)
{
    Cleans++;
    Raw |= MALI_GPU_IRQ_CLEAN_CACHES_DONE;
    memset(Counters, 0x5A, sizeof(Counters));
}

BOOLEAN MaliHwPollGpu(PMALI_HW Hw)
{
    HOST_CHECK(HostIrql == DISPATCH_LEVEL);
    Pending |= Raw;
    Raw = 0;
    return Pending != 0;
}

ULONG MaliHwTakeGpuEvents(PMALI_HW Hw)
{
    ULONG Events = Pending;

    Pending = 0;
    return Events;
}

ULONG MaliHwTakeJobEvents(PMALI_HW Hw) { return 0; }
ULONG MaliHwTakeMmuEvents(PMALI_HW Hw) { return 0; }
ULONG MaliHwJobStatus(PMALI_HW Hw, ULONG Slot) { return 0; }
VOID MaliHwStopJob(PMALI_HW Hw, ULONG Slot, BOOLEAN Hard) { }
static VOID MaliInvalidateWritten(PMALI_CONTEXT Mali, const MALI_DMA_PACKET *Packet) { }
static NTSTATUS MaliStartEntry(PMALI_CONTEXT Mali, const MALI_DMA_PACKET *Packet) { return STATUS_SUCCESS; }
static BOOLEAN MaliNotify(PSOFTGPU_DEVICE Adapter, ULONG Fence, NTSTATUS Status) { return TRUE; }
static VOID MaliRequestResetLocked(PMALI_CONTEXT Mali) { HOST_CHECK_MSG(FALSE, "the dump reset the GPU"); }

static BOOLEAN APIENTRY QueueDpc(HANDLE Handle)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device.FenceLock, &OldIrql);
    MaliProcessCore(&Device);
    KeReleaseSpinLock(&Device.FenceLock, OldIrql);
    return TRUE;
}

NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    HOST_CHECK(Object == &Context.Perf.Done && HostIrql == PASSIVE_LEVEL && Timeout->QuadPart < 0);
    HOST_CHECK_MSG(++Waits < 100000, "the dump never gives up");
    if (ResetInWait)
    {
        MaliPerfOnReset(&Context.Perf.State);
        KeSetEvent(&Context.Perf.Done, IO_NO_INCREMENT, FALSE);
    }
    if (KeReadStateEvent(&Context.Perf.Done))
        return STATUS_SUCCESS;
    HostSetInterruptTime(HostGetInterruptTime() - Timeout->QuadPart);
    return STATUS_TIMEOUT;
}

#include "mali_perf_dump.h"

static VOID Start(VOID)
{
    RtlZeroMemory(&Device, sizeof(Device));
    RtlZeroMemory(&Context, sizeof(Context));
    RtlZeroMemory(Counters, sizeof(Counters));
    RtlZeroMemory(Out, sizeof(Out));
    KeInitializeSpinLock(&Device.FenceLock);
    KeInitializeEvent(&Context.Perf.Done, NotificationEvent, FALSE);
    Device.PlatformContext = &Context;
    Device.DxgkInterface.DxgkCbQueueDpc = QueueDpc;
    Context.Device = &Device;
    Context.HwReady = TRUE;
    Context.Hw.Info.ShaderPresent = 1;
    Context.Perf.State = MaliPerfIdle;
    Context.Perf.Owner = &Device;
    Context.Perf.Buffer = Counters;
    Context.Perf.Bytes = sizeof(Counters);
    Raw = Pending = Samples = Cleans = Waits = 0;
    DeadGpu = ResetInWait = FALSE;
}

static VOID TestIdleGpu(VOID)
{
    ULONG Written, Round;

    Start();
    for (Round = 1; Round <= 3; ++Round)
    {
        ULONGLONG Begin = HostGetInterruptTime();
        NTSTATUS Status = MaliPerfDump(&Device, &Context, &Device, Out, sizeof(Out), &Written);

        HOST_CHECK_MSG(Status == STATUS_SUCCESS, "dump %u returned 0x%08x", Round, (unsigned)Status);
        HOST_CHECK(Written == DUMP_BYTES && Out[0] == 0x5A && Out[DUMP_BYTES - 1] == 0x5A);
        HOST_CHECK_MSG(HostGetInterruptTime() - Begin < 100000, "the events were found late");
        HOST_CHECK(Samples == Round && Cleans == Round && Context.Perf.State == MaliPerfIdle);
    }
}

static VOID TestNoAnswer(VOID)
{
    ULONGLONG Begin;
    ULONG Written;

    Start();
    DeadGpu = TRUE;
    Begin = HostGetInterruptTime();
    HOST_CHECK(MaliPerfDump(&Device, &Context, &Device, Out, sizeof(Out), &Written) == STATUS_IO_TIMEOUT && Written == 0);
    HOST_CHECK(HostGetInterruptTime() - Begin >= MALI_PERF_WAIT_100NS);
    HOST_CHECK(HostGetInterruptTime() - Begin < 2 * MALI_PERF_WAIT_100NS);
    HOST_CHECK(Context.Perf.State == MaliPerfDead);
}

static VOID TestReset(VOID)
{
    ULONG Written;

    Start();
    ResetInWait = TRUE;
    HOST_CHECK(MaliPerfDump(&Device, &Context, &Device, Out, sizeof(Out), &Written) == STATUS_DEVICE_NOT_READY && Written == 0);
}

int main(void)
{
    TestIdleGpu();
    TestNoAnswer();
    TestReset();
    return HOST_CHECK_DONE();
}
