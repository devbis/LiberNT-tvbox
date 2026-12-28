/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The CPU regulator of the Amlogic S905X3 reaches every voltage of the operating points
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <hostrt.h>

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) (*(PULONG)(Register))
#define WRITE_REGISTER_ULONG(Register, Value) (*(PULONG)(Register) = (Value))

#include "drivers/processor/mesonsm1cpufreq/mesonsm1cpufreq.c"

int
main(void)
{
    static ULONG Registers[PWM_MIN_SIZE / sizeof(ULONG)];
    static CPUFREQ_EXTENSION Freq;
    ULONG Index;

    Freq.Pwm.Base = (PUCHAR)Registers;
    Freq.Pwm.Size = sizeof(Registers);
    Registers[PWM_REG_B / 4] = (15UL << PWM_HIGH_SHIFT) | 15;
    Registers[PWM_MISC_AB / 4] = PWM_MISC_B_EN | PWM_MISC_B_CLK_EN;
    for (Index = CPUFREQ_OPP_COUNT; Index-- > 0;)
    {
        ULONG Wanted = CpuFreqOpps[Index].Microvolts;

        HOST_CHECK_MSG(VoltageSet(&Freq, Wanted), "%u MHz gets no voltage", (unsigned)CpuFreqOpps[Index].Mhz);
        HOST_CHECK_MSG(VoltageGet(&Freq) >= Wanted, "%u MHz at %u uV", (unsigned)CpuFreqOpps[Index].Mhz,
                       (unsigned)VoltageGet(&Freq));
    }
    HOST_CHECK_MSG(VoltageSet(&Freq, 770000), "the regulator stays at the highest voltage");
    return HOST_CHECK_DONE();
}
