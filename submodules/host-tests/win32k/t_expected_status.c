/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A lock that finds the GPU busy does not fill the kernel log
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <windef.h>
#include <d3dkmthk.h>
#include <libernt/rddm/rxgkinterface.h>
#include <libernt/rddm/rxgkioctl.h>
#include <hostrt.h>
#include "expected_status_calls.h"
#include "expected_status.h"

int main(void)
{
    HOST_CHECK(WddmBridgeIsExpectedControlStatus(IOCTL_D3DKMT_LOCK, STATUS_GRAPHICS_ALLOCATION_BUSY));
    HOST_CHECK(!WddmBridgeIsExpectedControlStatus(IOCTL_D3DKMT_LOCK, STATUS_INVALID_PARAMETER));
    HOST_CHECK(!WddmBridgeIsExpectedControlStatus(IOCTL_D3DKMT_PRESENT, STATUS_GRAPHICS_ALLOCATION_BUSY));
    return HOST_CHECK_DONE();
}
