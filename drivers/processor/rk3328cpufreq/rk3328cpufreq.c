/*
 * PROJECT:     LiberNT RK3328/RK3318 CPU frequency driver
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Runtime CPU frequency scaling for the kernel processor power manager
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * The four Cortex-A53 cores share one clock (APLL through clk_core) and one
 * supply (vdd_arm, a PWM regulator driven by PWM0). The driver registers each
 * processor with the kernel PPM as a processor with discrete performance
 * states and applies the state the PPM asks for:
 *
 *   raising:  vdd_arm up, wait, then APLL up
 *   lowering: APLL down, then vdd_arm down
 *
 * While APLL relocks, clk_core runs from GPLL (divided to at most 600 MHz),
 * which is how the Linux rockchip cpuclk switches too. Register layouts and
 * operating points follow the Linux clk-rk3328 and pwm-rockchip drivers and
 * the cpu0-opp-table of the box's own Android device tree (408 to 1104 MHz), plus the
 * disabled 1200 MHz point of the Armbian rk3318-box device tree.
 *
 * The driver takes over only a CPU that U-Boot left on one of its operating
 * points with a running PWM; otherwise it refuses to start and changes nothing.
 *
 * Thermal protection: the SoC temperature comes from the TSADC (a single
 * sensor at 0xff250000, brought up here: clocks, reset, auto conversion). It
 * is polled every 250 ms and the trips of the board device tree apply:
 *   >= 80 C: at most 816 MHz;  >= 95 C: 600 MHz (2 C hysteresis).
 * The point above the Android table, 1200 MHz, only runs while the SoC is cool:
 * >= 75 C: at most 1104 MHz.
 * The cap is enforced by this driver itself (it lowers the clock at once and
 * clamps every later request) and is also reported to the PPM as a
 * performance constraint. The TSADC hardware shutdown is armed at 100 C (the
 * DT's rockchip,hw-tshut-temp, via CRU reset). The driver does not start if the
 * sensor gives no valid reading, and a sensor that stops answering drops the
 * CPU to the slowest state.
 *
 * Not built by default; enable with -DRK3328_CPUFREQ_SUPPORT=ON.
 */

#include <ntddk.h>
#include <ntstrsafe.h>
#include <ntpoapi.h>
#include <poclass.h>
#include <pepfx.h>
#include <drivers/ppmproc.h>
#include <libernt/drivers/fdtdrv.h>

/* Plain DbgPrint is filtered out here (INFO level); LiberNT traces use DPFLTR_DEFAULT_ID at ERROR level. */
#define LOG(...) DbgPrintEx(101, 0, "RK3328CPUFREQ: " __VA_ARGS__)

#define CPUFREQ_TAG             'qfPR'
#define CPUFREQ_MAX_PROCESSORS  4

/* CRU */
#define CRU_APLL_CON0           0x00
#define CRU_APLL_CON1           0x04
#define CRU_GPLL_CON0           0x60
#define CRU_MODE_CON            0x80
#define CRU_CLKSEL0             0x100
#define CRU_CLKSEL1             0x104
#define CRU_XTAL_HZ             24000000ULL
#define CRU_PLL_LOCK            (1UL << 10)
#define CRU_APLL_MODE_NORMAL    (1UL << 0)
#define CRU_GPLL_MODE_NORMAL    (1UL << 12)
#define CRU_HIWORD(mask, val)   (((ULONG)(mask) << 16) | ((ULONG)(val) & (mask)))

#define CLKSEL0_CORE_MASK       ((3UL << 6) | 0x1f)   /* clk_core source and divider */
#define CLKSEL0_CORE_APLL       0
#define CLKSEL0_CORE_GPLL       (1UL << 6)
#define CLKSEL1_DIV_MASK        ((7UL << 4) | 0xf)    /* aclk_core and pclk_dbg dividers */

/* PWM0, rockchip,rk3328-pwm (v3 register layout) */
#define PWM_PERIOD              0x04
#define PWM_DUTY                0x08
#define PWM_CTRL                0x0c
#define PWM_CTRL_ENABLE         (1UL << 0)
#define PWM_CTRL_LOCK           (1UL << 6)

#define VDD_ARM_MIN_UV          950000UL
#define VDD_ARM_MAX_UV          1400000UL
#define VDD_ARM_SETTLE_US       400
#define PLL_LOCK_TIMEOUT_US     1000
#define ALT_PARENT_MAX_HZ       600000000ULL
#define CLK_BRANCH_MAX_HZ       300000000ULL

/* more CRU registers for the TSADC */
#define CRU_CLKSEL22            0x158                  /* clk_tsadc divider, [9:0] */
#define CRU_CLKGATE2            0x208                  /* bit 6: clk_tsadc */
#define CRU_CLKGATE16           0x240                  /* bit 14: pclk_tsadc */
#define CRU_SOFTRST4            0x310                  /* bit 2: SRST_TSADC (reset id 66) */
#define TSADC_CLOCK_HZ          50000UL                /* assigned-clock-rates of the DT */

/* TSADC, rockchip,rk3328-tsadc (rk_tsadcv2 / v3 control in Linux rockchip_thermal) */
#define TSADC_AUTO_CON          0x04
#define TSADC_INT_EN            0x08
#define TSADC_DATA0             0x20
#define TSADC_COMP_SHUT0        0x40
#define TSADC_HIGHT_INT_DEBOUNCE   0x60
#define TSADC_HIGHT_TSHUT_DEBOUNCE 0x64
#define TSADC_AUTO_PERIOD       0x68
#define TSADC_AUTO_PERIOD_HT    0x6c
#define TSADC_AUTO_EN           (1UL << 0)
#define TSADC_AUTO_Q_SEL        (1UL << 1)
#define TSADC_AUTO_SRC_EN0      (1UL << 4)
#define TSADC_SHUT_2CRU_SRC_EN0 (1UL << 8)
#define TSADC_AUTO_PERIOD_MS    250
#define TSADC_AUTO_PERIOD_HT_MS 50
#define TSADC_DEBOUNCE_COUNT    4
#define TSADC_SHUT_CODE         600                    /* 100 C in the RK3328 code table */

#define THERMAL_POLL_MS         250
#define THERMAL_HYSTERESIS_MC   2000
#define THERMAL_TRIP1_MC        80000                  /* the board's passive trip: at most 816 MHz */
#define THERMAL_TRIP2_MC        95000                  /* the board's critical-ish trip: 600 MHz */
#define THERMAL_BOOST_MC        75000                  /* above this, no 1200 MHz */
#define THERMAL_LOG_STEP_MC     3000
#define THERMAL_LOG_MAX         256
#define THERMAL_MAX_BAD_READS   3

typedef struct _CPUFREQ_OPP
{
    ULONG Mhz;
    ULONG Microvolts;
    ULONG FbDiv;
    ULONG PostDiv1;
    ULONG PostDiv2;
} CPUFREQ_OPP;

/*
 * Fastest first, as the kernel PPM expects. 408 to 1104 MHz and their voltages are the box's Android
 * cpu0-opp-table, leakage bin L0. 1200 MHz is the opp-1200000000 that the Armbian rk3318-box device tree
 * carries as disabled (there at 1.2 V); the PLL settings are Linux's for that rate. This board needs more:
 * a self-checking load on all four cores miscomputed at 1.275 V (3, 15 and 4 errors in three 4-minute
 * runs) and was clean at 1.300 V, so it gets 1.325 V, a margin over that. 1296 MHz did not pass below
 * 1.375 V (1.325 V: 89 errors, 1.350 V: 1) with the regulator at 1.4 V at most, so it is left out.
 * 1200 MHz is only used while the SoC is cool, see CpuFreqTrips. A DWORD Microvolts1200 under the
 * service's Parameters key replaces its voltage (read when the driver loads), for tuning a board.
 */
static CPUFREQ_OPP CpuFreqOpps[] =
{
    { 1200, 1325000, 50, 1, 1 },
    { 1104, 1275000, 92, 2, 1 },
    { 1008, 1150000, 84, 2, 1 },
    {  816, 1050000, 68, 2, 1 },
    {  600,  950000, 75, 3, 1 },
    {  408,  950000, 68, 4, 1 },
};
#define CPUFREQ_OPP_COUNT   RTL_NUMBER_OF(CpuFreqOpps)

/* rk3328_code_table from Linux rockchip_thermal.c: ADC code (increasing) to millidegrees C. */
typedef struct _TSADC_ENTRY
{
    ULONG Code;
    LONG Millidegrees;
} TSADC_ENTRY;

static const TSADC_ENTRY TsadcTable[] =
{
    {   0, -40000 }, { 296, -40000 }, { 304, -35000 }, { 313, -30000 }, { 322, -25000 },
    { 331, -20000 }, { 340, -15000 }, { 349, -10000 }, { 359,  -5000 }, { 368,      0 },
    { 378,   5000 }, { 388,  10000 }, { 398,  15000 }, { 408,  20000 }, { 418,  25000 },
    { 429,  30000 }, { 440,  35000 }, { 451,  40000 }, { 462,  45000 }, { 473,  50000 },
    { 485,  55000 }, { 496,  60000 }, { 508,  65000 }, { 521,  70000 }, { 533,  75000 },
    { 546,  80000 }, { 559,  85000 }, { 572,  90000 }, { 586,  95000 }, { 600, 100000 },
    { 614, 105000 }, { 629, 110000 }, { 644, 115000 }, { 659, 120000 }, { 675, 125000 },
    { 0xfff, 125000 },
};

typedef struct _CPUFREQ_PROCESSOR
{
    PROCESSOR_NUMBER Number;
    BOOLEAN Registered;
} CPUFREQ_PROCESSOR;

typedef struct _CPUFREQ_EXTENSION
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT PhysicalDevice;
    FDT_DRIVER_TREE CruTree;
    FDT_DRIVER_TREE PwmTree;
    BOOLEAN CruOpen;
    BOOLEAN PwmOpen;
    PUCHAR Cru;
    ULONG CruSize;
    PUCHAR Pwm;
    ULONG PwmSize;
    FDT_DRIVER_TREE TsadcTree;
    BOOLEAN TsadcOpen;
    PUCHAR Tsadc;
    ULONG TsadcSize;
    KTIMER ThermalTimer;
    KDPC ThermalDpc;
    PIO_WORKITEM ConstraintsWorkItem;
    volatile LONG ConstraintsPending;
    volatile LONG ThermalCap;        /* slowest-allowed index limit: states below it (faster) are forbidden */
    volatile LONG Millidegrees;
    LONG LoggedMillidegrees;
    ULONG LoggedTemperatures;
    ULONG BadReads;
    BOOLEAN TimerActive;
    KSPIN_LOCK Lock;
    ULONG CurrentState;
    ULONG LoggedTransitions;
    ULONG ProcessorCount;
    CPUFREQ_PROCESSOR Processors[CPUFREQ_MAX_PROCESSORS];
    BOOLEAN Started;
} CPUFREQ_EXTENSION, *PCPUFREQ_EXTENSION;

/* The PPM callback has no device argument, and this board has exactly one clock controller. */
static PCPUFREQ_EXTENSION CpuFreq;

DRIVER_INITIALIZE DriverEntry;

/* ---- registers --------------------------------------------------------- */

static ULONG
CruRead(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Extension->Cru + Offset));
}

static VOID
CruWrite(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Extension->Cru + Offset), Value);
}

/* Integer-mode PLL output in Hz; 0 if the PLL is not in normal mode or looks unprogrammed. */
static ULONGLONG
CruPllRate(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG ConOffset, _In_ ULONG ModeBit)
{
    ULONG Con0 = CruRead(Extension, ConOffset);
    ULONG Con1 = CruRead(Extension, ConOffset + 4);
    ULONG FbDiv = Con0 & 0xfff;
    ULONG PostDiv1 = (Con0 >> 12) & 7;
    ULONG PostDiv2 = (Con1 >> 6) & 7;
    ULONG RefDiv = Con1 & 0x3f;

    if (!(CruRead(Extension, CRU_MODE_CON) & ModeBit) || !FbDiv || !PostDiv1 || !PostDiv2 || !RefDiv)
        return 0;
    return (CRU_XTAL_HZ * FbDiv) / RefDiv / PostDiv1 / PostDiv2;
}

static ULONG
CeilDiv(_In_ ULONGLONG Value, _In_ ULONGLONG Divisor)
{
    return (ULONG)((Value + Divisor - 1) / Divisor);
}

/* ---- voltage ----------------------------------------------------------- */

static BOOLEAN
VoltageSet(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Microvolts)
{
    ULONG Period = READ_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_PERIOD));
    ULONG Control = READ_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_CTRL));
    ULONG Duty;

    if (!(Control & PWM_CTRL_ENABLE) || Period == 0 ||
        Microvolts < VDD_ARM_MIN_UV || Microvolts > VDD_ARM_MAX_UV)
        return FALSE;

    /*
     * pwm-regulator duty cycle as in Linux and U-Boot: 0% is the minimum
     * voltage, 100% the maximum, with the polarity (inverted on this board)
     * left exactly as U-Boot programmed it.
     */
    Duty = (ULONG)(((ULONGLONG)Period * (Microvolts - VDD_ARM_MIN_UV)) / (VDD_ARM_MAX_UV - VDD_ARM_MIN_UV));

    /* Latch period and duty together at the next period boundary. */
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_CTRL), Control | PWM_CTRL_LOCK);
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_PERIOD), Period);
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_DUTY), Duty);
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_CTRL), Control & ~PWM_CTRL_LOCK);
    return TRUE;
}

/* Voltage the PWM currently requests, or 0 when it is not running. */
static ULONG
VoltageGet(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONG Period = READ_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_PERIOD));
    ULONG Duty = READ_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_DUTY));
    ULONG Control = READ_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_CTRL));

    if (!(Control & PWM_CTRL_ENABLE) || Period == 0 || Duty > Period)
        return 0;
    return VDD_ARM_MIN_UV + (ULONG)(((ULONGLONG)Duty * (VDD_ARM_MAX_UV - VDD_ARM_MIN_UV)) / Period);
}

/*
 * The Rockchip loader does not drive vdd_arm from PWM0 on this box, so the
 * rail sits at its hardware default.  Take it over: mux GPIO2_A4 to PWM0 and
 * start the PWM (24 MHz, 5000 ns period, inverted, as the DT describes) at
 * 1.1 V, which is safe for every operating point at or below 1008 MHz.
 */
static BOOLEAN
PwmBringUp(_In_ PCPUFREQ_EXTENSION Extension)
{
    PHYSICAL_ADDRESS GrfAddress;
    PUCHAR Grf;
    ULONG Duty;

    GrfAddress.QuadPart = 0xff100000ULL;
    Grf = MmMapIoSpace(GrfAddress, 0x100, MmNonCached);
    if (!Grf)
        return FALSE;
    /* GRF_GPIO2A_IOMUX (0x20), gpio2a4 = bits [9:8], 1 = pwm0. */
    WRITE_REGISTER_ULONG((PULONG)(Grf + 0x20), (0x3UL << (8 + 16)) | (0x1UL << 8));
    MmUnmapIoSpace(Grf, 0x100);

    Duty = (ULONG)(((ULONGLONG)120 * (1100000 - VDD_ARM_MIN_UV)) / (VDD_ARM_MAX_UV - VDD_ARM_MIN_UV));
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_CTRL), 0);
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_PERIOD), 120);
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_DUTY), Duty);
    /* enable | continuous | inactive-high, duty-low = inverted */
    WRITE_REGISTER_ULONG((PULONG)(Extension->Pwm + PWM_CTRL), (1UL << 0) | (1UL << 1) | (1UL << 4));
    KeStallExecutionProcessor(VDD_ARM_SETTLE_US);
    return TRUE;
}

/* ---- frequency --------------------------------------------------------- */

static ULONG
FrequencyCurrentMhz(_In_ PCPUFREQ_EXTENSION Extension)
{
    ULONGLONG Rate;

    /* clk_core must be on APLL with no divider for APLL to be the CPU clock. */
    if ((CruRead(Extension, CRU_CLKSEL0) & CLKSEL0_CORE_MASK) != (CLKSEL0_CORE_APLL | 0))
        return 0;
    Rate = CruPllRate(Extension, CRU_APLL_CON0, CRU_APLL_MODE_NORMAL);
    return (ULONG)((Rate + 500000) / 1000000);
}

static BOOLEAN
FrequencySet(_In_ PCPUFREQ_EXTENSION Extension, _In_ const CPUFREQ_OPP *Opp)
{
    ULONGLONG Gpll = CruPllRate(Extension, CRU_GPLL_CON0, CRU_GPLL_MODE_NORMAL);
    ULONG AltDiv, BranchDiv, Waited;

    if (Gpll == 0)
        return FALSE;
    AltDiv = CeilDiv(Gpll, ALT_PARENT_MAX_HZ) - 1;
    if (AltDiv > 0x1f)
        return FALSE;
    BranchDiv = CeilDiv((ULONGLONG)Opp->Mhz * 1000000, CLK_BRANCH_MAX_HZ) - 1;
    if (BranchDiv > 7)
        return FALSE;

    /* The branch dividers only ever get larger than the slower rate needs, so set them first. */
    CruWrite(Extension, CRU_CLKSEL1, CRU_HIWORD(CLKSEL1_DIV_MASK, (BranchDiv << 4) | BranchDiv));

    /* Park clk_core on GPLL (<= 600 MHz) while APLL changes. */
    CruWrite(Extension, CRU_CLKSEL0, CRU_HIWORD(CLKSEL0_CORE_MASK, CLKSEL0_CORE_GPLL | AltDiv));
    KeStallExecutionProcessor(2);

    CruWrite(Extension, CRU_APLL_CON0, CRU_HIWORD(0xfff | (7UL << 12), Opp->FbDiv | (Opp->PostDiv1 << 12)));
    CruWrite(Extension, CRU_APLL_CON1, CRU_HIWORD((7UL << 6) | 0x3f, (Opp->PostDiv2 << 6) | 1));
    KeStallExecutionProcessor(2);

    for (Waited = 0; Waited < PLL_LOCK_TIMEOUT_US; ++Waited)
    {
        if (CruRead(Extension, CRU_APLL_CON1) & CRU_PLL_LOCK)
            break;
        KeStallExecutionProcessor(1);
    }
    if (Waited >= PLL_LOCK_TIMEOUT_US)
    {
        /* Stay on GPLL: slower than every operating point, but a clock that is running. */
        LOG("APLL did not lock for %lu MHz, staying on GPLL\n", Opp->Mhz);
        return FALSE;
    }

    CruWrite(Extension, CRU_CLKSEL0, CRU_HIWORD(CLKSEL0_CORE_MASK, CLKSEL0_CORE_APLL));
    return TRUE;
}

/* Called with the lock held at DISPATCH_LEVEL. */
static VOID
StateApply(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG State)
{
    const CPUFREQ_OPP *Target = &CpuFreqOpps[State];
    const CPUFREQ_OPP *Current = &CpuFreqOpps[Extension->CurrentState];

    if (State == Extension->CurrentState)
        return;

    if (Target->Mhz > Current->Mhz)
    {
        if (!VoltageSet(Extension, Target->Microvolts))
            return;
        KeStallExecutionProcessor(VDD_ARM_SETTLE_US);
        if (!FrequencySet(Extension, Target))
            return;
    }
    else
    {
        if (!FrequencySet(Extension, Target))
            return;
        if (!VoltageSet(Extension, Target->Microvolts))
            return;
    }
    Extension->CurrentState = State;
    /* DbgPrint is slow at DISPATCH_LEVEL on a serial port: log only the first transitions. */
    if (Extension->LoggedTransitions < 64)
    {
        Extension->LoggedTransitions++;
        LOG("%lu MHz -> %lu MHz (%lu uV)\n", Current->Mhz, Target->Mhz, Target->Microvolts);
    }
}

static NTSTATUS
CpuFreqRequest(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Index, _In_ PPM_PROCESSOR_REQUEST_TYPE Type);

/* ---- thermal ------------------------------------------------------------ */

static ULONG
TsadcRead(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Extension->Tsadc + Offset));
}

static VOID
TsadcWrite(_In_ PCPUFREQ_EXTENSION Extension, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Extension->Tsadc + Offset), Value);
}

/* Temperature in millidegrees C, interpolated as Linux does; FALSE for a code outside the table. */
static BOOLEAN
TsadcCodeToTemp(_In_ ULONG Code, _Out_ PLONG Millidegrees)
{
    ULONG Index;

    Code &= 0xfff;
    if (Code < TsadcTable[1].Code)
        return FALSE;
    for (Index = 1; Index < RTL_NUMBER_OF(TsadcTable) - 1; ++Index)
    {
        if (Code <= TsadcTable[Index].Code)
        {
            LONG Span = TsadcTable[Index].Millidegrees - TsadcTable[Index - 1].Millidegrees;
            ULONG CodeSpan = TsadcTable[Index].Code - TsadcTable[Index - 1].Code;

            *Millidegrees = TsadcTable[Index - 1].Millidegrees +
                            (LONG)(((LONGLONG)Span * (Code - TsadcTable[Index - 1].Code)) / (LONG)CodeSpan);
            return TRUE;
        }
    }
    /* Hotter than the table ends: report the last entry, which is hot enough to throttle. */
    *Millidegrees = TsadcTable[RTL_NUMBER_OF(TsadcTable) - 1].Millidegrees;
    return TRUE;
}

static BOOLEAN
TsadcReadTemperature(_In_ PCPUFREQ_EXTENSION Extension, _Out_ PLONG Millidegrees)
{
    return TsadcCodeToTemp(TsadcRead(Extension, TSADC_DATA0), Millidegrees);
}

/*
 * The fastest frequency allowed, whatever the temperature: MaxMhz under the service's Parameters key,
 * read when the driver loads. Unset means every operating point.
 */
static ULONG CpuFreqMaxMhz = MAXULONG;

/* From this temperature on, no state is faster than CapMhz. Ascending. */
typedef struct _CPUFREQ_TRIP
{
    LONG Millidegrees;
    ULONG CapMhz;
} CPUFREQ_TRIP;

static const CPUFREQ_TRIP CpuFreqTrips[] =
{
    { THERMAL_BOOST_MC, 1104 },
    { THERMAL_TRIP1_MC,   816 },
    { THERMAL_TRIP2_MC,   600 },
};

/* Index of the fastest state that is no faster than Mhz. */
static LONG
StateAtMost(_In_ ULONG Mhz)
{
    LONG Index;

    for (Index = 0; Index < (LONG)CPUFREQ_OPP_COUNT - 1; ++Index)
    {
        if (CpuFreqOpps[Index].Mhz <= Mhz)
            break;
    }
    return Index;
}

/* Slowest-allowed cap (index of the fastest permitted state) for a temperature, with hysteresis. */
static LONG
ThermalCapFor(_In_ LONG Millidegrees, _In_ LONG PreviousCap)
{
    LONG Cap = StateAtMost(CpuFreqMaxMhz);
    ULONG Trip;

    for (Trip = 0; Trip < RTL_NUMBER_OF(CpuFreqTrips); ++Trip)
    {
        LONG State = StateAtMost(CpuFreqTrips[Trip].CapMhz);

        if (Millidegrees >= CpuFreqTrips[Trip].Millidegrees ||
            (PreviousCap >= State && Millidegrees >= CpuFreqTrips[Trip].Millidegrees - THERMAL_HYSTERESIS_MC))
            Cap = max(Cap, State);
    }
    return min(Cap, (LONG)CPUFREQ_OPP_COUNT - 1);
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
    if (TsadcReadTemperature(Extension, &Millidegrees))
    {
        Extension->BadReads = 0;
        Extension->Millidegrees = Millidegrees;
        Cap = ThermalCapFor(Millidegrees, Previous);
        /* A trace of the temperature, for tuning the trips: one line per few degrees of change. */
        if (Extension->LoggedTemperatures < THERMAL_LOG_MAX &&
            (Millidegrees - Extension->LoggedMillidegrees >= THERMAL_LOG_STEP_MC ||
             Extension->LoggedMillidegrees - Millidegrees >= THERMAL_LOG_STEP_MC))
        {
            Extension->LoggedTemperatures++;
            Extension->LoggedMillidegrees = Millidegrees;
            LOG("temperature %ld.%03ld C at %lu MHz, cap %lu MHz\n", Millidegrees / 1000, Millidegrees % 1000,
                CpuFreqOpps[Extension->CurrentState].Mhz, CpuFreqOpps[Previous].Mhz);
        }
    }
    else if (++Extension->BadReads >= THERMAL_MAX_BAD_READS)
    {
        /* No temperature: assume the worst. */
        Cap = (LONG)CPUFREQ_OPP_COUNT - 1;
    }
    else
    {
        return;
    }

    if (Cap != Previous)
    {
        LOG("thermal: %ld.%03ld C, cap %lu MHz -> %lu MHz\n", Extension->Millidegrees / 1000,
            Extension->Millidegrees % 1000, CpuFreqOpps[Previous].Mhz, CpuFreqOpps[Cap].Mhz);
        InterlockedExchange(&Extension->ThermalCap, Cap);
    }

    /* Enforce at once: never stay faster than the cap allows, whatever the PPM last asked for. */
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

/* Clocks, reset and auto mode as in Linux rockchip_thermal for the RK3328; hardware shutdown at 100 C. */
static BOOLEAN
TsadcStart(_In_ PCPUFREQ_EXTENSION Extension)
{
    LARGE_INTEGER Delay;
    ULONG Attempt;
    LONG Millidegrees;

    /* pclk_tsadc and clk_tsadc on, clk_tsadc = 24 MHz / 480 = 50 kHz */
    CruWrite(Extension, CRU_CLKGATE16, CRU_HIWORD(1UL << 14, 0));
    CruWrite(Extension, CRU_CLKSEL22, CRU_HIWORD(0x3ff, 24000000UL / TSADC_CLOCK_HZ - 1));
    CruWrite(Extension, CRU_CLKGATE2, CRU_HIWORD(1UL << 6, 0));

    CruWrite(Extension, CRU_SOFTRST4, CRU_HIWORD(1UL << 2, 1UL << 2));
    KeStallExecutionProcessor(20);
    CruWrite(Extension, CRU_SOFTRST4, CRU_HIWORD(1UL << 2, 0));

    TsadcWrite(Extension, TSADC_AUTO_CON, 0);
    TsadcWrite(Extension, TSADC_AUTO_PERIOD, TSADC_AUTO_PERIOD_MS);
    TsadcWrite(Extension, TSADC_HIGHT_INT_DEBOUNCE, TSADC_DEBOUNCE_COUNT);
    TsadcWrite(Extension, TSADC_AUTO_PERIOD_HT, TSADC_AUTO_PERIOD_HT_MS);
    TsadcWrite(Extension, TSADC_HIGHT_TSHUT_DEBOUNCE, TSADC_DEBOUNCE_COUNT);

    /* Hardware shutdown through the CRU (rockchip,hw-tshut-mode = 0) at 100 C. */
    TsadcWrite(Extension, TSADC_COMP_SHUT0, TSADC_SHUT_CODE);
    TsadcWrite(Extension, TSADC_AUTO_CON, TsadcRead(Extension, TSADC_AUTO_CON) | TSADC_AUTO_SRC_EN0);
    TsadcWrite(Extension, TSADC_INT_EN, TsadcRead(Extension, TSADC_INT_EN) | TSADC_SHUT_2CRU_SRC_EN0);

    TsadcWrite(Extension, TSADC_AUTO_CON,
               TsadcRead(Extension, TSADC_AUTO_CON) | TSADC_AUTO_EN | TSADC_AUTO_Q_SEL);

    /* The first conversion takes one auto period. */
    Delay.QuadPart = -10000LL * 50;
    for (Attempt = 0; Attempt < 40; ++Attempt)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        if (TsadcReadTemperature(Extension, &Millidegrees))
        {
            Extension->Millidegrees = Millidegrees;
            LOG("TSADC up: %ld.%03ld C (code %lu)\n", Millidegrees / 1000, Millidegrees % 1000,
                TsadcRead(Extension, TSADC_DATA0) & 0xfff);
            return TRUE;
        }
    }
    LOG("TSADC gave no valid reading (code %lu)\n", TsadcRead(Extension, TSADC_DATA0) & 0xfff);
    return FALSE;
}

/* ---- PPM notifications -------------------------------------------------- */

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
            /* One clock for all cores: the PPM asks every core for the domain maximum. */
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

            /* Autonomous mode is not offered; if asked for, run as fast as allowed. */
            if (State == PEP_SET_STATE_AUTONOMOUS_MODE)
                State = Set->MaximumPerformanceState;
            /* States run fastest (0) to slowest; Maximum is the lowest index allowed. */
            if (State < Set->MaximumPerformanceState)
                State = Set->MaximumPerformanceState;
            if (State > Set->MinimumPerformanceState)
                State = Set->MinimumPerformanceState;
            if (State >= CPUFREQ_OPP_COUNT)
                State = CPUFREQ_OPP_COUNT - 1;
            /* The thermal cap wins over any request. */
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

/* ---- device start / stop ----------------------------------------------- */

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
    if (Extension->TsadcOpen)
    {
        if (Extension->Tsadc)
        {
            /* Stop the auto conversion; the hardware shutdown stays armed only while it runs. */
            Extension->TsadcTree.Io->Unmap(Extension->Tsadc, Extension->TsadcSize);
        }
        FdtDriverClose(&Extension->TsadcTree);
        Extension->TsadcOpen = FALSE;
        Extension->Tsadc = NULL;
    }
    if (Extension->PwmOpen)
    {
        if (Extension->Pwm)
            Extension->PwmTree.Io->Unmap(Extension->Pwm, Extension->PwmSize);
        FdtDriverClose(&Extension->PwmTree);
        Extension->PwmOpen = FALSE;
    }
    if (Extension->CruOpen)
    {
        if (Extension->Cru)
            Extension->CruTree.Io->Unmap(Extension->Cru, Extension->CruSize);
        FdtDriverClose(&Extension->CruTree);
        Extension->CruOpen = FALSE;
    }
    Extension->Cru = NULL;
    Extension->Pwm = NULL;
}

static NTSTATUS
CpuFreqStart(_In_ PCPUFREQ_EXTENSION Extension)
{
    NTSTATUS Status;
    ULONG Index, Mhz, Microvolts, State = CPUFREQ_OPP_COUNT;
    ULONG64 Address;
    ULONG Count;

    LOG("StartDevice\n");
    Status = FdtDriverOpen(Extension->PhysicalDevice, &Extension->CruTree);
    if (!NT_SUCCESS(Status))
    {
        LOG("FdtDriverOpen failed 0x%08lx\n", Status);
        return Status;
    }
    Extension->CruOpen = TRUE;
    Extension->Cru = FdtDriverMapReg(&Extension->CruTree, Extension->CruTree.Node, 0, &Address, &Extension->CruSize);
    if (!Extension->Cru || Extension->CruSize < CRU_CLKSEL1 + sizeof(ULONG))
    {
        LOG("cannot map the CRU registers\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Status = FdtDriverOpenByAddress("rockchip,rk3328-pwm", 0xff1b0000ULL, &Extension->PwmTree);
    if (!NT_SUCCESS(Status))
    {
        LOG("no rockchip,rk3328-pwm node at 0xff1b0000 (0x%08lx)\n", Status);
        return Status;
    }
    Extension->PwmOpen = TRUE;
    Extension->Pwm = FdtDriverMapReg(&Extension->PwmTree, Extension->PwmTree.Node, 0, &Address, &Extension->PwmSize);
    if (!Extension->Pwm || Extension->PwmSize < PWM_CTRL + sizeof(ULONG) || Address != 0xff1b0000ULL)
    {
        LOG("pwm0 is not at the expected address (0x%I64x)\n", Address);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Status = FdtDriverOpenByAddress("rockchip,rk3328-tsadc", 0xff250000ULL, &Extension->TsadcTree);
    if (!NT_SUCCESS(Status))
    {
        LOG("no rockchip,rk3328-tsadc node at 0xff250000 (0x%08lx): no thermal protection, not starting\n", Status);
        return Status;
    }
    Extension->TsadcOpen = TRUE;
    Extension->Tsadc = FdtDriverMapReg(&Extension->TsadcTree, Extension->TsadcTree.Node, 0, &Address, &Extension->TsadcSize);
    if (!Extension->Tsadc || Extension->TsadcSize < TSADC_AUTO_PERIOD_HT + sizeof(ULONG) || Address != 0xff250000ULL)
    {
        LOG("tsadc is not at the expected address (0x%I64x)\n", Address);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Only take over a CPU that is on one of our operating points with a running PWM. */
    Mhz = FrequencyCurrentMhz(Extension);
    Microvolts = VoltageGet(Extension);
    if (Microvolts == 0 && Mhz != 0 && PwmBringUp(Extension))
    {
        Microvolts = VoltageGet(Extension);
        LOG("PWM0 was stopped: started it at %lu uV\n", Microvolts);
    }
    for (Index = 0; Index < CPUFREQ_OPP_COUNT; ++Index)
    {
        if (CpuFreqOpps[Index].Mhz == Mhz)
            State = Index;
    }
    LOG("start: CPU %lu MHz, vdd_arm about %lu uV, GPLL %I64u Hz\n", Mhz, Microvolts,
        CruPllRate(Extension, CRU_GPLL_CON0, CRU_GPLL_MODE_NORMAL));
    if (State == CPUFREQ_OPP_COUNT || Microvolts == 0)
    {
        LOG("CPU is not on a known operating point or PWM0 is stopped; not touching clocks\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (CruPllRate(Extension, CRU_GPLL_CON0, CRU_GPLL_MODE_NORMAL) == 0)
    {
        LOG("GPLL is not running; no safe alternate parent for clk_core\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Extension->CurrentState = State;

    if (!TsadcStart(Extension))
    {
        LOG("no valid temperature; not starting without thermal protection\n");
        return STATUS_DEVICE_NOT_READY;
    }
    Extension->ThermalCap = ThermalCapFor(Extension->Millidegrees, 0);
    /* Start under the cap: if already hot, come down before anything else runs. */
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
            /* The clock controller must stay: the kernel keeps calling the callback. */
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

    {
        RTL_QUERY_REGISTRY_TABLE Query[3] = {{0}};
        ULONG MaxMhz = MAXULONG;
        ULONG Opp;

        Query[0].Flags = RTL_QUERY_REGISTRY_SUBKEY;
        Query[0].Name = L"Parameters";
        Query[1].Flags = RTL_QUERY_REGISTRY_DIRECT;
        Query[1].Name = L"MaxMhz";
        Query[1].EntryContext = &MaxMhz;
        if (NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, RegistryPath->Buffer, Query, NULL, NULL)) &&
            MaxMhz != 0 && MaxMhz != MAXULONG)
        {
            CpuFreqMaxMhz = MaxMhz;
            LOG("MaxMhz %lu from the registry\n", MaxMhz);
        }

        /* Microvolts1200 only: the point that is not from the board's own table. */
        for (Opp = 0; Opp < CPUFREQ_OPP_COUNT; ++Opp)
        {
            WCHAR Name[24];
            ULONG Microvolts = 0;

            if (CpuFreqOpps[Opp].Mhz != 1200)
                continue;
            RtlStringCchPrintfW(Name, RTL_NUMBER_OF(Name), L"Microvolts%lu", CpuFreqOpps[Opp].Mhz);
            Query[1].Name = Name;
            Query[1].EntryContext = &Microvolts;
            if (NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, RegistryPath->Buffer, Query, NULL, NULL)) &&
                Microvolts >= 1000000 && Microvolts <= 1400000)
            {
                CpuFreqOpps[Opp].Microvolts = Microvolts;
                LOG("%lu MHz at %lu uV from the registry\n", CpuFreqOpps[Opp].Mhz, Microvolts);
            }
        }
    }
    for (Index = 0; Index <= IRP_MJ_MAXIMUM_FUNCTION; ++Index)
        DriverObject->MajorFunction[Index] = CpuFreqDispatchOther;
    DriverObject->MajorFunction[IRP_MJ_PNP] = CpuFreqDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = CpuFreqDispatchPower;
    DriverObject->DriverExtension->AddDevice = CpuFreqAddDevice;
    return STATUS_SUCCESS;
}
