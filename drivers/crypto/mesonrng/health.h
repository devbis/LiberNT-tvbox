/*
 * PROJECT:     LiberNT Amlogic Meson random number generator driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Check that the generator is running
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define MESONRNG_MAXIMUM_REPEATS    2

static BOOLEAN
MesonRngIsHealthy(
    _In_reads_(Count) const ULONG *Words,
    _In_ ULONG Count)
{
    ULONG Index, Repeats = 1;

    for (Index = 1; Index < Count; Index++)
    {
        Repeats = (Words[Index] == Words[Index - 1]) ? Repeats + 1 : 1;
        if (Repeats > MESONRNG_MAXIMUM_REPEATS)
            return FALSE;
    }
    return Count > MESONRNG_MAXIMUM_REPEATS;
}
