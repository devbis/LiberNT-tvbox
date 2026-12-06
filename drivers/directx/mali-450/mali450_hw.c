/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali-450 (Utgard) hardware core: SoC bring-up, L2, MMUs, GP and PP job start and interrupts
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "mali450_hw.h"

#define NDEBUG
#include <debug.h>

#define M450_POLL_ITERATIONS    2000UL
#define M450_ALL_BITS           0xFFFFFFFFUL

static ULONG
M450Read(_In_ const M450_HW *Hw, _In_ ULONG Offset)
{
    ASSERT(Hw->Registers != NULL && Offset < Hw->Length);
    return READ_REGISTER_ULONG((PULONG)(Hw->Registers + Offset));
}

static VOID
M450Write(_In_ const M450_HW *Hw, _In_ ULONG Offset, _In_ ULONG Value)
{
    ASSERT(Hw->Registers != NULL && Offset < Hw->Length);
    WRITE_REGISTER_ULONG((PULONG)(Hw->Registers + Offset), Value);
}

static BOOLEAN
M450Wait(_In_ const M450_HW *Hw, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Value)
{
    ULONG Count;

    for (Count = 0; Count < M450_POLL_ITERATIONS; ++Count)
    {
        if ((M450Read(Hw, Offset) & Mask) == Value)
            return TRUE;
        KeStallExecutionProcessor(5);
    }
    return FALSE;
}

/* Rockchip CRU registers carry write-enable bits in the upper half-word */
static VOID
M450CruWrite(_In_ PUCHAR Cru, _In_ ULONG Offset, _In_ ULONG Bits, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Cru + Offset), (Bits << 16) | (Value & Bits));
}

/*
 * Changes aclk_gpu_pre at run time (GPU idle, caller holds the fence lock). The divider goes to /4 first, then the
 * source changes, then the final divider is set, so the clock never jumps from one source straight to a fast rate.
 */
NTSTATUS
M450SetGpuClock(_Inout_ PM450_HW Hw, _In_ ULONG Mux, _In_ ULONG Div, _Out_ PULONG Before, _Out_ PULONG After)
{
    if (Hw->Cru == NULL)
        return STATUS_DEVICE_NOT_READY;
    *Before = READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x1B0));
    *After = *Before;
    if (Div > 31 || (Mux > 3 && Mux != 0xFFFFFFFFUL))
        return STATUS_INVALID_PARAMETER;   /* also the way to just read the register */
    M450CruWrite(Hw->Cru, 0x1B0, 0x1F, 3);
    KeStallExecutionProcessor(20);
    if (Mux != 0xFFFFFFFFUL)
    {
        M450CruWrite(Hw->Cru, 0x1B0, 0xC0, Mux << 6);
        KeStallExecutionProcessor(20);
    }
    M450CruWrite(Hw->Cru, 0x1B0, 0x1F, Div);
    KeStallExecutionProcessor(20);
    *After = READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x1B0));
    return STATUS_SUCCESS;
}

/*
 * Moves CPLL from 594 to 1188 MHz without changing the rate of anything that runs from it: 1188 is exactly twice 594,
 * so every CPLL user keeps its rate when its divider is doubled, and CPLL/3 (396 MHz) or CPLL/4 (297 MHz) is then
 * available to the GPU (the Android kernel of this board gets 400 MHz from a 1200 MHz CPLL the same way). The table
 * lists the clocks whose mux can select CPLL (CLKSEL_CON index, mux shift/width, the mux value meaning CPLL, divider
 * shift/width), taken from the Linux clk-rk3328 driver. The SD card runs from xin24m and the eMMC from GPLL, so
 * storage is not touched; the display blinks while the PLL relocks. Nothing is written unless every divider fits.
 */
static const struct
{
    UCHAR Con, MuxShift, MuxWidth, CpllVal, DivShift, DivWidth;
} M450CpllUsers[] = {
    { 21, 15, 1, 0, 8, 5 },   /* clk_tsp */
    {  6, 15, 1, 0, 0, 7 },   /* clk_i2s0_div */
    {  8, 15, 1, 0, 0, 7 },   /* clk_i2s1_div */
    { 10, 15, 1, 0, 0, 7 },   /* clk_i2s2_div */
    { 12, 15, 1, 0, 0, 7 },   /* clk_spdif_div */
    { 14, 12, 2, 0, 0, 7 },   /* clk_uart0_div */
    { 16, 12, 2, 0, 0, 7 },   /* clk_uart1_div */
    { 18, 12, 2, 0, 0, 7 },   /* clk_uart2_div */
    { 34,  7, 1, 0, 0, 7 },   /* clk_i2c0 */
    { 34, 15, 1, 0, 8, 7 },   /* clk_i2c1 */
    { 35,  7, 1, 0, 0, 7 },   /* clk_i2c2 */
    { 35, 15, 1, 0, 8, 7 },   /* clk_i2c3 */
    { 24,  7, 1, 0, 0, 7 },   /* clk_spi */
    { 24, 15, 1, 0, 8, 7 },   /* clk_pwm */
    { 52,  6, 2, 0, 0, 6 },   /* clk_wifi */
    { 48,  6, 2, 0, 0, 5 },   /* aclk_rkvdec_pre */
    { 51,  6, 2, 0, 0, 5 },   /* aclk_rkvenc */
    { 51, 14, 2, 0, 8, 5 },   /* sclk_venc_core */
    { 52, 14, 2, 0, 8, 5 },   /* sclk_venc_dsp */
    { 37,  6, 2, 0, 0, 5 },   /* aclk_vio_pre */
    { 39,  6, 2, 0, 0, 5 },   /* aclk_vop_pre */
    { 40,  0, 1, 1, 8, 8 },   /* dclk_lcdc_src */
    { 31,  8, 2, 0, 0, 8 },   /* clk_sdio */
    { 45,  7, 1, 0, 0, 7 },   /* clk_ref_usb3otg_src */
    { 27,  7, 1, 0, 0, 5 },   /* clk_mac2io_src */
    { 27, 15, 1, 0, 8, 5 },   /* clk_mac2io_out */
    { 26,  7, 1, 0, 0, 5 },   /* clk_mac2phy_src */
};

NTSTATUS
M450CpllScale(_Inout_ PM450_HW Hw, _Out_ PULONG After)
{
    PUCHAR Cru = Hw->Cru;
    ULONG Con0, Con1, Fb, Pd1, Ref, Pd2, Pass, Index, Tries;

    if (Cru == NULL)
        return STATUS_DEVICE_NOT_READY;
    Con0 = READ_REGISTER_ULONG((PULONG)(Cru + 0x40));
    Con1 = READ_REGISTER_ULONG((PULONG)(Cru + 0x44));
    Fb = Con0 & 0xFFF;
    Pd1 = (Con0 >> 12) & 7;
    Ref = Con1 & 0x3F;
    Pd2 = (Con1 >> 6) & 7;
    *After = Con0;
    if (Pd1 == 1 && Fb == 99 && Ref == 2 && Pd2 == 1)
        return STATUS_SUCCESS;                                  /* already 1188 MHz */
    if (Fb != 99 || Pd1 != 2 || Ref != 2 || Pd2 != 1)
        return STATUS_NOT_SUPPORTED;                            /* not the 594 MHz this table was made for */

    for (Pass = 0; Pass < 2; ++Pass)                            /* pass 0 only checks, pass 1 writes */
    {
        for (Index = 0; Index < ARRAYSIZE(M450CpllUsers); ++Index)
        {
            ULONG MuxMask = (1UL << M450CpllUsers[Index].MuxWidth) - 1;
            ULONG DivMask = (1UL << M450CpllUsers[Index].DivWidth) - 1;
            ULONG Reg = READ_REGISTER_ULONG((PULONG)(Cru + 0x100 + 4UL * M450CpllUsers[Index].Con));
            ULONG Div;

            if (((Reg >> M450CpllUsers[Index].MuxShift) & MuxMask) != M450CpllUsers[Index].CpllVal)
                continue;
            Div = (Reg >> M450CpllUsers[Index].DivShift) & DivMask;
            if ((Div + 1) * 2 - 1 > DivMask)
                return STATUS_INVALID_PARAMETER;                /* would not fit, nothing was changed */
            if (Pass != 0)
                M450CruWrite(Cru, 0x100 + 4UL * M450CpllUsers[Index].Con, DivMask << M450CpllUsers[Index].DivShift,
                             (((Div + 1) * 2 - 1) & DivMask) << M450CpllUsers[Index].DivShift);
        }
    }

    /* The users run at half speed now. Slow mode (24 MHz) while the post divider of CPLL changes, then normal mode. */
    M450CruWrite(Cru, 0x80, 1UL << 8, 0);                       /* MODE_CON: CPLL slow */
    M450CruWrite(Cru, 0x40, 7UL << 12, 1UL << 12);              /* POSTDIV1 = 1 */
    for (Tries = 0; Tries < 2000 && !(READ_REGISTER_ULONG((PULONG)(Cru + 0x44)) & (1UL << 10)); ++Tries)
        KeStallExecutionProcessor(1);
    M450CruWrite(Cru, 0x80, 1UL << 8, 1UL << 8);                /* MODE_CON: CPLL normal */
    *After = READ_REGISTER_ULONG((PULONG)(Cru + 0x40));
    return Tries < 2000 ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static NTSTATUS
M450SocPowerUp(_Inout_ PM450_HW Hw)
{
    PHYSICAL_ADDRESS Address;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Hw->Cru == NULL);
    Address.QuadPart = M450_SOC_CRU_BASE;
    Hw->Cru = MmMapIoSpace(Address, M450_SOC_CRU_LENGTH, MmNonCached);
    if (Hw->Cru == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* Clock facts for the log: aclk_gpu_pre = CLKSEL_CON44 (mux [9:8] cpll/gpll/hdmiphy/usb480m, div [4:0]); PLL CON0..2 at 0x40 (CPLL) and 0x60 (GPLL). */
    DPRINT1("MALI-450: CRU clksel44 %08lx gate18 %08lx cpll %08lx %08lx %08lx gpll %08lx %08lx %08lx\n",
            READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x1B0)), READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x248)),
            READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x40)), READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x44)),
            READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x48)), READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x60)),
            READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x64)), READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x68)));
    /*
     * U-Boot leaves aclk_gpu_pre at PLL/3 (about 198 MHz). The PLLs (CPLL 594, GPLL 576) feed other blocks, so only the
     * divider is lowered here: PLL/2 is about 297 MHz, inside the 300 MHz operating point mainline lists for this GPU.
     * Only the firmware default is replaced; any other divider was chosen by somebody else and is left alone.
     */
    if ((READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x1B0)) & 0x1F) == 2)
    {
        M450CruWrite(Hw->Cru, 0x1B0, 0x1F, 1);
        DPRINT1("MALI-450: aclk_gpu_pre divider 2 -> 1, clksel44 now %08lx\n", READ_REGISTER_ULONG((PULONG)(Hw->Cru + 0x1B0)));
    }
    /* TODO: INFO_NEEDED: PD_GPU idle request through the PMU/GRF, aclk_gpu_pre mux/divider and GPLL rate are left as firmware set them. */
    M450CruWrite(Hw->Cru, M450_SOC_CLKGATE_PRE, M450_SOC_CLKGATE_PRE_BIT, 0);
    M450CruWrite(Hw->Cru, M450_SOC_CLKGATE_GPU, M450_SOC_CLKGATE_GPU_BITS, 0);
    KeStallExecutionProcessor(10);
    M450CruWrite(Hw->Cru, M450_SOC_SOFTRST, M450_SOC_SOFTRST_GPU_A, 0);
    KeStallExecutionProcessor(100);
    return STATUS_SUCCESS;
}

static VOID
M450SocUnmap(_Inout_ PM450_HW Hw)
{
    if (Hw->Cru != NULL)
        MmUnmapIoSpace(Hw->Cru, M450_SOC_CRU_LENGTH);
    Hw->Cru = NULL;
}

static NTSTATUS
M450L2Init(_In_ const M450_HW *Hw)
{
    M450Write(Hw, M450_L2_BASE + M450_L2_COMMAND, M450_L2_COMMAND_CLEAR_ALL);
    if (!M450Wait(Hw, M450_L2_BASE + M450_L2_STATUS, M450_L2_STATUS_BUSY, 0))
        return STATUS_IO_TIMEOUT;
    M450Write(Hw, M450_L2_BASE + M450_L2_ENABLE, M450_L2_ENABLE_ACCESS | M450_L2_ENABLE_READ_ALLOC);
    M450Write(Hw, M450_L2_BASE + M450_L2_MAX_READS, M450_L2_MAX_READS_DEFAULT);
    return STATUS_SUCCESS;
}

/* A hard reset leaves paging off and the page directory register at zero (measured on the H96). */
static NTSTATUS
M450MmuReset(_In_ const M450_HW *Hw, _In_ ULONG Base)
{
    M450Write(Hw, Base + M450_MMU_COMMAND, M450_MMU_CMD_HARD_RESET);
    return M450Wait(Hw, Base + M450_MMU_DTE_ADDR, M450_ALL_BITS, 0) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static NTSTATUS
M450MmuProbe(_In_ const M450_HW *Hw, _In_ ULONG Base)
{
    /* A previous owner (or an earlier run) may have left paging enabled, which makes the DTE register read-only. */
    NTSTATUS Reset = M450MmuReset(Hw, Base);

    if (!NT_SUCCESS(Reset))
        return Reset;
    M450Write(Hw, Base + M450_MMU_DTE_ADDR, M450_MMU_DTE_PROBE);
    if (M450Read(Hw, Base + M450_MMU_DTE_ADDR) != M450_MMU_DTE_PROBE_READ)
        return STATUS_DEVICE_NOT_READY;
    M450Write(Hw, Base + M450_MMU_COMMAND, M450_MMU_CMD_HARD_RESET);
    return M450Wait(Hw, Base + M450_MMU_DTE_ADDR, M450_ALL_BITS, 0) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

/* A hard reset per job replaces the stall/zap switch: the MMU is idle between jobs. */
static NTSTATUS
M450MmuEnable(_In_ const M450_HW *Hw, _In_ ULONG Base, _In_ ULONG Root)
{
    M450Write(Hw, Base + M450_MMU_COMMAND, M450_MMU_CMD_HARD_RESET);
    if (!M450Wait(Hw, Base + M450_MMU_DTE_ADDR, M450_ALL_BITS, 0))
        return STATUS_IO_TIMEOUT;
    M450Write(Hw, Base + M450_MMU_INT_CLEAR, M450_ALL_BITS);
    M450Write(Hw, Base + M450_MMU_INT_MASK, M450_MMU_INT_USED_MASK);
    M450Write(Hw, Base + M450_MMU_DTE_ADDR, Root);
    M450Write(Hw, Base + M450_MMU_COMMAND, M450_MMU_CMD_ENABLE_PAGING);
    return M450Wait(Hw, Base + M450_MMU_STATUS, M450_MMU_STATUS_PAGING, M450_MMU_STATUS_PAGING) ? STATUS_SUCCESS
                                                                                                : STATUS_IO_TIMEOUT;
}

static VOID
M450MaskAll(_In_ const M450_HW *Hw)
{
    ULONG Index;

    M450Write(Hw, M450_GP_BASE + M450_GP_INT_MASK, 0);
    M450Write(Hw, M450_GPMMU_BASE + M450_MMU_INT_MASK, 0);
    for (Index = 0; Index < Hw->PpCount; ++Index)
    {
        M450Write(Hw, M450_PP_BASE(Index) + M450_PP_INT_MASK, 0);
        M450Write(Hw, M450_PPMMU_BASE(Index) + M450_MMU_INT_MASK, 0);
    }
}

static NTSTATUS
M450GpSoftReset(_In_ const M450_HW *Hw)
{
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_MASK, 0);
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_CLEAR, M450_GP_INT_RESET_DONE);
    M450Write(Hw, M450_GP_BASE + M450_GP_CMD, M450_GP_CMD_SOFT_RESET);
    if (!M450Wait(Hw, M450_GP_BASE + M450_GP_INT_RAWSTAT, M450_GP_INT_RESET_DONE, M450_GP_INT_RESET_DONE))
        return STATUS_IO_TIMEOUT;
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_CLEAR, M450_ALL_BITS);
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_MASK, M450_GP_INT_USED_MASK);
    return STATUS_SUCCESS;
}

static NTSTATUS
M450PpSoftReset(_In_ const M450_HW *Hw, _In_ ULONG Index)
{
    ULONG Base = M450_PP_BASE(Index);

    M450Write(Hw, Base + M450_PP_INT_MASK, 0);
    M450Write(Hw, Base + M450_PP_INT_CLEAR, M450_ALL_BITS);
    M450Write(Hw, Base + M450_PP_CTRL, M450_PP_CTRL_SOFT_RESET);
    if (!M450Wait(Hw, Base + M450_PP_STATUS, M450_PP_STATUS_RENDERING, 0) ||
        !M450Wait(Hw, Base + M450_PP_INT_RAWSTAT, M450_ALL_BITS, M450_PP_INT_RESET_DONE))
    {
        return STATUS_IO_TIMEOUT;
    }
    M450Write(Hw, Base + M450_PP_INT_CLEAR, M450_ALL_BITS);
    M450Write(Hw, Base + M450_PP_INT_MASK, M450_PP_INT_USED_MASK);
    return STATUS_SUCCESS;
}

/*
 * Hard reset as the Linux lima driver does it: arm the perf counter limit with a magic value, issue the force reset
 * and wait for the limit to read back as zero, which only happens once the core has really been reset. This also
 * recovers a core that stopped after an MMU page fault, where the soft reset never completes.
 */
static NTSTATUS
M450GpHardReset(_In_ const M450_HW *Hw)
{
    M450Write(Hw, M450_GP_BASE + M450_GP_PERF_CNT0_LIMIT, M450_HARD_RESET_MAGIC);
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_MASK, 0);
    M450Write(Hw, M450_GP_BASE + M450_GP_CMD, M450_GP_CMD_RESET);
    if (!M450Wait(Hw, M450_GP_BASE + M450_GP_PERF_CNT0_LIMIT, M450_ALL_BITS, 0))
        return STATUS_IO_TIMEOUT;
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_CLEAR, M450_ALL_BITS);
    M450Write(Hw, M450_GP_BASE + M450_GP_INT_MASK, M450_GP_INT_USED_MASK);
    return STATUS_SUCCESS;
}

static NTSTATUS
M450PpHardReset(_In_ const M450_HW *Hw, _In_ ULONG Index)
{
    ULONG Base = M450_PP_BASE(Index);

    M450Write(Hw, Base + M450_PP_PERF_CNT0_LIMIT, M450_HARD_RESET_MAGIC);
    M450Write(Hw, Base + M450_PP_INT_MASK, 0);
    M450Write(Hw, Base + M450_PP_CTRL, M450_PP_CTRL_FORCE_RESET);
    if (!M450Wait(Hw, Base + M450_PP_PERF_CNT0_LIMIT, M450_ALL_BITS, 0))
        return STATUS_IO_TIMEOUT;
    M450Write(Hw, Base + M450_PP_INT_CLEAR, M450_ALL_BITS);
    M450Write(Hw, Base + M450_PP_INT_MASK, M450_PP_INT_USED_MASK);
    return STATUS_SUCCESS;
}

static NTSTATUS
M450ResetBlocks(_Inout_ PM450_HW Hw)
{
    NTSTATUS Status;
    ULONG Index;

    M450MaskAll(Hw);
    /* A page fault leaves an MMU stalled on its bus; only a hard reset of the MMU lets the core reset finish. */
    Status = M450MmuReset(Hw, M450_GPMMU_BASE);
    for (Index = 0; NT_SUCCESS(Status) && Index < Hw->PpCount; ++Index)
        Status = M450MmuReset(Hw, M450_PPMMU_BASE(Index));
    if (NT_SUCCESS(Status))
        Status = M450L2Init(Hw);
    if (NT_SUCCESS(Status))
        Status = M450GpHardReset(Hw);
    for (Index = 0; NT_SUCCESS(Status) && Index < Hw->PpCount; ++Index)
        Status = M450PpHardReset(Hw, Index);
    InterlockedExchange(&Hw->GpPending, 0);
    InterlockedExchange(&Hw->GpMmuPending, 0);
    for (Index = 0; Index < M450_MAX_PP; ++Index)
    {
        InterlockedExchange(&Hw->PpPending[Index], 0);
        InterlockedExchange(&Hw->PpMmuPending[Index], 0);
    }
    Hw->ActiveKind = 0;
    Hw->ActivePpMask = 0;
    return Status;
}

NTSTATUS
M450HwStart(
    _Inout_ PM450_HW Hw,
    _In_ PHYSICAL_ADDRESS Base,
    _In_ SIZE_T Length,
    _In_ ULONG PpCount)
{
    NTSTATUS Status;
    ULONG Index;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Hw->Registers == NULL);
    if (PpCount == 0 || PpCount > M450_MAX_PP || Length < M450_L2_BASE + 0x1000)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(Hw, sizeof(*Hw));
    Hw->Registers = MmMapIoSpace(Base, Length, MmNonCached);
    if (Hw->Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Hw->Length = Length;
    Hw->PpCount = PpCount;

    Status = M450SocPowerUp(Hw);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Hw->GpVersion = M450Read(Hw, M450_GP_BASE + M450_GP_VERSION);
    Hw->PpVersion = M450Read(Hw, M450_PP_BASE(0) + M450_PP_VERSION);
    Hw->L2Size = M450Read(Hw, M450_L2_BASE + M450_L2_SIZE);
    if ((Hw->GpVersion >> 16) != M450_GP_VERSION_450 || (Hw->PpVersion >> 16) != M450_PP_VERSION_450)
    {
        DPRINT1("MALI-450: unexpected versions GP 0x%08lx PP 0x%08lx\n", Hw->GpVersion, Hw->PpVersion);
        Status = STATUS_DEVICE_NOT_READY;
        goto Fail;
    }

    Status = M450MmuProbe(Hw, M450_GPMMU_BASE);
    for (Index = 0; NT_SUCCESS(Status) && Index < PpCount; ++Index)
        Status = M450MmuProbe(Hw, M450_PPMMU_BASE(Index));
    if (!NT_SUCCESS(Status))
        goto Fail;
    Status = M450ResetBlocks(Hw);
    if (!NT_SUCCESS(Status))
        goto Fail;
    DPRINT1("MALI-450: GP 0x%08lx PP 0x%08lx x%lu\n", Hw->GpVersion, Hw->PpVersion, PpCount);
    return STATUS_SUCCESS;

Fail:
    M450HwStop(Hw);
    return Status;
}

VOID
M450HwStop(_Inout_ PM450_HW Hw)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Hw->Registers == NULL)
        return;
    if (Hw->Cru != NULL)
    {
        ULONG Index;

        M450MaskAll(Hw);
        /* Leave the MMUs with paging off so the next owner starts from a known state. */
        (VOID)M450MmuReset(Hw, M450_GPMMU_BASE);
        for (Index = 0; Index < Hw->PpCount; ++Index)
            (VOID)M450MmuReset(Hw, M450_PPMMU_BASE(Index));
    }
    M450SocUnmap(Hw);
    MmUnmapIoSpace(Hw->Registers, Hw->Length);
    Hw->Registers = NULL;
    Hw->Length = 0;
}

NTSTATUS
M450HwReset(_Inout_ PM450_HW Hw)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    return M450ResetBlocks(Hw);
}

static ULONG
M450Latch(_In_ const M450_HW *Hw, _In_ ULONG StatusReg, _In_ ULONG ClearReg, _Inout_ volatile LONG *Pending)
{
    ULONG Status = M450Read(Hw, StatusReg);

    if (Status != 0)
    {
        M450Write(Hw, ClearReg, Status);
        InterlockedOr(Pending, (LONG)Status);
    }
    return Status;
}

BOOLEAN
M450HwInterrupt(_Inout_ PM450_HW Hw)
{
    ULONG Handled;
    ULONG Index;

    ASSERT(KeGetCurrentIrql() > DISPATCH_LEVEL);
    if (Hw->Registers == NULL)
        return FALSE;
    Handled = M450Latch(Hw, M450_GP_BASE + M450_GP_INT_STAT, M450_GP_BASE + M450_GP_INT_CLEAR, &Hw->GpPending);
    Handled |= M450Latch(Hw, M450_GPMMU_BASE + M450_MMU_INT_STATUS, M450_GPMMU_BASE + M450_MMU_INT_CLEAR,
                         &Hw->GpMmuPending);
    for (Index = 0; Index < Hw->PpCount; ++Index)
    {
        Handled |= M450Latch(Hw, M450_PP_BASE(Index) + M450_PP_INT_STAT, M450_PP_BASE(Index) + M450_PP_INT_CLEAR,
                             &Hw->PpPending[Index]);
        Handled |= M450Latch(Hw, M450_PPMMU_BASE(Index) + M450_MMU_INT_STATUS,
                             M450_PPMMU_BASE(Index) + M450_MMU_INT_CLEAR, &Hw->PpMmuPending[Index]);
    }
    return Handled != 0;
}

/* Watchdog fallback when an interrupt was lost: latch the used raw status bits the way the ISR would. */
VOID
M450HwPollRaw(_Inout_ PM450_HW Hw)
{
    ULONG Status;
    ULONG Index;

    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    if (Hw->Registers == NULL)
        return;
    Status = M450Read(Hw, M450_GP_BASE + M450_GP_INT_RAWSTAT) & M450_GP_INT_USED_MASK;
    if (Status != 0)
        InterlockedOr(&Hw->GpPending, (LONG)Status);
    Status = M450Read(Hw, M450_GPMMU_BASE + M450_MMU_INT_RAWSTAT) & M450_MMU_INT_USED_MASK;
    if (Status != 0)
        InterlockedOr(&Hw->GpMmuPending, (LONG)Status);
    for (Index = 0; Index < Hw->PpCount; ++Index)
    {
        Status = M450Read(Hw, M450_PP_BASE(Index) + M450_PP_INT_RAWSTAT) & M450_PP_INT_USED_MASK;
        if (Status != 0)
            InterlockedOr(&Hw->PpPending[Index], (LONG)Status);
        Status = M450Read(Hw, M450_PPMMU_BASE(Index) + M450_MMU_INT_RAWSTAT) & M450_MMU_INT_USED_MASK;
        if (Status != 0)
            InterlockedOr(&Hw->PpMmuPending[Index], (LONG)Status);
    }
}

ULONG
M450HwReadRegister(_In_ const M450_HW *Hw, _In_ ULONG Offset)
{
    return Hw->Registers != NULL && Offset + sizeof(ULONG) <= Hw->Length ? M450Read(Hw, Offset) : 0;
}

VOID
M450HwTakeEvents(_Inout_ PM450_HW Hw, _Out_ PM450_EVENTS Events)
{
    ULONG Index;

    Events->Gp = (ULONG)InterlockedExchange(&Hw->GpPending, 0);
    Events->GpMmu = (ULONG)InterlockedExchange(&Hw->GpMmuPending, 0);
    for (Index = 0; Index < M450_MAX_PP; ++Index)
    {
        Events->Pp[Index] = (ULONG)InterlockedExchange(&Hw->PpPending[Index], 0);
        Events->PpMmu[Index] = (ULONG)InterlockedExchange(&Hw->PpMmuPending[Index], 0);
    }
}

static NTSTATUS
M450StartGp(_Inout_ PM450_HW Hw, _In_ const M450_JOB *Job, _In_ ULONG Root)
{
    ULONG Command = 0;
    NTSTATUS Status;
    ULONG Index;

    if ((Job->Flags & (M450_GP_FLAG_VS | M450_GP_FLAG_PLBU)) == 0)
        return STATUS_INVALID_PARAMETER;
    Status = M450MmuEnable(Hw, M450_GPMMU_BASE, Root);
    if (NT_SUCCESS(Status))
        Status = M450GpSoftReset(Hw);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Index = 0; Index < M450_GP_FRAME_REG_COUNT; ++Index)
        M450Write(Hw, M450_GP_BASE + Index * sizeof(ULONG), Job->GpFrame[Index]);
    M450Write(Hw, M450_GP_BASE + M450_GP_CMD, M450_GP_CMD_UPDATE_PLBU);
    if (Job->Flags & M450_GP_FLAG_VS)
        Command |= M450_GP_CMD_START_VS;
    if (Job->Flags & M450_GP_FLAG_PLBU)
        Command |= M450_GP_CMD_START_PLBU;
    Hw->ActiveKind = M450_KIND_GP;
    KeMemoryBarrier();
    M450Write(Hw, M450_GP_BASE + M450_GP_CMD, Command);
    return STATUS_SUCCESS;
}

static NTSTATUS
M450StartPp(_Inout_ PM450_HW Hw, _In_ const M450_JOB *Job, _In_ ULONG Root)
{
    NTSTATUS Status;
    ULONG Index;
    ULONG Reg;
    ULONG Wb;

    if (Job->PpCount == 0 || Job->PpCount > Hw->PpCount)
        return STATUS_INVALID_PARAMETER;
    M450Write(Hw, M450_L2_BASE + M450_L2_COMMAND, M450_L2_COMMAND_CLEAR_ALL);
    if (!M450Wait(Hw, M450_L2_BASE + M450_L2_STATUS, M450_L2_STATUS_BUSY, 0))
        return STATUS_IO_TIMEOUT;

    for (Index = 0; Index < Job->PpCount; ++Index)
    {
        Status = M450MmuEnable(Hw, M450_PPMMU_BASE(Index), Root);
        if (NT_SUCCESS(Status))
            Status = M450PpSoftReset(Hw, Index);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Hw->ActiveKind = M450_KIND_PP;
    Hw->ActivePpMask = (1UL << Job->PpCount) - 1;
    for (Index = 0; Index < Job->PpCount; ++Index)
    {
        ULONG Base = M450_PP_BASE(Index);

        for (Reg = 0; Reg < M450_PP_FRAME_REG_COUNT; ++Reg)
            M450Write(Hw, Base + M450_PP_FRAME_OFFSET + Reg * sizeof(ULONG), Job->PpFrame[Reg]);
        M450Write(Hw, Base + M450_PP_FRAME_OFFSET, Job->PpPlbuArray[Index]);
        M450Write(Hw, Base + M450_PP_STACK, Job->PpStack[Index]);
        for (Wb = 0; Wb < M450_PP_WB_COUNT; ++Wb)
        {
            for (Reg = 0; Reg < M450_PP_WB_REG_COUNT; ++Reg)
                M450Write(Hw, Base + M450_PP_WB(Wb) + Reg * sizeof(ULONG), Job->PpWb[Wb][Reg]);
        }
    }
    KeMemoryBarrier();
    for (Index = 0; Index < Job->PpCount; ++Index)
        M450Write(Hw, M450_PP_BASE(Index) + M450_PP_CTRL, M450_PP_CTRL_START);
    return STATUS_SUCCESS;
}

NTSTATUS
M450HwStartJob(
    _Inout_ PM450_HW Hw,
    _In_ const M450_JOB *Job,
    _In_ ULONG PageDirectory)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    ASSERT(Hw->ActiveKind == 0);
    ASSERT((PageDirectory & 0xFFF) == 0);
    switch (Job->Kind)
    {
        case M450_KIND_GP:
            return M450StartGp(Hw, Job, PageDirectory);
        case M450_KIND_PP:
            return M450StartPp(Hw, Job, PageDirectory);
        default:
            return STATUS_INVALID_PARAMETER;
    }
}

VOID
M450HwFinishJob(_Inout_ PM450_HW Hw)
{
    Hw->ActiveKind = 0;
    Hw->ActivePpMask = 0;
}

BOOLEAN
M450HwJobFinished(
    _In_ const M450_HW *Hw,
    _In_ const M450_EVENTS *Events,
    _Out_ PBOOLEAN Failed)
{
    ULONG Index;
    ULONG Done = 0;

    *Failed = FALSE;
    if (Hw->ActiveKind == M450_KIND_GP)
    {
        if ((Events->Gp & M450_GP_INT_ERROR_MASK) || (Events->GpMmu & M450_MMU_INT_USED_MASK))
        {
            *Failed = TRUE;
            return TRUE;
        }
        return (Events->Gp & (M450_GP_INT_VS_END | M450_GP_INT_PLBU_END)) != 0 &&
               (M450Read(Hw, M450_GP_BASE + M450_GP_STATUS) &
                (M450_GP_STATUS_VS_ACTIVE | M450_GP_STATUS_PLBU_ACTIVE)) == 0;
    }
    if (Hw->ActiveKind != M450_KIND_PP)
        return FALSE;
    for (Index = 0; Index < Hw->PpCount; ++Index)
    {
        if (!(Hw->ActivePpMask & (1UL << Index)))
            continue;
        if ((Events->Pp[Index] & M450_PP_INT_ERROR_MASK) || (Events->PpMmu[Index] & M450_MMU_INT_USED_MASK))
        {
            *Failed = TRUE;
            return TRUE;
        }
        if (Events->Pp[Index] & M450_PP_INT_END_OF_FRAME)
            Done |= 1UL << Index;
    }
    return Done == Hw->ActivePpMask;
}
