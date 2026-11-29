/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Utilization based clock level selection
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>

#define MALI_GOV_LEVEL_COUNT        7
#define MALI_GOV_UP_THRESHOLD       45
#define MALI_GOV_TARGET_UTIL        40

/* Level frequencies in kHz, matching the OPP table of mali_hw.c */
static const ULONG MaliGovFreqKhz[MALI_GOV_LEVEL_COUNT] = {
    125000, 250000, 285714, 400000, 500000, 666667, 800000
};

/* A busy window at or above the up threshold jumps to the top level, otherwise the lowest level that keeps the target utilization is used */
static inline ULONG
MaliGovPickLevel(_In_ ULONGLONG Busy, _In_ ULONGLONG Total, _In_ ULONG Current)
{
    ULONGLONG Util;
    ULONGLONG Needed;
    ULONG Level;

    ASSERT(Current < MALI_GOV_LEVEL_COUNT);
    if (Total == 0)
        return Current;
    if (Busy > Total)
        Busy = Total;
    Util = Busy * 100 / Total;
    if (Util >= MALI_GOV_UP_THRESHOLD)
        return MALI_GOV_LEVEL_COUNT - 1;
    Needed = (ULONGLONG)MaliGovFreqKhz[Current] * Util / MALI_GOV_TARGET_UTIL;
    for (Level = 0; Level < MALI_GOV_LEVEL_COUNT - 1; ++Level)
    {
        if (MaliGovFreqKhz[Level] >= Needed)
            break;
    }
    return Level;
}
