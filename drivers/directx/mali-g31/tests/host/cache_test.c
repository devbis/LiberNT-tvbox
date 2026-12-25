/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host test for the memory types that need cache cleaning around a job
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include "mali_cache.h"

static int failures;

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
#define PAR(attr) (((uint64_t)(attr) << 56) | 0x12345000ull | (3ull << 7))

int
main(void)
{
    CHECK(mali_par_is_cached(PAR(0xff)));
    CHECK(mali_par_is_cached(PAR(0xbb)));
    CHECK(mali_par_is_cached(PAR(0x4f)));
    CHECK(mali_par_is_cached(PAR(0xf4)));
    CHECK(!mali_par_is_cached(PAR(0x44)));
    CHECK(!mali_par_is_cached(PAR(0x00)));
    CHECK(!mali_par_is_cached(PAR(0x04)));
    CHECK(!mali_par_is_cached(PAR(0x0c)));
    CHECK(mali_par_is_cached(1));
    CHECK(mali_par_is_cached(PAR(0x44) | 1));
    printf("cache_test: %s\n", failures ? "FAILED" : "OK");
    return failures != 0;
}
