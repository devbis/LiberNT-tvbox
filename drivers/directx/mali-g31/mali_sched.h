/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Ordering and fence-only rules of the submission ring
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#ifndef MALI_SCHED_BOOL
#define MALI_SCHED_BOOL int
#endif

static inline MALI_SCHED_BOOL
MaliSchedMayStart(MALI_SCHED_BOOL EarlierBusy, MALI_SCHED_BOOL Queued, MALI_SCHED_BOOL Nop)
{
    return Queued && !Nop && !EarlierBusy;
}

static inline MALI_SCHED_BOOL
MaliSchedIsFenceOnly(unsigned long Start, unsigned long End)
{
    return End == Start;
}
