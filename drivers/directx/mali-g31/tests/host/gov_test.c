/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the utilization based clock governor
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include "mali_gov.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void)
{
    CHECK(MaliGovPickLevel(0, 100, 6) == 0);
    CHECK(MaliGovPickLevel(45, 100, 0) == 6);
    CHECK(MaliGovPickLevel(100, 100, 3) == 6);
    CHECK(MaliGovPickLevel(500, 100, 3) == 6);
    CHECK(MaliGovPickLevel(44, 100, 6) == 6);
    CHECK(MaliGovPickLevel(20, 100, 6) == 3);
    CHECK(MaliGovPickLevel(10, 100, 6) == 1);
    CHECK(MaliGovPickLevel(5, 100, 4) == 0);
    CHECK(MaliGovPickLevel(1, 0, 4) == 4);
    if (failures == 0)
        printf("gov_test ok\n");
    return failures != 0;
}
