/*
 * PROJECT:     LiberNT Mali-G31 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali Bifrost hardware core: reset, power, interrupts, MMU address space and job slots
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "mali_hw.h"
#include <libernt/drivers/fdtdrv.h>

#define NDEBUG
#include <debug.h>

#define MALI_SLEEP_STEP_MS      1
#define MALI_SLEEP_LIMIT_MS     1000
#define MALI_STALL_LIMIT_US     10000
#define MALI_THREAD_PRIORITY    8
#define MALI_MIN_REGISTER_SPAN  (MALI_AS_COUNT_MAX * 0x40 + 0x2400)

static ULONG
MaliRead(_In_ PMALI_HW Hw, _In_ ULONG Offset)
{
    ASSERT(Hw->Registers != NULL);
    ASSERT(Offset + sizeof(ULONG) <= Hw->Length);
    return READ_REGISTER_ULONG((PULONG)(Hw->Registers + Offset));
}

static VOID
MaliWrite(_In_ PMALI_HW Hw, _In_ ULONG Offset, _In_ ULONG Value)
{
    ASSERT(Hw->Registers != NULL);
    ASSERT(Offset + sizeof(ULONG) <= Hw->Length);
    WRITE_REGISTER_ULONG((PULONG)(Hw->Registers + Offset), Value);
}

static VOID
MaliWrite64(_In_ PMALI_HW Hw, _In_ ULONG Offset, _In_ ULONGLONG Value)
{
    MaliWrite(Hw, Offset, (ULONG)Value);
    MaliWrite(Hw, Offset + sizeof(ULONG), (ULONG)(Value >> 32));
}

static BOOLEAN
MaliPollSleep(_In_ PMALI_HW Hw, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Expected)
{
    LARGE_INTEGER Delay;
    ULONG Elapsed;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    Delay.QuadPart = -10000LL * MALI_SLEEP_STEP_MS;
    for (Elapsed = 0; Elapsed <= MALI_SLEEP_LIMIT_MS; Elapsed += MALI_SLEEP_STEP_MS)
    {
        if ((MaliRead(Hw, Offset) & Mask) == Expected)
            return TRUE;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    return (MaliRead(Hw, Offset) & Mask) == Expected;
}

static BOOLEAN
MaliPollStall(_In_ PMALI_HW Hw, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Expected)
{
    ULONG Elapsed;

    for (Elapsed = 0; Elapsed < MALI_STALL_LIMIT_US; ++Elapsed)
    {
        if ((MaliRead(Hw, Offset) & Mask) == Expected)
            return TRUE;
        KeStallExecutionProcessor(1);
    }
    return (MaliRead(Hw, Offset) & Mask) == Expected;
}

static VOID
MaliMaskInterrupts(_In_ PMALI_HW Hw)
{
    MaliWrite(Hw, MALI_GPU_INT_MASK, 0);
    MaliWrite(Hw, MALI_JOB_INT_MASK, 0);
    MaliWrite(Hw, MALI_MMU_INT_MASK, 0);
}

static VOID
MaliUnmaskInterrupts(_In_ PMALI_HW Hw)
{
    ULONG JobMask = 0;
    ULONG Slot;

    for (Slot = 0; Slot < MALI_JS_COUNT_MAX; ++Slot)
    {
        if (Hw->Info.JsPresent & (1UL << Slot))
            JobMask |= MALI_JOB_INT_SLOT_MASK(Slot);
    }

    MaliWrite(Hw, MALI_GPU_INT_CLEAR, 0xFFFFFFFF);
    MaliWrite(Hw, MALI_JOB_INT_CLEAR, 0xFFFFFFFF);
    MaliWrite(Hw, MALI_MMU_INT_CLEAR, 0xFFFFFFFF);
    MaliWrite(Hw, MALI_GPU_INT_MASK, MALI_GPU_IRQ_ALL);
    MaliWrite(Hw, MALI_JOB_INT_MASK, JobMask);
    MaliWrite(Hw, MALI_MMU_INT_MASK, Hw->Info.AsPresent | (Hw->Info.AsPresent << 16));
}

static VOID
MaliReadInfo(_In_ PMALI_HW Hw)
{
    PMALI_GPU_INFO Info = &Hw->Info;

    Info->GpuId = MaliRead(Hw, MALI_GPU_ID);
    Info->L2Features = MaliRead(Hw, MALI_GPU_L2_FEATURES);
    Info->CoreFeatures = MaliRead(Hw, MALI_GPU_CORE_FEATURES);
    Info->TilerFeatures = MaliRead(Hw, MALI_GPU_TILER_FEATURES);
    Info->MemFeatures = MaliRead(Hw, MALI_GPU_MEM_FEATURES);
    Info->MmuFeatures = MaliRead(Hw, MALI_GPU_MMU_FEATURES);
    Info->AsPresent = MaliRead(Hw, MALI_GPU_AS_PRESENT);
    Info->JsPresent = MaliRead(Hw, MALI_GPU_JS_PRESENT);
    Info->ThreadMaxThreads = MaliRead(Hw, MALI_GPU_THREAD_MAX_THREADS);
    Info->ThreadFeatures = MaliRead(Hw, MALI_GPU_THREAD_FEATURES);
    Info->ThreadMaxWorkgroup = MaliRead(Hw, MALI_GPU_THREAD_MAX_WORKGROUP);
    Info->ThreadMaxBarrier = MaliRead(Hw, MALI_GPU_THREAD_MAX_BARRIER);
    for (ULONG i = 0; i < 4; i++)
        Info->TextureFeatures[i] = MaliRead(Hw, MALI_GPU_TEXTURE_FEATURES(i));
    Info->AfbcFeatures = MaliRead(Hw, MALI_GPU_AFBC_FEATURES);
    Info->ShaderPresent = MaliRead(Hw, MALI_GPU_SHADER_PRESENT_LO);
    Info->TilerPresent = MaliRead(Hw, MALI_GPU_TILER_PRESENT_LO);
    Info->L2Present = MaliRead(Hw, MALI_GPU_L2_PRESENT_LO);
}

static NTSTATUS
MaliSoftReset(_In_ PMALI_HW Hw)
{
    ASSERT(Hw->Registers != NULL);
    MaliMaskInterrupts(Hw);
    MaliWrite(Hw, MALI_GPU_INT_CLEAR, 0xFFFFFFFF);
    MaliWrite(Hw, MALI_GPU_CMD, MALI_GPU_CMD_SOFT_RESET);
    if (!MaliPollSleep(Hw, MALI_GPU_INT_RAWSTAT, MALI_GPU_IRQ_RESET_COMPLETED, MALI_GPU_IRQ_RESET_COMPLETED))
        return STATUS_IO_TIMEOUT;
    MaliWrite(Hw, MALI_GPU_INT_CLEAR, 0xFFFFFFFF);
    Hw->Powered = FALSE;
    return STATUS_SUCCESS;
}

static BOOLEAN
MaliPollAny(_In_ PMALI_HW Hw, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Expected, _In_ BOOLEAN Atomic)
{
    return Atomic ? MaliPollStall(Hw, Offset, Mask, Expected) : MaliPollSleep(Hw, Offset, Mask, Expected);
}

static NTSTATUS
MaliPowerOnDomain(
    _In_ PMALI_HW Hw,
    _In_ ULONG PwrOn,
    _In_ ULONG Ready,
    _In_ ULONG Trans,
    _In_ ULONG Present,
    _In_ BOOLEAN Atomic)
{
    if (!Present)
        return STATUS_SUCCESS;
    MaliWrite64(Hw, PwrOn, Present);
    if (!MaliPollAny(Hw, Ready, Present, Present, Atomic) || MaliRead(Hw, Trans) != 0)
        return STATUS_IO_TIMEOUT;
    return STATUS_SUCCESS;
}

static NTSTATUS
MaliPowerOn(_In_ PMALI_HW Hw, _In_ BOOLEAN Atomic)
{
    NTSTATUS Status;

    ASSERT(Hw->Registers != NULL);
    Status = MaliPowerOnDomain(Hw, MALI_L2_PWRON_LO, MALI_L2_READY_LO, MALI_L2_PWRTRANS_LO, Hw->Info.L2Present, Atomic);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MaliPowerOnDomain(Hw, MALI_TILER_PWRON_LO, MALI_TILER_READY_LO, MALI_TILER_PWRTRANS_LO,
                               Hw->Info.TilerPresent, Atomic);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MaliPowerOnDomain(Hw, MALI_SHADER_PWRON_LO, MALI_SHADER_READY_LO, MALI_SHADER_PWRTRANS_LO,
                               Hw->Info.ShaderPresent, Atomic);
    if (NT_SUCCESS(Status))
        Hw->Powered = TRUE;
    return Status;
}

static VOID
MaliPowerOff(_In_ PMALI_HW Hw, _In_ BOOLEAN Atomic)
{
    ASSERT(Hw->Registers != NULL);
    if (!Hw->Powered)
        return;
    MaliWrite64(Hw, MALI_SHADER_PWROFF_LO, Hw->Info.ShaderPresent);
    MaliPollAny(Hw, MALI_SHADER_PWRTRANS_LO, 0xFFFFFFFF, 0, Atomic);
    MaliWrite64(Hw, MALI_TILER_PWROFF_LO, Hw->Info.TilerPresent);
    MaliPollAny(Hw, MALI_TILER_PWRTRANS_LO, 0xFFFFFFFF, 0, Atomic);
    MaliWrite64(Hw, MALI_L2_PWROFF_LO, Hw->Info.L2Present);
    MaliPollAny(Hw, MALI_L2_PWRTRANS_LO, 0xFFFFFFFF, 0, Atomic);
    Hw->Powered = FALSE;
}

static NTSTATUS
MaliBringUp(_In_ PMALI_HW Hw)
{
    NTSTATUS Status;

    Status = MaliSoftReset(Hw);
    if (!NT_SUCCESS(Status))
        return Status;
    MaliWrite(Hw, MALI_GPU_PWR_KEY, MALI_GPU_PWR_KEY_UNLOCK);
    MaliWrite(Hw, MALI_GPU_PWR_OVERRIDE1, MALI_GPU_PWR_OVERRIDE1_AMLOGIC);
    Status = MaliPowerOn(Hw, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;
    MaliUnmaskInterrupts(Hw);
    return STATUS_SUCCESS;
}

static ULONG
MaliSocRead(_In_ PUCHAR Base, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Offset));
}

static VOID
MaliSocWrite(_In_ PUCHAR Base, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Offset), Value);
}

struct _MALI_SOC
{
    ULONGLONG GpuBase;
    ULONG GpuLength;
    ULONGLONG ClockBase;
    ULONG ClockLength;
    ULONG GpuClock;
    ULONG PllGates;
    ULONGLONG ResetBase;
    NTSTATUS (*PowerUp)(_Inout_ PMALI_HW Hw);
};

typedef struct _MALI_OPP
{
    ULONG Parent;
    ULONG Divider;
} MALI_OPP;

static const MALI_OPP MaliOpp[MALI_HW_LEVEL_COUNT] = {
    { MALI_SOC_CLK_PARENT_FCLK_DIV4, 3 },  /* 125 MHz */
    { MALI_SOC_CLK_PARENT_FCLK_DIV4, 1 },  /* 250 MHz */
    { MALI_SOC_CLK_PARENT_FCLK_DIV7, 0 },  /* 285.7 MHz */
    { MALI_SOC_CLK_PARENT_FCLK_DIV5, 0 },  /* 400 MHz */
    { MALI_SOC_CLK_PARENT_FCLK_DIV4, 0 },  /* 500 MHz */
    { MALI_SOC_CLK_PARENT_FCLK_DIV3, 0 },  /* 666.7 MHz */
    { MALI_SOC_CLK_PARENT_FCLK_DIV2P5, 0 } /* 800 MHz */
};

static ULONG
MaliFclkGate(_In_ ULONG Parent)
{
    switch (Parent)
    {
        case MALI_SOC_CLK_PARENT_FCLK_DIV2P5:
            return MALI_SOC_FCLK_DIV2P5_GATE;
        case MALI_SOC_CLK_PARENT_FCLK_DIV3:
            return MALI_SOC_FCLK_DIV3_GATE;
        case MALI_SOC_CLK_PARENT_FCLK_DIV4:
            return MALI_SOC_FCLK_DIV4_GATE;
        case MALI_SOC_CLK_PARENT_FCLK_DIV5:
            return MALI_SOC_FCLK_DIV5_GATE;
        default:
            ASSERT(Parent == MALI_SOC_CLK_PARENT_FCLK_DIV7);
            return MALI_SOC_FCLK_DIV7_GATE;
    }
}

static VOID
MaliSocSetClock(_Inout_ PMALI_HW Hw, _In_ ULONG Level)
{
    ULONG Clk;
    ULONG Gate;
    ULONG SelShift;
    ULONG DivShift;
    BOOLEAN FromSecond;

    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    ASSERT(Level < MALI_HW_LEVEL_COUNT);
    ASSERT(Hw->Hhi != NULL);

    /* Program the idle one of the two glitch-free clock branches, then switch the mux */
    MaliSocWrite(
        Hw->Hhi,
        Hw->Soc->PllGates,
        MaliSocRead(Hw->Hhi, Hw->Soc->PllGates) | MaliFclkGate(MaliOpp[Level].Parent));
    Clk = MaliSocRead(Hw->Hhi, Hw->Soc->GpuClock);
    FromSecond = (Clk & MALI_SOC_CLK_MUX_SELECT) != 0;
    if (FromSecond)
    {
        SelShift = MALI_SOC_CLK0_SEL_SHIFT;
        DivShift = MALI_SOC_CLK0_DIV_SHIFT;
        Gate = MALI_SOC_CLK0_GATE;
    }
    else
    {
        SelShift = MALI_SOC_CLK1_SEL_SHIFT;
        DivShift = MALI_SOC_CLK1_DIV_SHIFT;
        Gate = MALI_SOC_CLK1_GATE;
    }
    /*
     * The branch switch is glitch free only while the branch being left is clocked: its edges complete the
     * hand-over.  At power-up the active branch (0) is gated off, so switching away from it leaves the GPU without
     * a clock and its registers never answer.  Program the active branch in place in that case.
     */
    if (!(Clk & (FromSecond ? MALI_SOC_CLK1_GATE : MALI_SOC_CLK0_GATE)))
    {
        ULONG ActiveSel = FromSecond ? MALI_SOC_CLK1_SEL_SHIFT : MALI_SOC_CLK0_SEL_SHIFT;
        ULONG ActiveDiv = FromSecond ? MALI_SOC_CLK1_DIV_SHIFT : MALI_SOC_CLK0_DIV_SHIFT;
        ULONG ActiveGate = FromSecond ? MALI_SOC_CLK1_GATE : MALI_SOC_CLK0_GATE;

        Clk &= ~((MALI_SOC_CLK_SEL_MASK << ActiveSel) | (MALI_SOC_CLK_DIV_MASK << ActiveDiv) | ActiveGate);
        Clk |= (MaliOpp[Level].Parent << ActiveSel) | (MaliOpp[Level].Divider << ActiveDiv);
        MaliSocWrite(Hw->Hhi, Hw->Soc->GpuClock, Clk);
        KeStallExecutionProcessor(1000);
        MaliSocWrite(Hw->Hhi, Hw->Soc->GpuClock, Clk | ActiveGate);
        KeStallExecutionProcessor(100);
        Hw->Level = Level;
        return;
    }
    Clk &= ~((MALI_SOC_CLK_SEL_MASK << SelShift) | (MALI_SOC_CLK_DIV_MASK << DivShift) | Gate);
    Clk |= (MaliOpp[Level].Parent << SelShift) | (MaliOpp[Level].Divider << DivShift);
    MaliSocWrite(Hw->Hhi, Hw->Soc->GpuClock, Clk);
    Clk |= Gate;
    MaliSocWrite(Hw->Hhi, Hw->Soc->GpuClock, Clk);
    KeStallExecutionProcessor(100);
    if (FromSecond)
        Clk &= ~MALI_SOC_CLK_MUX_SELECT;
    else
        Clk |= MALI_SOC_CLK_MUX_SELECT;
    MaliSocWrite(Hw->Hhi, Hw->Soc->GpuClock, Clk);
    KeStallExecutionProcessor(100);
    Hw->Level = Level;
}

VOID
MaliHwSetLevel(_Inout_ PMALI_HW Hw, _In_ ULONG Level)
{
    if (Hw->Hhi == NULL || Level >= MALI_HW_LEVEL_COUNT || Level == Hw->Level)
        return;
    MaliSocSetClock(Hw, Level);
}

static VOID
MaliSocSleepMs(_In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * (LONGLONG)Milliseconds;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static NTSTATUS
MaliSm1PowerUp(_Inout_ PMALI_HW Hw)
{
    /*
     * The GPU sits in its own power domain that the firmware leaves off (Android's driver powers it).  Same order
     * as the Linux meson-ee-pwrc driver: lift the sleep bit, power the memories, then drop the isolation.
     * AO_RTI_GEN_PWR_SLEEP0/ISO0 bit 18 and HHI_MEM_PD_REG0 bits 29:26 were found by comparing a working
     * Android with this driver's state.
     */
    {
        PHYSICAL_ADDRESS AoAddress;
        PUCHAR Ao;

        AoAddress.QuadPart = MALI_SOC_AO_BASE;
        Ao = MmMapIoSpace(AoAddress, MALI_SOC_AO_LENGTH, MmNonCached);
        if (Ao == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        MaliSocWrite(Ao, MALI_SOC_AO_PWR_SLEEP0, MaliSocRead(Ao, MALI_SOC_AO_PWR_SLEEP0) & ~MALI_SOC_AO_GPU_BIT);
        MaliSocSleepMs(10);
        MaliSocWrite(Hw->Hhi, MALI_SOC_HHI_MEM_PD_REG0,
                     MaliSocRead(Hw->Hhi, MALI_SOC_HHI_MEM_PD_REG0) & ~MALI_SOC_GPU_MEM_PD_MASK);
        MaliSocSleepMs(10);
        /* meson-ee-pwrc: assert the domain's resets, drop the isolation, deassert (done by the release below) */
        MaliSocWrite(Hw->Reset, MALI_SOC_RESET_LEVEL0,
                     MaliSocRead(Hw->Reset, MALI_SOC_RESET_LEVEL0) & ~MALI_SOC_RESET0_BIT);
        MaliSocWrite(Hw->Reset, MALI_SOC_RESET_LEVEL2,
                     MaliSocRead(Hw->Reset, MALI_SOC_RESET_LEVEL2) & ~MALI_SOC_RESET2_BIT);
        MaliSocSleepMs(10);
        MaliSocWrite(Ao, MALI_SOC_AO_PWR_ISO0, MaliSocRead(Ao, MALI_SOC_AO_PWR_ISO0) & ~MALI_SOC_AO_GPU_BIT);
        MaliSocSleepMs(10);
        MmUnmapIoSpace(Ao, MALI_SOC_AO_LENGTH);
    }

    /* Reset lines are active low: setting the level bit releases the block */
    MaliSocWrite(Hw->Reset, MALI_SOC_RESET_LEVEL0, MaliSocRead(Hw->Reset, MALI_SOC_RESET_LEVEL0) | MALI_SOC_RESET0_BIT);
    MaliSocWrite(Hw->Reset, MALI_SOC_RESET_LEVEL2, MaliSocRead(Hw->Reset, MALI_SOC_RESET_LEVEL2) | MALI_SOC_RESET2_BIT);

    MaliSocSleepMs(10);
    MaliSocSetClock(Hw, 2); /* 285.7 MHz (fclk_div7), the vendor driver's lowest working point */
    MaliSocSleepMs(20);
    return STATUS_SUCCESS;
}

/* No power domain here: the GPU shares the always-on supply of the SoC */
static NTSTATUS
MaliSc2PowerUp(_Inout_ PMALI_HW Hw)
{
    MaliSocWrite(Hw->Hhi, MALI_SC2_CLOCK_GATES0,
                 MaliSocRead(Hw->Hhi, MALI_SC2_CLOCK_GATES0) | MALI_SC2_GPU_CLOCK_GATE);
    MaliSocSetClock(Hw, 2);
    MaliSocWrite(Hw->Hhi, MALI_SC2_RESET1_MASK,
                 MaliSocRead(Hw->Hhi, MALI_SC2_RESET1_MASK) & ~MALI_SC2_RESET1_GPU);
    MaliSocWrite(Hw->Hhi, MALI_SC2_RESET1_LEVEL,
                 MaliSocRead(Hw->Hhi, MALI_SC2_RESET1_LEVEL) & ~MALI_SC2_RESET1_GPU);
    MaliSocWrite(Hw->Hhi, MALI_SC2_RESET1_LEVEL,
                 MaliSocRead(Hw->Hhi, MALI_SC2_RESET1_LEVEL) | MALI_SC2_RESET1_GPU | MALI_SC2_RESET1_GPU_APB);
    MaliSocSleepMs(10);
    return STATUS_SUCCESS;
}

static const MALI_SOC MaliSm1 =
{
    0xFFE40000ULL, 0x40000,
    MALI_SOC_HHI_BASE, MALI_SOC_HHI_LENGTH, MALI_SOC_HHI_MALI_CLK_CNTL, MALI_SOC_HHI_FIX_PLL_CNTL1,
    MALI_SOC_RESET_BASE, MaliSm1PowerUp
};

static const MALI_SOC MaliSc2 =
{
    0xFE400000ULL, 0x4000,
    MALI_SC2_BASE, MALI_SC2_LENGTH, MALI_SC2_MALI_CLK_CTRL, MALI_SC2_FIXPLL_CTRL1,
    0, MaliSc2PowerUp
};

static const MALI_SOC *
MaliFindSoc(VOID)
{
    FDT_DRIVER_TREE Tree;
    NTSTATUS Status;

    Status = FdtDriverOpenByCompatible("amlogic,sc2", &Tree);
    if (Status == STATUS_NOT_FOUND)
        return &MaliSm1;
    if (!NT_SUCCESS(Status))
        return NULL;
    FdtDriverClose(&Tree);
    return &MaliSc2;
}

static NTSTATUS
MaliSocPowerUp(_Inout_ PMALI_HW Hw)
{
    PHYSICAL_ADDRESS Address;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Hw->Hhi == NULL && Hw->Reset == NULL);

    Address.QuadPart = Hw->Soc->ClockBase;
    Hw->Hhi = MmMapIoSpace(Address, Hw->Soc->ClockLength, MmNonCached);
    if (Hw->Hhi == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Hw->Soc->ResetBase != 0)
    {
        Address.QuadPart = Hw->Soc->ResetBase;
        Hw->Reset = MmMapIoSpace(Address, MALI_SOC_RESET_LENGTH, MmNonCached);
        if (Hw->Reset == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    return Hw->Soc->PowerUp(Hw);
}

static VOID
MaliSocUnmap(_Inout_ PMALI_HW Hw)
{
    if (Hw->Hhi != NULL)
        MmUnmapIoSpace(Hw->Hhi, Hw->Soc->ClockLength);
    if (Hw->Reset != NULL)
        MmUnmapIoSpace(Hw->Reset, MALI_SOC_RESET_LENGTH);
    Hw->Hhi = NULL;
    Hw->Reset = NULL;
}

NTSTATUS
MaliHwStart(
    _Inout_ PMALI_HW Hw)
{
    PHYSICAL_ADDRESS Base;
    const MALI_SOC *Soc;
    NTSTATUS Status;
    ULONG VaBits;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Hw->Registers == NULL);

    Soc = MaliFindSoc();
    if (Soc == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    ASSERT(Soc->GpuLength >= MALI_MIN_REGISTER_SPAN);
    RtlZeroMemory(Hw, sizeof(*Hw));
    Hw->Soc = Soc;
    Base.QuadPart = Soc->GpuBase;
    Hw->Registers = MmMapIoSpace(Base, Soc->GpuLength, MmNonCached);
    if (Hw->Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Hw->Length = Soc->GpuLength;

    Status = MaliSocPowerUp(Hw);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Hw->Info.GpuId = MaliRead(Hw, MALI_GPU_ID);
    if (Hw->Info.GpuId == 0 || Hw->Info.GpuId == 0xFFFFFFFF)
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Fail;
    }
    Status = MaliSoftReset(Hw);
    if (!NT_SUCCESS(Status))
        goto Fail;
    MaliReadInfo(Hw);

    VaBits = Hw->Info.MmuFeatures & 0xFF;
    if (VaBits < MALI_GPU_VA_BITS || (Hw->Info.AsPresent & ((1UL << MALI_JOB_SLOT_COUNT) - 1)) != ((1UL << MALI_JOB_SLOT_COUNT) - 1) ||
        Hw->Info.JsPresent == 0 || Hw->Info.ShaderPresent == 0)
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Fail;
    }

    Status = MaliBringUp(Hw);
    if (!NT_SUCCESS(Status))
        goto Fail;
    DPRINT1("MALI-G31: GPU_ID 0x%08lx shaders 0x%lx slots 0x%lx\n", Hw->Info.GpuId, Hw->Info.ShaderPresent,
            Hw->Info.JsPresent);
    return STATUS_SUCCESS;

Fail:
    MaliHwStop(Hw);
    return Status;
}

VOID
MaliHwStop(_Inout_ PMALI_HW Hw)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Hw->Registers == NULL)
        return;
    MaliMaskInterrupts(Hw);
    MaliPowerOff(Hw, FALSE);
    MaliSocUnmap(Hw);
    MmUnmapIoSpace(Hw->Registers, Hw->Length);
    Hw->Registers = NULL;
    Hw->Length = 0;
}

NTSTATUS
MaliHwPowerOn(_Inout_ PMALI_HW Hw)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    ASSERT(Hw->Registers != NULL);
    if (Hw->Powered)
        return STATUS_SUCCESS;
    return MaliPowerOn(Hw, TRUE);
}

VOID
MaliHwPowerOff(_Inout_ PMALI_HW Hw)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    ASSERT(Hw->Registers != NULL);
    MaliPowerOff(Hw, TRUE);
}

VOID
MaliHwPerfEnable(_Inout_ PMALI_HW Hw, _In_ ULONG As, _In_ ULONG SetSel, _In_reads_(4) const ULONG *Masks)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    ASSERT(Hw->Powered);
    MaliWrite(Hw, MALI_GPU_PRFCNT_JM_EN, Masks[MALI_PERF_MASK_JM]);
    MaliWrite(Hw, MALI_GPU_PRFCNT_SHADER_EN, Masks[MALI_PERF_MASK_SHADER]);
    MaliWrite(Hw, MALI_GPU_PRFCNT_MMU_L2_EN, Masks[MALI_PERF_MASK_L2]);
    MaliWrite(Hw, MALI_GPU_PRFCNT_TILER_EN, Masks[MALI_PERF_MASK_TILER]);
    MaliWrite(Hw, MALI_GPU_PERFCNT_CFG,
              MALI_PERFCNT_CFG_AS(As) | MALI_PERFCNT_CFG_SETSEL(SetSel) | MALI_PERFCNT_CFG_MODE_MANUAL);
}

VOID
MaliHwPerfDisable(_Inout_ PMALI_HW Hw)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    MaliWrite(Hw, MALI_GPU_PERFCNT_CFG, MALI_PERFCNT_CFG_MODE_OFF);
    MaliWrite(Hw, MALI_GPU_PRFCNT_JM_EN, 0);
    MaliWrite(Hw, MALI_GPU_PRFCNT_SHADER_EN, 0);
    MaliWrite(Hw, MALI_GPU_PRFCNT_MMU_L2_EN, 0);
    MaliWrite(Hw, MALI_GPU_PRFCNT_TILER_EN, 0);
}

VOID
MaliHwPerfSample(_Inout_ PMALI_HW Hw, _In_ ULONGLONG GpuVa)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    MaliWrite64(Hw, MALI_GPU_PERFCNT_BASE_LO, GpuVa);
    MaliWrite(Hw, MALI_GPU_INT_CLEAR, MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE | MALI_GPU_IRQ_CLEAN_CACHES_DONE);
    InterlockedAnd(&Hw->GpuPending, ~(LONG)(MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE | MALI_GPU_IRQ_CLEAN_CACHES_DONE));
    MaliWrite(Hw, MALI_GPU_CMD, MALI_GPU_CMD_PERFCNT_SAMPLE);
}

VOID
MaliHwCleanCaches(_Inout_ PMALI_HW Hw)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    MaliWrite(Hw, MALI_GPU_CMD, MALI_GPU_CMD_CLEAN_CACHES);
}

NTSTATUS
MaliHwReset(_Inout_ PMALI_HW Hw)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Hw->Registers != NULL);
    return MaliBringUp(Hw);
}

BOOLEAN
MaliHwInterrupt(_Inout_ PMALI_HW Hw)
{
    ULONG Gpu;
    ULONG Job;
    ULONG Mmu;

    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);
    if (Hw->Registers == NULL)
        return FALSE;
    Gpu = MaliRead(Hw, MALI_GPU_INT_STAT);
    Job = MaliRead(Hw, MALI_JOB_INT_STAT);
    Mmu = MaliRead(Hw, MALI_MMU_INT_STAT);
    if ((Gpu | Job | Mmu) == 0)
        return FALSE;
    if (Gpu)
    {
        MaliWrite(Hw, MALI_GPU_INT_CLEAR, Gpu);
        InterlockedOr(&Hw->GpuPending, (LONG)Gpu);
    }
    if (Job)
    {
        MaliWrite(Hw, MALI_JOB_INT_CLEAR, Job);
        InterlockedOr(&Hw->JobPending, (LONG)Job);
    }
    if (Mmu)
    {
        MaliWrite(Hw, MALI_MMU_INT_CLEAR, Mmu);
        InterlockedOr(&Hw->MmuPending, (LONG)Mmu);
    }
    return TRUE;
}

VOID
MaliHwPollRaw(_Inout_ PMALI_HW Hw)
{
    ULONG Job;
    ULONG Mmu;

    if (Hw->Registers == NULL)
        return;
    Job = MaliRead(Hw, MALI_JOB_INT_RAWSTAT);
    Mmu = MaliRead(Hw, MALI_MMU_INT_RAWSTAT);
    if (Job)
    {
        MaliWrite(Hw, MALI_JOB_INT_CLEAR, Job);
        InterlockedOr(&Hw->JobPending, (LONG)Job);
    }
    if (Mmu)
    {
        MaliWrite(Hw, MALI_MMU_INT_CLEAR, Mmu);
        InterlockedOr(&Hw->MmuPending, (LONG)Mmu);
    }
}

BOOLEAN
MaliHwPollGpu(_Inout_ PMALI_HW Hw)
{
    ULONG Gpu;

    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    if (Hw->Registers == NULL)
        return FALSE;
    Gpu = MaliRead(Hw, MALI_GPU_INT_RAWSTAT);
    if (Gpu == 0)
        return FALSE;
    MaliWrite(Hw, MALI_GPU_INT_CLEAR, Gpu);
    InterlockedOr(&Hw->GpuPending, (LONG)Gpu);
    return TRUE;
}

ULONG
MaliHwTakeJobEvents(_Inout_ PMALI_HW Hw)
{
    return (ULONG)InterlockedExchange(&Hw->JobPending, 0);
}

ULONG
MaliHwTakeMmuEvents(_Inout_ PMALI_HW Hw)
{
    return (ULONG)InterlockedExchange(&Hw->MmuPending, 0);
}

ULONG
MaliHwTakeGpuEvents(_Inout_ PMALI_HW Hw)
{
    return (ULONG)InterlockedExchange(&Hw->GpuPending, 0);
}

static NTSTATUS
MaliAsCommand(_In_ PMALI_HW Hw, _In_ ULONG As, _In_ ULONG Command)
{
    ASSERT(As < MALI_AS_COUNT_MAX);
    if (!MaliPollStall(Hw, MALI_AS_STATUS(As), MALI_AS_STATUS_ACTIVE, 0))
        return STATUS_IO_TIMEOUT;
    MaliWrite(Hw, MALI_AS_COMMAND(As), Command);
    return MaliPollStall(Hw, MALI_AS_STATUS(As), MALI_AS_STATUS_ACTIVE, 0) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static NTSTATUS
MaliAsFlushAll(_In_ PMALI_HW Hw, _In_ ULONG As)
{
    NTSTATUS Status;

    MaliWrite64(Hw, MALI_AS_LOCKADDR_LO(As), MALI_AS_LOCK_REGION_ALL);
    Status = MaliAsCommand(Hw, As, MALI_AS_COMMAND_LOCK);
    if (NT_SUCCESS(Status))
        Status = MaliAsCommand(Hw, As, MALI_AS_COMMAND_FLUSH_MEM);
    return Status;
}

NTSTATUS
MaliHwAsProgram(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG As,
    _In_ ULONGLONG TransTab)
{
    ULONGLONG TransCfg;
    NTSTATUS Status;

    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    if (As >= MALI_AS_COUNT_MAX || !(Hw->Info.AsPresent & (1UL << As)) || (TransTab & 0xFFF) != 0)
        return STATUS_INVALID_PARAMETER;

    TransCfg = MALI_AS_TRANSCFG_ADRMODE_AARCH64_4K |
               MALI_AS_TRANSCFG_INA_BITS(55 - MALI_GPU_VA_BITS) |
               MALI_AS_TRANSCFG_OUTA_BITS((Hw->Info.MmuFeatures >> 8) & 0xFF) |
               MALI_AS_TRANSCFG_PTW_MEMATTR_NC |
               MALI_AS_TRANSCFG_PTW_SH_OS;

    Status = MaliAsFlushAll(Hw, As);
    if (!NT_SUCCESS(Status))
        return Status;
    MaliWrite64(Hw, MALI_AS_TRANSTAB_LO(As), TransTab);
    MaliWrite64(
        Hw,
        MALI_AS_MEMATTR_LO(As),
        (MALI_AS_MEMATTR_NONCACHEABLE * 0x0101010101010101ULL & ~(0xFFULL << (8 * MALI_ATTR_INDEX_WRITEBACK))) |
            (MALI_AS_MEMATTR_WRITEBACK_IMPL << (8 * MALI_ATTR_INDEX_WRITEBACK)));
    MaliWrite64(Hw, MALI_AS_TRANSCFG_LO(As), TransCfg);
    Status = MaliAsCommand(Hw, As, MALI_AS_COMMAND_UPDATE);
    if (!NT_SUCCESS(Status))
        return Status;
    return MaliAsFlushAll(Hw, As);
}

NTSTATUS
MaliHwAsDisable(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG As)
{
    NTSTATUS Status;

    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    if (As >= MALI_AS_COUNT_MAX || !(Hw->Info.AsPresent & (1UL << As)))
        return STATUS_INVALID_PARAMETER;
    Status = MaliAsFlushAll(Hw, As);
    if (!NT_SUCCESS(Status))
        return Status;
    MaliWrite64(Hw, MALI_AS_MEMATTR_LO(As), 0);
    MaliWrite64(Hw, MALI_AS_TRANSCFG_LO(As), MALI_AS_TRANSCFG_ADRMODE_UNMAPPED);
    return MaliAsCommand(Hw, As, MALI_AS_COMMAND_UPDATE);
}

NTSTATUS
MaliHwStartJob(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG Slot,
    _In_ ULONG As,
    _In_ ULONGLONG JobChain)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    if (!Hw->Powered || Slot >= MALI_JS_COUNT_MAX || !(Hw->Info.JsPresent & (1UL << Slot)) ||
        As >= MALI_AS_COUNT_MAX || JobChain == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (MaliRead(Hw, MALI_JS_REG(Slot, MALI_JS_COMMAND_NEXT)) != 0)
        return STATUS_DEVICE_BUSY;

    MaliWrite64(Hw, MALI_JS_REG(Slot, MALI_JS_HEAD_NEXT_LO), JobChain);
    MaliWrite64(Hw, MALI_JS_REG(Slot, MALI_JS_AFFINITY_NEXT_LO), Hw->Info.ShaderPresent);
    MaliWrite(Hw, MALI_JS_REG(Slot, MALI_JS_CONFIG_NEXT),
              MALI_JS_CONFIG_AS(As) | MALI_JS_CONFIG_THREAD_PRI(MALI_THREAD_PRIORITY) |
                  MALI_JS_CONFIG_START_FLUSH_CLEAN_INV | MALI_JS_CONFIG_END_FLUSH_CLEAN_INV);
    KeMemoryBarrier();
    MaliWrite(Hw, MALI_JS_REG(Slot, MALI_JS_COMMAND_NEXT), MALI_JS_COMMAND_START);
    return STATUS_SUCCESS;
}

VOID
MaliHwStopJob(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG Slot,
    _In_ BOOLEAN Hard)
{
    ASSERT(Slot < MALI_JS_COUNT_MAX);
    MaliWrite(Hw, MALI_JS_REG(Slot, MALI_JS_COMMAND), Hard ? MALI_JS_COMMAND_HARD_STOP : MALI_JS_COMMAND_SOFT_STOP);
}

VOID
MaliHwCancelNext(
    _Inout_ PMALI_HW Hw,
    _In_ ULONG Slot)
{
    ASSERT(Slot < MALI_JS_COUNT_MAX);
    MaliWrite(Hw, MALI_JS_REG(Slot, MALI_JS_COMMAND_NEXT), 0);
}

ULONG
MaliHwJobStatus(
    _In_ PMALI_HW Hw,
    _In_ ULONG Slot)
{
    ASSERT(Slot < MALI_JS_COUNT_MAX);
    return MaliRead((PMALI_HW)Hw, MALI_JS_REG(Slot, MALI_JS_STATUS));
}
