/*
 * PROJECT:     LiberNT Mali-450 hardware probe
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     One-shot bring-up check for the RK3328 Mali-450: PMU bus-idle state, CRU clock gate and
 *              reset state, then the GP/PP/MMU/L2 version registers. Logs only; DriverEntry returns failure
 *              so nothing stays loaded. Load with: sc create m450probe type= kernel binPath= ...
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>

#define NDEBUG
#include <debug.h>

/* The RK3328 power controller is a child of the GRF (syscon@ff100000), not of a separate PMU block. */
#define PMU_BASE            0xFF100000ULL
#define PMU_SIZE            0x1000UL
#define PMU_BUS_IDLE_REQ    0x414UL   /* RK3328 req_offset */
#define PMU_BUS_IDLE_ST     0x484UL   /* RK3328 idle_offset/ack_offset */
#define PD_GPU_BIT          (1UL << 1)

#define CRU_BASE            0xFF440000ULL
#define CRU_SIZE            0x1000UL
#define CRU_CLKSEL_GPU      (0x100UL + 44 * 4)
#define CRU_CLKGATE_PRE     (0x200UL + 6 * 4)    /* aclk_gpu_pre: bit 6 */
#define CRU_CLKGATE_GPU     (0x200UL + 14 * 4)   /* aclk_gpu / aclk_gpu_niu: bits 0,1 */
#define CRU_SOFTRST_GPU     (0x300UL + 6 * 4)    /* SRST_GPU_A: bit 6 */

#define GPU_BASE            0xFF300000ULL
#define GPU_SIZE            0x30000UL

static ULONG
Rd(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Off));
}

static VOID
Wr(PUCHAR Base, ULONG Off, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Off), Value);
}

static VOID
Delay(ULONG Ms)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * Ms;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

VOID
NTAPI
DriverUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    PHYSICAL_ADDRESS Address;
    PUCHAR Pmu, Cru, Gpu;
    ULONG Req, Idle, Pre, Gate, Rst, Sel;

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);

    DPRINT1("M450PROBE: entry\n");
#ifdef M450PROBE_NOOP
    return STATUS_CANCELLED;
#endif
    Address.QuadPart = PMU_BASE;
    Pmu = MmMapIoSpace(Address, PMU_SIZE, MmNonCached);
    Address.QuadPart = CRU_BASE;
    Cru = MmMapIoSpace(Address, CRU_SIZE, MmNonCached);
    if (Pmu == NULL || Cru == NULL)
    {
        DPRINT1("M450PROBE: cannot map PMU/CRU\n");
        return STATUS_UNSUCCESSFUL;
    }

    DPRINT1("M450PROBE: mapped pmu %p cru %p, reading PMU\n", Pmu, Cru);
    Req = Rd(Pmu, PMU_BUS_IDLE_REQ);
    Idle = Rd(Pmu, PMU_BUS_IDLE_ST);
    DPRINT1("M450PROBE: PMU ok, reading CRU\n");
    Sel = Rd(Cru, CRU_CLKSEL_GPU);
    Pre = Rd(Cru, CRU_CLKGATE_PRE);
    Gate = Rd(Cru, CRU_CLKGATE_GPU);
    Rst = Rd(Cru, CRU_SOFTRST_GPU);
    DPRINT1("M450PROBE: GRF idle req %08lx status %08lx (GPU bit %lx, idle bit %lx)\n",
             Req, Idle, PD_GPU_BIT, PD_GPU_BIT << 10);
    DPRINT1("M450PROBE: CRU clksel44 %08lx gate6 %08lx (gpu_pre bit6) gate14 %08lx (bits0-1) softrst6 %08lx (gpu bit6)\n",
             Sel, Pre, Gate, Rst);

    /* The domain is only bus-idled on RK3328; make sure nothing holds the GPU bus idle. */
    if (Req & PD_GPU_BIT)
    {
        DPRINT1("M450PROBE: GPU idle request set, clearing\n");
        Wr(Pmu, PMU_BUS_IDLE_REQ, (PD_GPU_BIT << 16));
        Delay(5);
        DPRINT1("M450PROBE: after clear: req %08lx status %08lx\n",
                 Rd(Pmu, PMU_BUS_IDLE_REQ), Rd(Pmu, PMU_BUS_IDLE_ST));
    }

    /* Clock gates: a set bit gates the clock. Rockchip registers take a write-enable mask in the top half. */
    if (Pre & (1UL << 6))
        Wr(Cru, CRU_CLKGATE_PRE, ((1UL << 6) << 16) | 0);
    if (Gate & 0x3)
        Wr(Cru, CRU_CLKGATE_GPU, (0x3UL << 16) | 0);
    if (Rst & (1UL << 6))
        Wr(Cru, CRU_SOFTRST_GPU, ((1UL << 6) << 16) | 0);
    Delay(5);
    DPRINT1("M450PROBE: after ungate: gate6 %08lx gate14 %08lx softrst6 %08lx\n",
             Rd(Cru, CRU_CLKGATE_PRE), Rd(Cru, CRU_CLKGATE_GPU), Rd(Cru, CRU_SOFTRST_GPU));

    Address.QuadPart = GPU_BASE;
    Gpu = MmMapIoSpace(Address, GPU_SIZE, MmNonCached);
    if (Gpu == NULL)
    {
        DPRINT1("M450PROBE: cannot map GPU\n");
        return STATUS_UNSUCCESSFUL;
    }

    /* GP version first: the first access to the block. */
    DPRINT1("M450PROBE: GPU mapped %p, reading GP version\n", Gpu);
    DPRINT1("M450PROBE: GP version %08lx (expect 0x0d07xxxx)\n", Rd(Gpu, 0x6C));
    DPRINT1("M450PROBE: PP0 version %08lx (expect 0xcf07xxxx)\n", Rd(Gpu, 0x8000 + 0x1000));
    DPRINT1("M450PROBE: PP1 version %08lx\n", Rd(Gpu, 0xA000 + 0x1000));
    DPRINT1("M450PROBE: L2(0x1000) size %08lx status %08lx; L2(0x10000) size %08lx status %08lx\n",
             Rd(Gpu, 0x1004), Rd(Gpu, 0x1008), Rd(Gpu, 0x10004), Rd(Gpu, 0x10008));
    DPRINT1("M450PROBE: GP status (0x68) next\n");
    DPRINT1("M450PROBE: GP status %08lx\n", Rd(Gpu, 0x68));
    DPRINT1("M450PROBE: GP intraw (0x24) next\n");
    DPRINT1("M450PROBE: GP intraw %08lx\n", Rd(Gpu, 0x24));
    DPRINT1("M450PROBE: PP0 status (0x9008) next\n");
    DPRINT1("M450PROBE: PP0 status %08lx\n", Rd(Gpu, 0x8000 + 0x1008));
    DPRINT1("M450PROBE: GPMMU status (0x3004) next\n");
    DPRINT1("M450PROBE: GPMMU status %08lx\n", Rd(Gpu, 0x3004));
    DPRINT1("M450PROBE: PPMMU0 status (0x4004) next\n");
    DPRINT1("M450PROBE: PPMMU0 status %08lx\n", Rd(Gpu, 0x4004));
    DPRINT1("M450PROBE: PPMMU1 status (0x5004) next\n");
    DPRINT1("M450PROBE: PPMMU1 status %08lx\n", Rd(Gpu, 0x5004));
    /*
     * Do not read the Mali PMU block (0x2000..): on the RK3328 an access to it never completes and hangs
     * the CPU (measured on the H96 Max V11). The power domain is only bus-idled through the GRF.
     */

    MmUnmapIoSpace(Gpu, GPU_SIZE);
    MmUnmapIoSpace(Cru, CRU_SIZE);
    MmUnmapIoSpace(Pmu, PMU_SIZE);
    DPRINT1("M450PROBE: done\n");
    return STATUS_CANCELLED;
}
