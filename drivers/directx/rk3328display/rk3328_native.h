/*
 * PROJECT:     LiberNT RK3328/RK3318 display miniport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Native HDMI output (PHY, DW-HDMI TX, VOP timing)
 */

#pragma once

typedef struct _RK3328_TIMING
{
    ULONG PixelHz;
    ULONG HActive, HFront, HSync, HBack;
    ULONG VActive, VFront, VSync, VBack;
    BOOLEAN HSyncHigh, VSyncHigh;
} RK3328_TIMING;

ULONG Rk3328NativeModeCount(VOID);
const RK3328_TIMING *Rk3328NativeMode(_In_ ULONG Index);
NTSTATUS Rk3328NativeSetMode(_In_ ULONG Index, _In_ ULONG FramebufferPhys, _In_ ULONG Pitch);
