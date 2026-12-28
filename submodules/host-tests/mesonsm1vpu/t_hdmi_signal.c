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
#define HOST_REGISTER(Offset) ((Offset) / sizeof(ULONG))

typedef struct _MSM1_SOC { ULONG PhyControl; ULONG PhyIdle; } MSM1_SOC;
typedef struct _HDMI_ENV { ULONG Register[2]; ULONG Resets; const MSM1_SOC *Soc; } HDMI_ENV, *PHDMI_ENV;

static VOID HdmiDelayMs(ULONG Milliseconds) { }
static ULONG HhiRead(PHDMI_ENV Env, ULONG Offset) { return Env->Register[HOST_REGISTER(Offset)]; }

static VOID HhiWrite(PHDMI_ENV Env, ULONG Offset, ULONG Value)
{
    if (HOST_REGISTER(Offset) == HHI_HDMI_PHY_CNTL1 && (Value & 0xf) == 0xf)
    {
        HOST_CHECK_MSG(Env->Register[HHI_HDMI_PHY_CNTL0] == LIVE, "the transmitter was reset before it had power");
        Env->Resets++;
    }
    Env->Register[HOST_REGISTER(Offset)] = Value;
}

static VOID HhiUpdate(PHDMI_ENV Env, ULONG Offset, ULONG Mask, ULONG Value)
{
    HhiWrite(Env, Offset, (HhiRead(Env, Offset) & ~Mask) | (Value & Mask));
}

#include "phy_switch.h"

static void SwitchOffAndOn(ULONG Idle)
{
    const MSM1_SOC Soc = { 0, Idle };
    HDMI_ENV Env = { { LIVE, 0x0390000e }, 0, &Soc };
    ULONG Saved = 0;

    HdmiPhySwitch(&Env, &Saved, TRUE);
    HOST_CHECK_MSG(Env.Register[0] == LIVE && Env.Resets == 0, "a running output was disturbed");

    HdmiPhySwitch(&Env, &Saved, FALSE);
    HOST_CHECK_MSG(Env.Register[0] == Idle, "the transmitter idles at %08x, not %08x", Env.Register[0], Idle);
    HdmiPhySwitch(&Env, &Saved, FALSE);
    HOST_CHECK_MSG(Saved == LIVE, "a second power off lost the setting: %08x", Saved);

    HdmiPhySwitch(&Env, &Saved, TRUE);
    HOST_CHECK_MSG(Env.Register[0] == LIVE, "the signal did not come back: %08x", Env.Register[0]);
    HOST_CHECK(Env.Resets == 3 && Env.Register[1] == 0x0390000e && Saved == 0);
}

int main(void)
{
    SwitchOffAndOn(0);
    SwitchOffAndOn(0x000b4242);
    return HOST_CHECK_DONE();
}
