/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the perf counter dump layout and state machine
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include "mali_perf.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void)
{
    MALI_PERF_STATE State = MaliPerfOff;

    CHECK(MaliPerfBlockCount(0, 0x1) == 4);
    CHECK(MaliPerfBlockCount(0, 0x3) == 5);
    CHECK(MaliPerfBlockCount(0x100, 0x5) == 7);
    CHECK(MaliPerfDumpBytes(0, 0x3) == 5 * 256);

    CHECK(MaliPerfRequestSample(&State) == STATUS_INVALID_DEVICE_STATE);
    CHECK(MaliPerfDisableState(&State) == STATUS_INVALID_DEVICE_STATE);
    CHECK(MaliPerfEnableState(&State) == STATUS_SUCCESS);
    CHECK(MaliPerfEnableState(&State) == STATUS_DEVICE_BUSY);
    CHECK(MaliPerfOnGpuEvents(&State, MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE) == MaliPerfActionNone);

    CHECK(MaliPerfRequestSample(&State) == STATUS_SUCCESS);
    CHECK(MaliPerfRequestSample(&State) == STATUS_DEVICE_BUSY);
    CHECK(MaliPerfDisableState(&State) == STATUS_DEVICE_BUSY);
    CHECK(MaliPerfOnGpuEvents(&State, MALI_GPU_IRQ_CLEAN_CACHES_DONE) == MaliPerfActionNone);
    CHECK(State == MaliPerfSampling);
    CHECK(MaliPerfOnGpuEvents(&State, MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE) == MaliPerfActionClean);
    CHECK(State == MaliPerfCleaning);
    CHECK(MaliPerfOnGpuEvents(&State, MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE) == MaliPerfActionNone);
    CHECK(MaliPerfOnGpuEvents(&State, MALI_GPU_IRQ_CLEAN_CACHES_DONE) == MaliPerfActionDone);
    CHECK(State == MaliPerfIdle);

    CHECK(MaliPerfRequestSample(&State) == STATUS_SUCCESS);
    MaliPerfOnReset(&State);
    CHECK(State == MaliPerfDead);
    CHECK(MaliPerfOnGpuEvents(&State, MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE) == MaliPerfActionNone);
    CHECK(MaliPerfRequestSample(&State) == STATUS_DEVICE_NOT_READY);
    CHECK(MaliPerfDisableState(&State) == STATUS_SUCCESS);
    CHECK(State == MaliPerfOff);
    MaliPerfOnReset(&State);
    CHECK(State == MaliPerfOff);

    if (failures == 0)
        printf("perf_test ok\n");
    return failures != 0;
}
