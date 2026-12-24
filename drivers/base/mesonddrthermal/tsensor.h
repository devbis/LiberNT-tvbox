/*
 * PROJECT:     LiberNT Amlogic G12A memory temperature sensor driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Conversion of the sensor codes
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define TSENSOR_CODE_MASK           0xFFFFUL
#define TSENSOR_TRIM_SIGN           (1UL << 15)
#define TSENSOR_TRIM_VALUE          0x7FFFUL
#define TSENSOR_TRIM_CALIBRATED     (0x8CUL << 24)
#define TSENSOR_CALIBRATION_A       9411
#define TSENSOR_CALIBRATION_B       3159
#define TSENSOR_CALIBRATION_M       424
#define TSENSOR_CALIBRATION_N       324
#define TSENSOR_MINIMUM_TENTHS      (-200)
#define TSENSOR_MAXIMUM_TENTHS      1500

/* The result is in tenths of a degree Celsius */
static BOOLEAN
TSensorConvert(
    _In_ ULONG Trim,
    _In_ ULONG Code,
    _Out_ PLONG Tenths)
{
    LONG Offset = (LONG)(Trim & TSENSOR_TRIM_VALUE);
    LONGLONG Value;

    *Tenths = 0;
    Code &= TSENSOR_CODE_MASK;
    if (!(Trim & TSENSOR_TRIM_CALIBRATED) || Code == 0 || Code == TSENSOR_CODE_MASK)
        return FALSE;
    if (Trim & TSENSOR_TRIM_SIGN)
        Offset = -Offset;

    Value = (LONGLONG)Code * TSENSOR_CALIBRATION_M / 100;
    Value = Value * 65536 / (65536 + (LONGLONG)Code * TSENSOR_CALIBRATION_N / 100);
    Value = (Value + Offset) * TSENSOR_CALIBRATION_A / 65536 - TSENSOR_CALIBRATION_B;
    if (Value < TSENSOR_MINIMUM_TENTHS || Value > TSENSOR_MAXIMUM_TENTHS)
        return FALSE;
    *Tenths = (LONG)Value;
    return TRUE;
}
