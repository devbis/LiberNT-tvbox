/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tells memory that the CPU caches from memory that it does not
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MALI_PAR_FAULT          1ull
#define MALI_PAR_ATTR_SHIFT     56
#define MALI_ATTR_NON_CACHEABLE 0x44

/* Reads PAR_EL1 after an address translation. A page whose type is in doubt counts as cached: cleaning it is only slow. */
static inline bool
mali_par_is_cached(uint64_t par)
{
    uint8_t attr = (uint8_t)(par >> MALI_PAR_ATTR_SHIFT);

    if (par & MALI_PAR_FAULT)
        return true;
    return (attr & 0xf0) != 0 && attr != MALI_ATTR_NON_CACHEABLE;
}
