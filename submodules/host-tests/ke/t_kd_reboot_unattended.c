/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A stopped machine restarts by itself only when asked to and only when nobody types
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "ntos/kd/kdconsole.c"
#include <hostrt.h>

KDP_DEBUG_MODE KdpDebugMode;
ULONG KdpRebootSeconds;
static LONGLONG Now, KeyAt, RebootAt;
static ULONG Reboots;

LARGE_INTEGER NTAPI KeQueryPerformanceCounter(PLARGE_INTEGER Frequency)
{
    LARGE_INTEGER Value;

    if (Frequency)
        Frequency->QuadPart = 1000;
    Value.QuadPart = Now;
    return Value;
}

CHAR KdbpTryGetCharSerial(ULONG Retry) { return (CHAR)-1; }
CHAR KdpUsbKeyboardTryGetChar(PULONG ScanCode) { *ScanCode = 0; return (CHAR)-1; }

CHAR KdbpTryGetCharKeyboard(PULONG ScanCode, ULONG Retry)
{
    *ScanCode = 0;
    Now += 100;
    if (KeyAt && Now >= KeyAt)
    {
        KeyAt = 0;
        return 'x';
    }
    return (CHAR)-1;
}

VOID __cdecl KdIoPrintf(PCSTR Format, ...) { }

VOID NTAPI HalReturnToFirmware(FIRMWARE_REENTRY Action)
{
    HOST_CHECK(Action == HalRebootRoutine);
    RebootAt = Now;
    Reboots++;
}

static VOID Prompt(ULONG Seconds, LONGLONG Key)
{
    KdpRebootSeconds = Seconds;
    KeyAt = Key;
    Now = RebootAt = 0;
    Reboots = 0;
    KdpRebootIfUnattended();
}

int main(void)
{
    ULONG ScanCode;

    /* Not asked for: the prompt waits for ever, as before */
    Prompt(0, 0);
    HOST_CHECK(!Reboots && !Now);

    Prompt(60, 0);
    HOST_CHECK(Reboots == 1 && RebootAt >= 60000 && RebootAt <= 60200);

    /* The key that keeps the machine is still the first one of the command */
    Prompt(60, 59000);
    HOST_CHECK(!Reboots && Now < 60000);
    HOST_CHECK(KdpReadTermKey(&ScanCode) == 'x');

    /* Somebody is there: the next prompts wait as long as it takes */
    Prompt(60, 0);
    HOST_CHECK(!Reboots && !Now);
    return HOST_CHECK_DONE();
}
