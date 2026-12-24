/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Codes of the G12A temperature sensor become degrees, and invalid ones are refused
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <hostrt.h>
#include "tsensor.h"

#define CALIBRATED 0x84000000UL

static VOID Check(ULONG Trim, ULONG Code, LONG Expected)
{
    LONG Tenths;

    HOST_CHECK(TSensorConvert(Trim, Code, &Tenths));
    HOST_CHECK_MSG(Tenths == Expected, "code %u: %d, expected %d", (unsigned)Code, (int)Tenths, (int)Expected);
}

int main(void)
{
    LONG Tenths;

    Check(CALIBRATED, 6500, -164);
    Check(CALIBRATED, 7000, 7);
    Check(CALIBRATED, 8000, 331);
    Check(CALIBRATED | 0x0064, 7000, 21);
    Check(CALIBRATED | 0x8064, 7000, -8);
    HOST_CHECK(!TSensorConvert(0x00000064, 7000, &Tenths));
    HOST_CHECK(!TSensorConvert(CALIBRATED, 0, &Tenths));
    HOST_CHECK(!TSensorConvert(CALIBRATED, 0xFFFF, &Tenths));
    HOST_CHECK(!TSensorConvert(CALIBRATED, 1000, &Tenths));
    HOST_CHECK(!TSensorConvert(CALIBRATED, 20000, &Tenths));
    return HOST_CHECK_DONE();
}
