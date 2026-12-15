/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test of the submission ordering rules and the Amlogic power quirk values
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include "mali_sched.h"

#define MALI_GPU_PWR_KEY 0x050
#define MALI_GPU_PWR_KEY_UNLOCK 0x2968A819
#define MALI_GPU_PWR_OVERRIDE1 0x058
#define MALI_GPU_PWR_OVERRIDE1_AMLOGIC (0xFFFUL | (0x20UL << 16))

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

int main(void)
{
    CHECK(!MaliSchedMayStart(1, 1, 0));
    CHECK(MaliSchedMayStart(0, 1, 0));
    CHECK(!MaliSchedMayStart(0, 0, 0));
    CHECK(!MaliSchedMayStart(0, 1, 1));

    CHECK(MaliSchedIsFenceOnly(0, 0));
    CHECK(MaliSchedIsFenceOnly(64, 64));
    CHECK(!MaliSchedIsFenceOnly(0, 16));

    CHECK(MALI_GPU_PWR_OVERRIDE1_AMLOGIC == 0x200FFFUL);
    CHECK(MALI_GPU_PWR_KEY_UNLOCK == 0x2968A819UL);
    CHECK(MALI_GPU_PWR_KEY == 0x50 && MALI_GPU_PWR_OVERRIDE1 == 0x58);

    if (failures)
        return 1;
    printf("sched_test: ok\n");
    return 0;
}
