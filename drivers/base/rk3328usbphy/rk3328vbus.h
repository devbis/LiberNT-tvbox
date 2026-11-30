/*
 * PROJECT:     LiberNT RK3328 USB host power helper
 * LICENSE:     GPL-3.0-or-later
 */

#pragma once

#include <libernt/drivers/fdtdrv.h>

NTSTATUS
Rk3328EnableH96UsbVbus(
    _Inout_ PFDT_DRIVER_TREE Tree);
