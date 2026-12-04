/*
 * PROJECT:     LiberNT HAL extensions
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Rockchip RK3328/RK3318 system restart through the CRU global soft reset
 */

#include <ntifs.h>
#include <arc/arc.h>
#include <ioaccess.h>
#include "../lib/halextlib.h"

#define NDEBUG
#include <debug.h>

#define RK3328_CRU_GLB_SRST_FST      0x9c
#define RK3328_CRU_GLB_SRST_FST_VAL  0xfdb9

static ULONG64 Rk3328CruPhysical;
static ULONG64 Rk3328CruBase;

static
VOID
Rk3328Restart(VOID)
{
    ULONG Spin;

    if (!Rk3328CruBase)
        return;
    *HalpMmio((ULONG_PTR)Rk3328CruBase, RK3328_CRU_GLB_SRST_FST) = RK3328_CRU_GLB_SRST_FST_VAL;
    for (Spin = 0; Spin < 100; Spin++)
        KeStallExecutionProcessor(1000);
}

static const HAL_ARM64_SYSTEM_RESET Rk3328SystemReset =
{
    "Rockchip RK3328 CRU global reset",
    Rk3328Restart,
};

NTSTATUS
NTAPI
HalExtensionInitialize(
    _In_ const HAL_EXTENSION_SERVICES *Services,
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    static const PCSTR Compatibles[] = { "rockchip,rk3328-cru" };
    ULONG Node, Parent, Match;
    ULONG64 Length;
    FDT Fdt;
    NTSTATUS Status = HalExtBindServices(Services);

    DPRINT1("[RK3328] halextrk3328 initialize, bind 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!HalpArm64OpenDeviceTree(LoaderBlock, &Fdt))
    {
        DPRINT1("[RK3328] no device tree\n");
        return STATUS_NO_SUCH_DEVICE;
    }
    if (!HalpArm64FindDeviceTreeNode(&Fdt, Compatibles, RTL_NUMBER_OF(Compatibles), &Node, &Parent, &Match))
    {
        DPRINT1("[RK3328] no rockchip,rk3328-cru node\n");
        return STATUS_NO_SUCH_DEVICE;
    }
    if (!FdtReadReg(&Fdt, Node, Parent, 0, &Rk3328CruPhysical, &Length) ||
        Length < RK3328_CRU_GLB_SRST_FST + sizeof(ULONG))
    {
        DPRINT1("[RK3328] CRU reg unusable\n");
        Rk3328CruPhysical = 0;
        return STATUS_NO_SUCH_DEVICE;
    }
    DPRINT1("[RK3328] CRU at %I64x, restart through glb_srst_fst\n", Rk3328CruPhysical);
    Rk3328CruBase = Rk3328CruPhysical;
    HalpArm64RegisterSystemReset(&Rk3328SystemReset);
    return STATUS_SUCCESS;
}

VOID
NTAPI
HalExtensionPhase1Initialize(VOID)
{
    PHYSICAL_ADDRESS Physical;
    PVOID Mapped;

    if (!Rk3328CruPhysical)
        return;
    Physical.QuadPart = (LONGLONG)Rk3328CruPhysical;
    Mapped = MmMapIoSpace(Physical, RK3328_CRU_GLB_SRST_FST + sizeof(ULONG), MmNonCached);
    if (!Mapped)
        DPRINT1("[RK3328] cannot map the CRU at %I64x, restart will halt\n", Rk3328CruPhysical);
    Rk3328CruBase = (ULONG64)(ULONG_PTR)Mapped;
}
