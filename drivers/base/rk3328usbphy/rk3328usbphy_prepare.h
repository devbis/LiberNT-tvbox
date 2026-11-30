/*
 * PROJECT: LiberNT RK3328/RK3318 USB host preparation
 * LICENSE: GPL-3.0-or-later
 */

#pragma once

#include <ntddk.h>

NTSTATUS
Rk3328UsbPhyPrepare(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject);
