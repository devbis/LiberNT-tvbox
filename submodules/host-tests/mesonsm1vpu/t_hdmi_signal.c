/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display power off stops the HDMI signal and power on brings the same one back
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <hostrt.h>

#define HHI_HDMI_PHY_CNTL0 0
#define HHI_HDMI_PHY_CNTL1 1
#define LIVE 0x33eb4242

typedef struct _HDMI_ENV { ULONG Register[2]; ULONG Resets; } HDMI_ENV, *PHDMI_ENV;

static VOID HdmiDelayMs(ULONG Milliseconds) { }
static ULONG HhiRead(PHDMI_ENV Env, ULONG Offset) { return Env->Register[Offset]; }

static VOID HhiWrite(PHDMI_ENV Env, ULONG Offset, ULONG Value)
{
    if (Offset == HHI_HDMI_PHY_CNTL1 && (Value & 0xf) == 0xf)
    {
        HOST_CHECK_MSG(Env->Register[HHI_HDMI_PHY_CNTL0] == LIVE, "the transmitter was reset before it had power");
        Env->Resets++;
    }
    Env->Register[Offset] = Value;
}

static VOID HhiUpdate(PHDMI_ENV Env, ULONG Offset, ULONG Mask, ULONG Value)
{
    HhiWrite(Env, Offset, (HhiRead(Env, Offset) & ~Mask) | (Value & Mask));
}

#include "phy_switch.h"

int main(void)
{
    HDMI_ENV Env = { { LIVE, 0x0390000e } };
    ULONG Saved = 0;

    HdmiPhySwitch(&Env, &Saved, TRUE);
    HOST_CHECK_MSG(Env.Register[0] == LIVE && Env.Resets == 0, "a running output was disturbed");

    HdmiPhySwitch(&Env, &Saved, FALSE);
    HOST_CHECK_MSG(Env.Register[0] == 0, "the signal is still on: %08x", Env.Register[0]);
    HdmiPhySwitch(&Env, &Saved, FALSE);
    HOST_CHECK_MSG(Saved == LIVE, "a second power off lost the setting: %08x", Saved);

    HdmiPhySwitch(&Env, &Saved, TRUE);
    HOST_CHECK_MSG(Env.Register[0] == LIVE, "the signal did not come back: %08x", Env.Register[0]);
    HOST_CHECK(Env.Resets == 3 && Env.Register[1] == 0x0390000e && Saved == 0);
    return HOST_CHECK_DONE();
}
