/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A screen that is plugged in or powered on is reported and wakes the display, one that leaves does not
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <hostrt.h>

#define MSM1_HPD_POLL_MS 1000
#define MSM1_EDID_MAX_SIZE 256
#define SOFTGPU_CHILD_UID 1

typedef struct _DXGK_CHILD_STATUS
{
    enum { StatusUninitialized, StatusConnection } Type;
    ULONG ChildUid;
    struct { BOOLEAN Connected; } HotPlug;
} DXGK_CHILD_STATUS;

typedef struct _HOST_DEVICE { UCHAR Edid[MSM1_EDID_MAX_SIZE]; ULONG EdidLength; } HOST_DEVICE;

typedef struct _MSM1_CONTEXT
{
    ULONG Tree;
    KEVENT HpdStop, HpdExited;
    HOST_DEVICE *Device;
    HANDLE DxgkDeviceHandle;
    NTSTATUS (*IndicateChildStatus)(HANDLE Handle, DXGK_CHILD_STATUS *Child);
} MSM1_CONTEXT, *PMSM1_CONTEXT;

static const CHAR *Line;
static ULONG Polls, Reports, Wakes;
static BOOLEAN Exited;

static BOOLEAN Msm1HdmiSinkPresent(PULONG Tree) { return Line[Polls] == '1'; }

static NTSTATUS Msm1HdmiReadEdid(PULONG Tree, PUCHAR Edid, PULONG Length)
{
    Edid[0] = 0x5a;
    *Length = 128;
    return STATUS_SUCCESS;
}

static NTSTATUS HostWait(VOID) { return Line[++Polls] == 0 ? STATUS_SUCCESS : STATUS_TIMEOUT; }

static NTSTATUS HostIndicate(HANDLE Handle, DXGK_CHILD_STATUS *Child)
{
    HOST_CHECK(Child->Type == StatusConnection && Child->ChildUid == SOFTGPU_CHILD_UID && Child->HotPlug.Connected);
    Reports++;
    return STATUS_SUCCESS;
}

static VOID HostSystemState(EXECUTION_STATE Flags)
{
    HOST_CHECK_MSG(Flags == ES_DISPLAY_REQUIRED, "asks for the display only");
    HOST_CHECK_MSG(Reports == Wakes + 1, "the screen is reported before the display wakes");
    Wakes++;
}

#undef KeWaitForSingleObject
#undef KeSetEvent
#undef PsTerminateSystemThread
#undef PoSetSystemState
#undef DbgPrintEx
#define KeWaitForSingleObject(Object, Reason, Mode, Alertable, Timeout) ((VOID)(Timeout), HostWait())
#define KeSetEvent(Event, Increment, Wait) (Exited = TRUE)
#define PsTerminateSystemThread(Status) ((VOID)0)
#define PoSetSystemState(Flags) HostSystemState(Flags)
#define DbgPrintEx(...) ((VOID)0)

#include "hotplug_thread.h"

static VOID
Watch(const CHAR *HotPlugLine, ULONG Arrivals)
{
    static HOST_DEVICE Device;
    MSM1_CONTEXT Context = { 0 };

    RtlZeroMemory(&Device, sizeof(Device));
    Context.Device = &Device;
    Context.IndicateChildStatus = HostIndicate;
    Line = HotPlugLine;
    Polls = Reports = Wakes = 0;
    Exited = FALSE;
    Msm1HpdThread(&Context);
    HOST_CHECK_MSG(Reports == Arrivals, "each arrival is reported once");
    HOST_CHECK_MSG(Wakes == Arrivals, "each arrival wakes the display, nothing else does");
    HOST_CHECK(Device.EdidLength == (Arrivals ? 128 : 0));
    HOST_CHECK(Exited);
}

int
main(void)
{
    Watch("0000", 0);
    Watch("1111", 0);
    Watch("1100", 0);
    Watch("0011", 1);
    Watch("110011", 1);
    Watch("01010", 2);
    return HOST_CHECK_DONE();
}
