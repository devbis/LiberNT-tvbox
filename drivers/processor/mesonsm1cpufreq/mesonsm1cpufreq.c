/*
 * PROJECT:     LiberNT Amlogic S905X3 (SM1) CPU frequency driver
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Runtime CPU frequency scaling for the kernel processor power manager
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * The four Cortex-A55 cores share one clock (cpu_clk) and one supply (VDDCPU,
 * a PWM regulator driven by PWM_AO_D). The driver registers each processor
 * with the kernel PPM as a processor with discrete performance states and
 * applies the state the PPM asks for:
 *
 *   raising:  VDDCPU up, wait, then clock up
 *   lowering: clock down, then VDDCPU down
 *
 * Operating points at or above 1200 MHz come from sys_pll. The 1000 MHz point
 * is the dynamic path (fclk_div2, undivided), which is also the parking clock:
 * sys_pll is only reprogrammed while the CPU runs from that path. Register
 * layouts and the operating points follow the techniques of the Linux
 * Amlogic clock, PWM and thermal drivers and the Vontar X3 device tree.
 *
 * The driver takes over only a CPU that U-Boot left on the dynamic path at
 * 1000 MHz or on sys_pll at one of its operating points, with a running PWM
 * regulator and a calibrated temperature sensor; otherwise it refuses to
 * start and changes nothing.
 *
 * Thermal protection: the CPU temperature sensor is polled every 250 ms.
 * Trips follow the board device tree (passive 85 C, hot 95 C) plus a driver
 * trip at 105 C below the critical 110 C:
 *   >= 85 C: at most 1608 MHz;  >= 95 C: 1200 MHz;  >= 105 C: 1000 MHz
 * with 2 C hysteresis. The cap is enforced by this driver itself and is also
 * reported to the PPM as a performance constraint. A sensor that stops
 * answering drops the CPU to the slowest state.
 *
 * Not built by default; enable with -DMESON_SM1_CPUFREQ_SUPPORT=ON.
 */

#include <ntddk.h>
#include <ntpoapi.h>
#include <poclass.h>
#include <pepfx.h>
#include <drivers/ppmproc.h>
#include <libernt/drivers/fdtdrv.h>

#define LOG(...) DbgPrintEx(101, 0, "MESONSM1CPUFREQ: " __VA_ARGS__)

#define CPUFREQ_MAX_PROCESSORS  4

#define HHI_SYS_CPU_CLK_CNTL0   0x19c
#define HHI_SYS_CPU_CLK_CNTL6   0x220
#define HHI_FIX_PLL_CNTL0       0x2a0
#define HHI_FIX_PLL_CNTL1       0x2a4
#define HHI_SYS_PLL_CNTL0       0x2f4
#define HHI_TS_CLK_CNTL         0x190
#define HHI_MIN_SIZE            (HHI_SYS_PLL_CNTL0 + sizeof(ULONG))

#define PLL_M_SHIFT             0
#define PLL_M_MASK              0xffUL
#define PLL_N_SHIFT             10
#define PLL_N_MASK              0x1fUL
#define PLL_OD_SHIFT            16
#define PLL_OD_MASK             0x7UL
#define PLL_EN                  (1UL << 28)
#define PLL_RESET               (1UL << 29)
#define PLL_LOCK                (1UL << 31)
#define PLL_M_MIN               128
#define PLL_M_MAX               250
#define FCLK_DIV2_GATE          (1UL << 24)
#define XTAL_HZ                 24000000ULL

#define CPU_CLK_DYN0_SEL_SHIFT  0
#define CPU_CLK_DYN0_DIV_SHIFT  4
#define CPU_CLK_DYN0_POSTMUX    (1UL << 2)
#define CPU_CLK_DYN_SEL         (1UL << 10)
#define CPU_CLK_FINAL_SEL       (1UL << 11)
#define CPU_CLK_DYN1_SEL_SHIFT  16
#define CPU_CLK_DYN1_POSTMUX    (1UL << 18)
#define CPU_CLK_DYN1_DIV_SHIFT  20
#define CPU_CLK_SEL_FCLK_DIV2   1UL
#define CPU_CLK_DYN_FIELD_MASK  0x3UL
#define CPU_CLK_DIV_MASK        0x3fUL
#define CPU_CLK_CORE_SYNC_MASK  (7UL << 24)

#define TS_CLK_ENABLE           (1UL << 8)
#define CLOCK_SWITCH_SETTLE_US  100
#define PLL_LOCK_TIMEOUT_US     2000

#define PWM_BASE_PHYS           0xff802000ULL
#define PWM_REG_B               0x04
#define PWM_MISC_AB             0x08
#define PWM_HIGH_SHIFT          16
#define PWM_COUNT_MASK          0xffffUL
#define PWM_MISC_B_EN           (1UL << 1)
#define PWM_MISC_B_CLK_EN       (1UL << 23)
#define PWM_MISC_B_CONSTANT     (1UL << 29)
#define PWM_MIN_SIZE            (PWM_MISC_AB + sizeof(ULONG))

#define VDDCPU_MIN_UV           720000UL
#define VDDCPU_MAX_UV           1022000UL
#define VDDCPU_TOLERANCE_UV     25000UL
#define VDDCPU_SETTLE_US        500

#define SEC_AO_PHYS             0xff800140ULL
#define SEC_AO_CPU_TRIM         0x128
#define TSENSOR_PHYS            0xff634800ULL
#define TSENSOR_CFG_REG1        0x04
#define TSENSOR_STAT0           0x40
#define TSENSOR_CFG_ENABLE      ((1UL << 5) | (1UL << 10) | (1UL << 9) | (1UL << 3) | 3UL)
#define TSENSOR_READ_MASK       0xffffUL
#define TSENSOR_TRIM_SIGN       (1UL << 15)
#define TSENSOR_TRIM_VALUE      0x7fffUL
#define TSENSOR_TRIM_VERSION_SHIFT 24
#define TSENSOR_TRIM_VALID_MASK 0x8cUL
#define TSENSOR_CALIB_A         9411
#define TSENSOR_CALIB_B         3159
#define TSENSOR_CALIB_M         424
#define TSENSOR_CALIB_N         324
#define TSENSOR_VALID_MIN_MC    (-20000)
#define TSENSOR_VALID_MAX_MC    150000

#define THERMAL_POLL_MS         250
#define THERMAL_HYSTERESIS_MC   2000
#define THERMAL_TRIP1_MC        85000
#define THERMAL_TRIP2_MC        95000
#define THERMAL_TRIP3_MC        105000
#define THERMAL_MAX_BAD_READS   3

typedef struct _CPUFREQ_OPP
{
    ULONG Mhz;
    ULONG Microvolts;
    ULONG PllM;
    ULONG PllOd;
} CPUFREQ_OPP;

static const CPUFREQ_OPP CpuFreqOpps[] =
{
    { 2100, 1022000, 175, 1 },
    { 2016, 1000000, 168, 1 },
    { 1908,  950000, 159, 1 },
    { 1800,  900000, 150, 1 },
    { 1704,  850000, 142, 1 },
    { 1608,  810000, 134, 1 },
    { 1500,  800000, 250, 2 },
    { 1404,  790000, 234, 2 },
    { 1200,  780000, 200, 2 },
    { 1000,  770000,   0, 0 },
};
#define CPUFREQ_OPP_COUNT   RTL_NUMBER_OF(CpuFreqOpps)
#define CPUFREQ_PARK_STATE  (CPUFREQ_OPP_COUNT - 1)
#define THERMAL_CAP1_STATE  5
#define THERMAL_CAP2_STATE  8
#define THERMAL_CAP3_STATE  9

C_ASSERT(THERMAL_CAP3_STATE == CPUFREQ_OPP_COUNT - 1);

typedef struct _CPUFREQ_PROCESSOR
{
    PROCESSOR_NUMBER Number;
    BOOLEAN Registered;
} CPUFREQ_PROCESSOR;

typedef struct _CPUFREQ_MAPPING
{
    FDT_DRIVER_TREE Tree;
    BOOLEAN Open;
    PUCHAR Base;
    ULONG Size;
} CPUFREQ_MAPPING;

typedef struct _CPUFREQ_EXTENSION
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT PhysicalDevice;
    CPUFREQ_MAPPING Hhi;
    CPUFREQ_MAPPING Pwm;
    CPUFREQ_MAPPING SecAo;
    CPUFREQ_MAPPING Sensor;
    LONG TrimInfo;
    KTIMER ThermalTimer;
    KDPC ThermalDpc;
    PIO_WORKITEM ConstraintsWorkItem;
    volatile LONG ConstraintsPending;
    volatile LONG ThermalCap;
    volatile LONG Millidegrees;
    ULONG BadReads;
    BOOLEAN TimerActive;
    KSPIN_LOCK Lock;
    ULONG CurrentState;
    ULONG LoggedTransitions;
    ULONG ProcessorCount;
    CPUFREQ_PROCESSOR Processors[CPUFREQ_MAX_PROCESSORS];
    BOOLEAN Started;
} CPUFREQ_EXTENSION, *PCPUFREQ_EXTENSION;

static PCPUFREQ_EXTENSION CpuFreq;

DRIVER_INITIALIZE DriverEntry;

static ULONG
RegRead(_In_ const CPUFREQ_MAPPING *Map, _In_ ULONG Offset)
{
    ASSERT(Map->Base != NULL);
    ASSERT(Offset + sizeof(ULONG) <= Map->Size);
    return READ_REGISTER_ULONG((PULONG)(Map->Base + Offset));
}

static VOID
RegWrite(_In_ const CPUFREQ_MAPPING *Map, _In_ ULONG Offset, _In_ ULONG Value)
{
    ASSERT(Map->Base != NULL);
    ASSERT(Offset + sizeof(ULONG) <= Map->Size);
    WRITE_REGISTER_ULONG((PULONG)(Map->Base + Offset), Value);
    KeMemoryBarrier();
}

static VOID
RegUpdate(_In_ const CPUFREQ_MAPPING *Map, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Value)
{
    RegWrite(Map, Offset, (RegRead(Map, Offset) & ~Mask) | (Value & Mask));
}

static VOID
MappingRelease(_Inout_ CPUFREQ_MAPPING *Map)
{
    if (Map->Open)
    {
        if (Map->Base)
            Map->Tree.Io->Unmap(Map->Base, Map->Size);
        FdtDriverClose(&Map->Tree);
    }
    RtlZeroMemory(Map, sizeof(*Map));
}

static BOOLEAN
FixedPllReady(_In_ PCPUFREQ_EXTENSION Extension)
{
    return (RegRead(&Extension->Hhi, HHI_FIX_PLL_CNTL0) & (PLL_EN | PLL_LOCK)) == (PLL_EN | PLL_LOCK) &&
           (RegRead(&Extension->Hhi, HHI_FIX_PLL_CNTL1) & FCLK_DIV2_GATE) != 0;
}

static BOOLEAN
PwmRunning(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Misc = RegRead(&Extension->Pwm, PWM_MISC_AB);
    ULONG Value = RegRead(&Extension->Pwm, PWM_REG_B);

    return (Misc & (PWM_MISC_B_EN | PWM_MISC_B_CLK_EN)) == (PWM_MISC_B_EN | PWM_MISC_B_CLK_EN) &&
           !(Misc & PWM_MISC_B_CONSTANT) &&
           (Value & PWM_COUNT_MASK) != 0 && (Value >> PWM_HIGH_SHIFT) != 0;
}

static ULONG
VoltageGet(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Value, High, Low;

    if (!PwmRunning(Extension))
        return 0;
    Value = RegRead(&Extension->Pwm, PWM_REG_B);
    High = Value >> PWM_HIGH_SHIFT;
    Low = Value & PWM_COUNT_MASK;
    return VDDCPU_MAX_UV - (ULONG)(((ULONGLONG)(VDDCPU_MAX_UV - VDDCPU_MIN_UV) * High) / (High + Low));
}

static BOOLEAN
VoltageSet(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Microvolts)
{
    ULONG Value, Total, High;

    if (Microvolts < VDDCPU_MIN_UV || Microvolts > VDDCPU_MAX_UV || !PwmRunning(Extension))
        return FALSE;
    Value = RegRead(&Extension->Pwm, PWM_REG_B);
    Total = (Value >> PWM_HIGH_SHIFT) + (Value & PWM_COUNT_MASK);
    High = (ULONG)(((ULONGLONG)Total * (VDDCPU_MAX_UV - Microvolts)) / (VDDCPU_MAX_UV - VDDCPU_MIN_UV));
    if (High == 0 || High >= Total)
        return FALSE;
    ASSERT(High < Total && Total <= 0xffff * 2);
    RegWrite(&Extension->Pwm, PWM_REG_B, (High << PWM_HIGH_SHIFT) | (Total - High));
    return TRUE;
}

static ULONG
SysPllMhz(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Value = RegRead(&Extension->Hhi, HHI_SYS_PLL_CNTL0);
    ULONG M = (Value >> PLL_M_SHIFT) & PLL_M_MASK;
    ULONG N = (Value >> PLL_N_SHIFT) & PLL_N_MASK;
    ULONG Od = (Value >> PLL_OD_SHIFT) & PLL_OD_MASK;
    ULONGLONG Rate;

    if (!(Value & PLL_EN) || (Value & PLL_RESET) || !(Value & PLL_LOCK) ||
        M < PLL_M_MIN || M > PLL_M_MAX || N == 0)
        return 0;
    Rate = (XTAL_HZ * M / N) >> Od;
    return (ULONG)((Rate + 500000) / 1000000);
}

static ULONG
FrequencyCurrentMhz(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Cntl = RegRead(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0);
    ULONG Sel, Div;
    BOOLEAN PostDiv;

    if (RegRead(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL6) & CPU_CLK_CORE_SYNC_MASK)
        return 0;
    if (Cntl & CPU_CLK_FINAL_SEL)
        return SysPllMhz(Extension);

    if (Cntl & CPU_CLK_DYN_SEL)
    {
        Sel = (Cntl >> CPU_CLK_DYN1_SEL_SHIFT) & CPU_CLK_DYN_FIELD_MASK;
        Div = (Cntl >> CPU_CLK_DYN1_DIV_SHIFT) & CPU_CLK_DIV_MASK;
        PostDiv = (Cntl & CPU_CLK_DYN1_POSTMUX) != 0;
    }
    else
    {
        Sel = (Cntl >> CPU_CLK_DYN0_SEL_SHIFT) & CPU_CLK_DYN_FIELD_MASK;
        Div = (Cntl >> CPU_CLK_DYN0_DIV_SHIFT) & CPU_CLK_DIV_MASK;
        PostDiv = (Cntl & CPU_CLK_DYN0_POSTMUX) != 0;
    }
    if (Sel != CPU_CLK_SEL_FCLK_DIV2 || (PostDiv && Div != 0) || !FixedPllReady(Extension))
        return 0;
    return 1000;
}

static VOID
ClockSwitchSettle(VOID)
{
    KeStallExecutionProcessor(CLOCK_SWITCH_SETTLE_US);
}

static BOOLEAN
ParkOnDynamicPath(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Cntl = RegRead(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0);

    if (!(Cntl & CPU_CLK_FINAL_SEL))
        return TRUE;
    if (!FixedPllReady(Extension))
        return FALSE;

    Cntl &= ~((CPU_CLK_DYN_FIELD_MASK << CPU_CLK_DYN1_SEL_SHIFT) | CPU_CLK_DYN1_POSTMUX);
    Cntl |= CPU_CLK_SEL_FCLK_DIV2 << CPU_CLK_DYN1_SEL_SHIFT;
    RegWrite(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0, Cntl);
    ClockSwitchSettle();
    RegWrite(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0, Cntl | CPU_CLK_DYN_SEL);
    ClockSwitchSettle();
    RegWrite(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0, (Cntl | CPU_CLK_DYN_SEL) & ~CPU_CLK_FINAL_SEL);
    ClockSwitchSettle();
    return TRUE;
}

static BOOLEAN
SysPllProgram(_In_ PCPUFREQ_EXTENSION Extension, _In_ const CPUFREQ_OPP *Opp)
{
    ULONG Value = RegRead(&Extension->Hhi, HHI_SYS_PLL_CNTL0);
    ULONG Mask = (PLL_M_MASK << PLL_M_SHIFT) | (PLL_N_MASK << PLL_N_SHIFT) | (PLL_OD_MASK << PLL_OD_SHIFT);
    ULONG Waited;

    ASSERT(Opp->PllM >= PLL_M_MIN && Opp->PllM <= PLL_M_MAX);
    ASSERT(!(RegRead(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0) & CPU_CLK_FINAL_SEL));

    RegWrite(&Extension->Hhi, HHI_SYS_PLL_CNTL0, (Value | PLL_RESET) & ~PLL_EN);
    Value = (RegRead(&Extension->Hhi, HHI_SYS_PLL_CNTL0) & ~Mask) |
            (Opp->PllM << PLL_M_SHIFT) | (1UL << PLL_N_SHIFT) | (Opp->PllOd << PLL_OD_SHIFT);
    RegWrite(&Extension->Hhi, HHI_SYS_PLL_CNTL0, Value);
    RegWrite(&Extension->Hhi, HHI_SYS_PLL_CNTL0, Value | PLL_RESET | PLL_EN);
    RegWrite(&Extension->Hhi, HHI_SYS_PLL_CNTL0, (Value | PLL_EN) & ~PLL_RESET);

    for (Waited = 0; Waited < PLL_LOCK_TIMEOUT_US; ++Waited)
    {
        if (RegRead(&Extension->Hhi, HHI_SYS_PLL_CNTL0) & PLL_LOCK)
            return TRUE;
        KeStallExecutionProcessor(1);
    }
    LOG("sys_pll did not lock for %lu MHz, staying on the dynamic path\n", Opp->Mhz);
    return FALSE;
}

static BOOLEAN
FrequencySet(_In_ PCPUFREQ_EXTENSION Extension, _In_ const CPUFREQ_OPP *Opp)
{
    if (!ParkOnDynamicPath(Extension))
        return FALSE;
    if (Opp->PllM == 0)
        return TRUE;
    if (!SysPllProgram(Extension, Opp))
        return FALSE;
    ClockSwitchSettle();
    RegUpdate(&Extension->Hhi, HHI_SYS_CPU_CLK_CNTL0, CPU_CLK_FINAL_SEL, CPU_CLK_FINAL_SEL);
    ClockSwitchSettle();
    return TRUE;
}

static VOID
StateApply(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG State)
{
    const CPUFREQ_OPP *Target;
    const CPUFREQ_OPP *Current;

    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);
    ASSERT(State < CPUFREQ_OPP_COUNT && Extension->CurrentState < CPUFREQ_OPP_COUNT);

    Target = &CpuFreqOpps[State];
    Current = &CpuFreqOpps[Extension->CurrentState];
    if (State == Extension->CurrentState)
        return;

    if (Target->Mhz > Current->Mhz)
    {
        if (!VoltageSet(Extension, Target->Microvolts))
            return;
        KeStallExecutionProcessor(VDDCPU_SETTLE_US);
        if (!FrequencySet(Extension, Target))
        {
            Extension->CurrentState = FrequencyCurrentMhz(Extension) == 1000 ? CPUFREQ_PARK_STATE : Extension->CurrentState;
            return;
        }
    }
    else
    {
        if (!FrequencySet(Extension, Target))
        {
            if (FrequencyCurrentMhz(Extension) == 1000)
                Extension->CurrentState = CPUFREQ_PARK_STATE;
            return;
        }
        if (!VoltageSet(Extension, Target->Microvolts))
        {
            Extension->CurrentState = State;
            return;
        }
    }
    Extension->CurrentState = State;
    if (Extension->LoggedTransitions < 64)
    {
        Extension->LoggedTransitions++;
        LOG("%lu MHz -> %lu MHz (%lu uV)\n", Current->Mhz, Target->Mhz, Target->Microvolts);
    }
}

static NTSTATUS
CpuFreqRequest(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Index, _In_ PPM_PROCESSOR_REQUEST_TYPE Type);

static LONG
TrimToOffset(_In_ ULONG TrimInfo)
{
    LONG Value = (LONG)(TrimInfo & TSENSOR_TRIM_VALUE);

    return (TrimInfo & TSENSOR_TRIM_SIGN) ? -Value : Value;
}

static LONG
SensorCodeToMillidegrees(_In_ LONG TrimOffset, _In_ ULONG Code)
{
    LONGLONG Factor = ((LONGLONG)TSENSOR_CALIB_N * Code) / 100;
    LONGLONG Uptat = ((LONGLONG)Code * TSENSOR_CALIB_M) / 100;
    LONGLONG Temp;

    Uptat = (Uptat * 65536) / (65536 + Factor);
    Temp = ((Uptat + TrimOffset) * TSENSOR_CALIB_A) / 65536;
    return (LONG)((Temp - TSENSOR_CALIB_B) * 100);
}

static BOOLEAN
SensorReadTemperature(_In_ PCPUFREQ_EXTENSION Extension, _Out_ PLONG Millidegrees)
{
    ULONG Code = RegRead(&Extension->Sensor, TSENSOR_STAT0) & TSENSOR_READ_MASK;
    LONG Temp;

    if (Code == 0 || Code == TSENSOR_READ_MASK)
        return FALSE;
    Temp = SensorCodeToMillidegrees(Extension->TrimInfo, Code);
    if (Temp < TSENSOR_VALID_MIN_MC || Temp > TSENSOR_VALID_MAX_MC)
        return FALSE;
    *Millidegrees = Temp;
    return TRUE;
}

static LONG
ThermalCapFor(_In_ LONG Millidegrees, _In_ LONG PreviousCap)
{
    LONG Cap = 0;

    if (Millidegrees >= THERMAL_TRIP1_MC ||
        (PreviousCap >= THERMAL_CAP1_STATE && Millidegrees >= THERMAL_TRIP1_MC - THERMAL_HYSTERESIS_MC))
        Cap = THERMAL_CAP1_STATE;
    if (Millidegrees >= THERMAL_TRIP2_MC ||
        (PreviousCap >= THERMAL_CAP2_STATE && Millidegrees >= THERMAL_TRIP2_MC - THERMAL_HYSTERESIS_MC))
        Cap = THERMAL_CAP2_STATE;
    if (Millidegrees >= THERMAL_TRIP3_MC ||
        (PreviousCap >= THERMAL_CAP3_STATE && Millidegrees >= THERMAL_TRIP3_MC - THERMAL_HYSTERESIS_MC))
        Cap = THERMAL_CAP3_STATE;
    return Cap;
}

static VOID NTAPI
ConstraintsWorker(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    PCPUFREQ_EXTENSION Extension = Context;
    ULONG Index;

    UNREFERENCED_PARAMETER(DeviceObject);
    if (Extension->Started)
    {
        for (Index = 0; Index < Extension->ProcessorCount; ++Index)
        {
            if (Extension->Processors[Index].Registered)
                CpuFreqRequest(Extension, Index, PpmProcessorPerfConstraintsChanged);
        }
    }
    InterlockedExchange(&Extension->ConstraintsPending, 0);
}

static VOID NTAPI
ThermalDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    PCPUFREQ_EXTENSION Extension = Context;
    LONG Millidegrees, Cap, Previous;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    if (!Extension->Started)
        return;

    Previous = Extension->ThermalCap;
    if (SensorReadTemperature(Extension, &Millidegrees))
    {
        Extension->BadReads = 0;
        Extension->Millidegrees = Millidegrees;
        Cap = ThermalCapFor(Millidegrees, Previous);
    }
    else if (++Extension->BadReads >= THERMAL_MAX_BAD_READS)
    {
        Cap = (LONG)CPUFREQ_OPP_COUNT - 1;
    }
    else
    {
        return;
    }
    ASSERT(Cap >= 0 && Cap < (LONG)CPUFREQ_OPP_COUNT);

    if (Cap != Previous)
    {
        LOG("thermal: %ld.%03ld C, cap %lu MHz -> %lu MHz\n", Extension->Millidegrees / 1000,
            Extension->Millidegrees % 1000, CpuFreqOpps[Previous].Mhz, CpuFreqOpps[Cap].Mhz);
        InterlockedExchange(&Extension->ThermalCap, Cap);
    }

    {
        KIRQL OldIrql;

        KeAcquireSpinLock(&Extension->Lock, &OldIrql);
        if ((LONG)Extension->CurrentState < Cap)
            StateApply(Extension, (ULONG)Cap);
        KeReleaseSpinLock(&Extension->Lock, OldIrql);
    }

    if (Cap != Previous && Extension->ConstraintsWorkItem &&
        InterlockedCompareExchange(&Extension->ConstraintsPending, 1, 0) == 0)
    {
        IoQueueWorkItem(Extension->ConstraintsWorkItem, ConstraintsWorker, DelayedWorkQueue, Extension);
    }
}

static BOOLEAN
SensorStart(_In_ PCPUFREQ_EXTENSION Extension)
{
    LARGE_INTEGER Delay;
    ULONG Trim, Attempt;
    LONG Millidegrees;

    Trim = RegRead(&Extension->SecAo, SEC_AO_CPU_TRIM);
    if (((Trim >> TSENSOR_TRIM_VERSION_SHIFT) & TSENSOR_TRIM_VALID_MASK) == 0)
    {
        LOG("sensor calibration is not programmed (trim 0x%08lx)\n", Trim);
        return FALSE;
    }
    Extension->TrimInfo = TrimToOffset(Trim);

    RegUpdate(&Extension->Hhi, HHI_TS_CLK_CNTL, TS_CLK_ENABLE, TS_CLK_ENABLE);
    RegUpdate(&Extension->Sensor, TSENSOR_CFG_REG1, TSENSOR_CFG_ENABLE, TSENSOR_CFG_ENABLE);

    Delay.QuadPart = -10000LL * 20;
    for (Attempt = 0; Attempt < 50; ++Attempt)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        if (SensorReadTemperature(Extension, &Millidegrees))
        {
            Extension->Millidegrees = Millidegrees;
            LOG("sensor up: %ld.%03ld C (trim 0x%08lx)\n", Millidegrees / 1000, Millidegrees % 1000, Trim);
            return TRUE;
        }
    }
    LOG("sensor gave no valid reading (code 0x%04lx)\n", RegRead(&Extension->Sensor, TSENSOR_STAT0) & TSENSOR_READ_MASK);
    return FALSE;
}

static BOOLEAN
NTAPI
CpuFreqNotify(_In_ PEPHANDLE Handle, _In_ ULONG Notification, _Inout_opt_ PVOID Data)
{
    PCPUFREQ_EXTENSION Extension = CpuFreq;
    ULONG Index, Mask = 0;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Handle);

    if (Extension == NULL || !Extension->Started || Data == NULL)
        return FALSE;

    switch (Notification)
    {
        case PEP_NOTIFY_PPM_QUERY_CAPABILITIES:
        {
            PPEP_PPM_QUERY_CAPABILITIES Capabilities = Data;

            RtlZeroMemory(Capabilities, sizeof(*Capabilities));
            Capabilities->PerformanceStatesSupported = TRUE;
            Capabilities->DiscretePerformanceStateCount = CPUFREQ_OPP_COUNT;
            return TRUE;
        }

        case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES:
        {
            PPEP_PPM_QUERY_PERF_CAPABILITIES Perf = Data;

            for (Index = 0; Index < Extension->ProcessorCount; ++Index)
                Mask |= 1UL << Index;
            Perf->HighestPerformance = CpuFreqOpps[0].Mhz;
            Perf->NominalPerformance = CpuFreqOpps[0].Mhz;
            Perf->LowestNonlinearPerformance = CpuFreqOpps[CPUFREQ_OPP_COUNT - 1].Mhz;
            Perf->LowestPerformance = CpuFreqOpps[CPUFREQ_OPP_COUNT - 1].Mhz;
            Perf->DomainId = 0;
            Perf->DomainMembers = Mask;
            return TRUE;
        }

        case PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES:
        {
            PPEP_PPM_QUERY_DISCRETE_PERF_STATES States = Data;

            if (States->Count != CPUFREQ_OPP_COUNT || States->States == NULL)
                return FALSE;
            for (Index = 0; Index < CPUFREQ_OPP_COUNT; ++Index)
            {
                RtlZeroMemory(&States->States[Index], sizeof(States->States[Index]));
                States->States[Index].Performance = CpuFreqOpps[Index].Mhz;
                States->States[Index].Frequency = CpuFreqOpps[Index].Mhz;
            }
            return TRUE;
        }

        case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO:
        {
            PPEP_PPM_QUERY_DOMAIN_INFO Domain = Data;

            if (Domain->DomainId != 0)
                return FALSE;
            Domain->CoordinationType = PROCESSOR_DOMAIN_COORDINATION_SW_ALL;
            Domain->IdleProcessorsDiscounted = FALSE;
            Domain->SchedulerDirectedTransitionsSupported = FALSE;
            Domain->AffinitizePerfSet = FALSE;
            Domain->WorstCaseTransitionLatency = 1000;
            Domain->WorstCaseTransitionOverhead = 0;
            return TRUE;
        }

        case PEP_NOTIFY_PPM_PERF_CONSTRAINTS:
        {
            PPEP_PPM_PERF_CONSTRAINTS Constraints = Data;

            Constraints->GuaranteedPerformanceLimit = CpuFreqOpps[Extension->ThermalCap].Mhz;
            Constraints->LimitReasons = Extension->ThermalCap ? PERFORMANCE_LIMIT_THERMAL : 0;
            return TRUE;
        }

        case PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT:
            ((PPEP_PPM_QUERY_PERF_EPP_SUPPORT)Data)->EnergyPerformancePreferenceSupported = FALSE;
            return TRUE;

        case PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT:
            ((PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT)Data)->AutonomousCapability =
                PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED;
            return TRUE;

        case PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE:
            return TRUE;

        case PEP_NOTIFY_PPM_PERF_SET_STATE:
        {
            PPEP_PPM_PERF_SET_STATE Set = Data;
            ULONG State = Set->DesiredPerformanceState;

            if (State == PEP_SET_STATE_AUTONOMOUS_MODE)
                State = Set->MaximumPerformanceState;
            if (State < Set->MaximumPerformanceState)
                State = Set->MaximumPerformanceState;
            if (State > Set->MinimumPerformanceState)
                State = Set->MinimumPerformanceState;
            if (State >= CPUFREQ_OPP_COUNT)
                State = CPUFREQ_OPP_COUNT - 1;
            if (State < (ULONG)Extension->ThermalCap)
                State = (ULONG)Extension->ThermalCap;

            KeAcquireSpinLock(&Extension->Lock, &OldIrql);
            StateApply(Extension, State);
            KeReleaseSpinLock(&Extension->Lock, OldIrql);
            return TRUE;
        }

        case PEP_NOTIFY_PPM_RESUME_FROM_SYSTEM_STATE:
            return TRUE;

        default:
            return FALSE;
    }
}

static NTSTATUS
CpuFreqRequest(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Index, _In_ PPM_PROCESSOR_REQUEST_TYPE Type)
{
    PPM_PROCESSOR_REQUEST Request;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.Signature = PPM_PROCESSOR_REQUEST_SIGNATURE;
    Request.Size = sizeof(Request);
    Request.Type = Type;
    Request.Processor = Extension->Processors[Index].Number;
    Request.Handle = (PEPHANDLE)&Extension->Processors[Index];
    Request.AcceptProcessorNotification = CpuFreqNotify;
    return ZwPowerInformation(PowerInformationInternal, &Request, sizeof(Request), NULL, 0);
}

static VOID
CpuFreqStop(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Index;

    if (Extension->TimerActive)
    {
        Extension->TimerActive = FALSE;
        KeCancelTimer(&Extension->ThermalTimer);
        KeFlushQueuedDpcs();
    }
    if (Extension->ConstraintsWorkItem)
    {
        LARGE_INTEGER Wait;

        Wait.QuadPart = -10000LL * 10;
        while (Extension->ConstraintsPending)
            KeDelayExecutionThread(KernelMode, FALSE, &Wait);
        IoFreeWorkItem(Extension->ConstraintsWorkItem);
        Extension->ConstraintsWorkItem = NULL;
    }
    if (Extension->Started)
    {
        Extension->Started = FALSE;
        for (Index = 0; Index < Extension->ProcessorCount; ++Index)
        {
            if (Extension->Processors[Index].Registered)
            {
                CpuFreqRequest(Extension, Index, PpmProcessorUnregister);
                Extension->Processors[Index].Registered = FALSE;
            }
        }
    }
    if (CpuFreq == Extension)
        CpuFreq = NULL;
    MappingRelease(&Extension->Sensor);
    MappingRelease(&Extension->SecAo);
    MappingRelease(&Extension->Pwm);
    MappingRelease(&Extension->Hhi);
}

static NTSTATUS
MappingOpenByAddress(
    _Out_ CPUFREQ_MAPPING *Map,
    _In_z_ PCSTR Compatible,
    _In_ ULONG64 Address,
    _In_ ULONG MinSize)
{
    ULONG64 Found = 0;
    NTSTATUS Status;

    RtlZeroMemory(Map, sizeof(*Map));
    Status = FdtDriverOpenByAddress(Compatible, Address, &Map->Tree);
    if (!NT_SUCCESS(Status))
    {
        LOG("no %s node at 0x%I64x (0x%08lx)\n", Compatible, Address, Status);
        return Status;
    }
    Map->Open = TRUE;
    Map->Base = FdtDriverMapReg(&Map->Tree, Map->Tree.Node, 0, &Found, &Map->Size);
    if (!Map->Base || Map->Size < MinSize || Found != Address)
    {
        LOG("%s is not at the expected address (0x%I64x)\n", Compatible, Found);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
CpuFreqStart(_In_ PCPUFREQ_EXTENSION Extension)
{
    NTSTATUS Status;
    ULONG Index, Mhz, Microvolts, State = CPUFREQ_OPP_COUNT, Count;
    ULONG64 Found = 0;

    LOG("StartDevice\n");
    if (CpuFreq != NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    RtlZeroMemory(&Extension->Sensor, sizeof(Extension->Sensor));
    Status = FdtDriverOpen(Extension->PhysicalDevice, &Extension->Sensor.Tree);
    if (!NT_SUCCESS(Status))
    {
        LOG("FdtDriverOpen failed 0x%08lx\n", Status);
        return Status;
    }
    Extension->Sensor.Open = TRUE;
    Extension->Sensor.Base = FdtDriverMapReg(&Extension->Sensor.Tree, Extension->Sensor.Tree.Node, 0, &Found,
                                             &Extension->Sensor.Size);
    if (!Extension->Sensor.Base || Extension->Sensor.Size < TSENSOR_STAT0 + sizeof(ULONG) || Found != TSENSOR_PHYS)
    {
        LOG("the temperature sensor is not at the expected address (0x%I64x)\n", Found);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(&Extension->Hhi, sizeof(Extension->Hhi));
    Status = FdtDriverOpenByCompatible("amlogic,meson-gx-hhi-sysctrl", &Extension->Hhi.Tree);
    if (!NT_SUCCESS(Status))
    {
        LOG("no HHI system controller node (0x%08lx)\n", Status);
        return Status;
    }
    Extension->Hhi.Open = TRUE;
    Extension->Hhi.Base = FdtDriverMapReg(&Extension->Hhi.Tree, Extension->Hhi.Tree.Node, 0, NULL, &Extension->Hhi.Size);
    if (!Extension->Hhi.Base || Extension->Hhi.Size < HHI_MIN_SIZE || Extension->Hhi.Size < HHI_SYS_CPU_CLK_CNTL6 + sizeof(ULONG))
    {
        LOG("cannot map the HHI registers\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Status = MappingOpenByAddress(&Extension->Pwm, "amlogic,meson-g12-pwm-v2", PWM_BASE_PHYS, PWM_MIN_SIZE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MappingOpenByAddress(&Extension->SecAo, "amlogic,meson-gx-ao-secure", SEC_AO_PHYS,
                                  SEC_AO_CPU_TRIM + sizeof(ULONG));
    if (!NT_SUCCESS(Status))
        return Status;

    Mhz = FrequencyCurrentMhz(Extension);
    Microvolts = VoltageGet(Extension);
    for (Index = 0; Index < CPUFREQ_OPP_COUNT; ++Index)
    {
        if (CpuFreqOpps[Index].Mhz == Mhz)
            State = Index;
    }
    LOG("start: CPU %lu MHz, VDDCPU about %lu uV, fixed PLL %s\n", Mhz, Microvolts,
        FixedPllReady(Extension) ? "ready" : "not ready");
    if (State == CPUFREQ_OPP_COUNT || Microvolts == 0)
    {
        LOG("CPU is not on a known operating point or the PWM regulator is not running; not touching clocks\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (Microvolts + VDDCPU_TOLERANCE_UV < CpuFreqOpps[State].Microvolts)
    {
        LOG("VDDCPU is too low for %lu MHz; not touching clocks\n", Mhz);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!FixedPllReady(Extension))
    {
        LOG("fixed PLL or fclk_div2 is not running; no safe parking clock\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Extension->CurrentState = State;

    if (!SensorStart(Extension))
    {
        LOG("no valid temperature; not starting without thermal protection\n");
        return STATUS_DEVICE_NOT_READY;
    }
    Extension->ThermalCap = ThermalCapFor(Extension->Millidegrees, 0);
    if (Extension->CurrentState < (ULONG)Extension->ThermalCap)
    {
        KIRQL OldIrql;

        KeAcquireSpinLock(&Extension->Lock, &OldIrql);
        StateApply(Extension, (ULONG)Extension->ThermalCap);
        KeReleaseSpinLock(&Extension->Lock, OldIrql);
    }

    Count = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (Count > CPUFREQ_MAX_PROCESSORS)
        Count = CPUFREQ_MAX_PROCESSORS;
    Extension->ProcessorCount = Count;
    CpuFreq = Extension;
    Extension->Started = TRUE;

    Extension->ConstraintsWorkItem = IoAllocateWorkItem(Extension->Self);
    KeInitializeTimerEx(&Extension->ThermalTimer, SynchronizationTimer);
    KeInitializeDpc(&Extension->ThermalDpc, ThermalDpc, Extension);

    for (Index = 0; Index < Count; ++Index)
    {
        Status = KeGetProcessorNumberFromIndex(Index, &Extension->Processors[Index].Number);
        if (!NT_SUCCESS(Status))
            continue;
        Status = CpuFreqRequest(Extension, Index, PpmProcessorRegister);
        if (NT_SUCCESS(Status))
            Extension->Processors[Index].Registered = TRUE;
        else
            LOG("processor %lu not registered with the PPM: 0x%08lx\n", Index, Status);
    }
    {
        LARGE_INTEGER Due;

        Due.QuadPart = -10000LL * THERMAL_POLL_MS;
        Extension->TimerActive = TRUE;
        KeSetTimerEx(&Extension->ThermalTimer, Due, THERMAL_POLL_MS, &Extension->ThermalDpc);
    }
    LOG("registered %lu processors, %lu operating points, thermal cap %lu MHz\n", Count,
        (ULONG)CPUFREQ_OPP_COUNT, CpuFreqOpps[Extension->ThermalCap].Mhz);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
CpuFreqDispatchPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PCPUFREQ_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = IoForwardIrpSynchronously(Extension->LowerDevice, Irp) ? Irp->IoStatus.Status
                                                                            : STATUS_UNSUCCESSFUL;
            if (NT_SUCCESS(Status))
                Status = CpuFreqStart(Extension);
            if (!NT_SUCCESS(Status))
            {
                LOG("start failed 0x%08lx\n", Status);
                CpuFreqStop(Extension);
            }
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;

        case IRP_MN_REMOVE_DEVICE:
            CpuFreqStop(Extension);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(Extension->LowerDevice, Irp);
            IoDetachDevice(Extension->LowerDevice);
            IoDeleteDevice(DeviceObject);
            return Status;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_UNSUCCESSFUL;

        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        default:
            break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
CpuFreqDispatchPower(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PCPUFREQ_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
CpuFreqDispatchOther(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PCPUFREQ_EXTENSION Extension = DeviceObject->DeviceExtension;

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static NTSTATUS NTAPI
CpuFreqAddDevice(_In_ PDRIVER_OBJECT DriverObject, _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PCPUFREQ_EXTENSION Extension;
    PDEVICE_OBJECT Fdo;
    NTSTATUS Status;

    LOG("AddDevice\n");
    Status = IoCreateDevice(DriverObject, sizeof(CPUFREQ_EXTENSION), NULL, FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(Status))
        return Status;
    Extension = Fdo->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Self = Fdo;
    Extension->PhysicalDevice = PhysicalDeviceObject;
    KeInitializeSpinLock(&Extension->Lock);
    Extension->LowerDevice = IoAttachDeviceToDeviceStack(Fdo, PhysicalDeviceObject);
    if (!Extension->LowerDevice)
    {
        IoDeleteDevice(Fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    ULONG Index;

    UNREFERENCED_PARAMETER(RegistryPath);
    for (Index = 0; Index <= IRP_MJ_MAXIMUM_FUNCTION; ++Index)
        DriverObject->MajorFunction[Index] = CpuFreqDispatchOther;
    DriverObject->MajorFunction[IRP_MJ_PNP] = CpuFreqDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = CpuFreqDispatchPower;
    DriverObject->DriverExtension->AddDevice = CpuFreqAddDevice;
    return STATUS_SUCCESS;
}
