/*
 * PROJECT:     LiberNT RK3328/RK3318 firmware-framebuffer display miniport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Presents the desktop through the bootloader-configured VOP/HDMI output
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "softgpu.h"
#include "softgpu_2d_core.h"
#include <libernt/drivers/fdtdrv.h>
#include "rk3328_native.h"

#define NDEBUG
#include <debug.h>

static BOOLEAN
Rk3328DisplayCompatible(_In_ PFDT_DRIVER_TREE Tree,
                        _In_z_ PCSTR Compatible)
{
    const VOID *List;
    ULONG Length;

    List = FdtGetProperty(&Tree->Fdt, Tree->Node, "compatible", &Length);
    return FdtStringListContains(List, Length, Compatible);
}

static ULONG Rk3328CurrentMode;
static NTSTATUS Rk3328DisplayProgramMode(_In_ ULONG Index);

static NTSTATUS
Rk3328DisplaySetMode(_Inout_ PSOFTGPU_DEVICE Device,
                     _In_ const SOFTGPU_DISPLAY_MODE *Mode)
{
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Device);
    if (Mode == NULL || Mode->PlatformMode >= Rk3328NativeModeCount())
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    if (Mode->PlatformMode == Rk3328CurrentMode)
        return STATUS_SUCCESS;
    DPRINT1("RK3328DISPLAY: SetMode %lux%lu (platform mode %lu)\n", Mode->Width, Mode->Height, Mode->PlatformMode);
    Status = Rk3328DisplayProgramMode(Mode->PlatformMode);
    DPRINT1("RK3328DISPLAY: SetMode result 0x%08lx\n", Status);
    return Status;
}

/*
 * Read-only snapshot of what the bootloader left in the VOP and DW-HDMI
 * timing registers. Nothing is written; it is the reference for the native
 * modeset code. Offsets follow U-Boot's rk3328_vop.c (rk3288 layout, WIN
 * block +0xd0, DSP timing block +0x490).
 */
static VOID
Rk3328DisplayDumpRange(_In_z_ PCSTR Name, _In_ PUCHAR Base, _In_ ULONG From, _In_ ULONG To, _In_ ULONG Shift)
{
    ULONG Offset;

    for (Offset = From; Offset < To; Offset += 16)
    {
        DPRINT1("RK3328DISPLAY: %s[%04lx] %08lx %08lx %08lx %08lx\n", Name, Offset,
                READ_REGISTER_ULONG((PULONG)(Base + (Offset << Shift))),
                READ_REGISTER_ULONG((PULONG)(Base + ((Offset + 4) << Shift))),
                READ_REGISTER_ULONG((PULONG)(Base + ((Offset + 8) << Shift))),
                READ_REGISTER_ULONG((PULONG)(Base + ((Offset + 12) << Shift))));
    }
}

static VOID
Rk3328DisplayDumpOne(_In_z_ PCSTR Compatible, _In_ ULONG64 Address, _In_z_ PCSTR Name,
                     _In_ ULONG Shift, _In_ ULONG From1, _In_ ULONG To1, _In_ ULONG From2, _In_ ULONG To2,
                     _In_ ULONG From3, _In_ ULONG To3)
{
    FDT_DRIVER_TREE Tree;
    ULONG64 Base;
    ULONG Size;
    PUCHAR Map;

    if (!NT_SUCCESS(FdtDriverOpenByAddress(Compatible, Address, &Tree)))
    {
        DPRINT1("RK3328DISPLAY: %s node not found\n", Name);
        return;
    }
    Map = FdtDriverMapReg(&Tree, Tree.Node, 0, &Base, &Size);
    if (Map)
    {
        Rk3328DisplayDumpRange(Name, Map, From1, To1, Shift);
        if (To2)
            Rk3328DisplayDumpRange(Name, Map, From2, To2, Shift);
        if (To3)
            Rk3328DisplayDumpRange(Name, Map, From3, To3, Shift);
        Tree.Io->Unmap(Map, Size);
    }
    FdtDriverClose(&Tree);
}

static VOID
Rk3328DisplayDumpState(VOID)
{
    /* VOP: top (cfg/sys/dsp ctrl), WIN0 (0x30+0xd0), DSP timing (0x170+0x490). */
    Rk3328DisplayDumpOne("rockchip,rk3328-vop", 0xff370000ULL, "VOP", 0, 0x000, 0x030, 0x100, 0x140, 0x600, 0x630);
    /* DW-HDMI frame composer timing, registers are 32-bit spaced: FC_INVIDCONF = 0x1000. */
    Rk3328DisplayDumpOne("rockchip,rk3328-dw-hdmi", 0xff3c0000ULL, "HDMI", 2, 0x1000, 0x1010, 0, 0, 0, 0);
}

/* ---- EDID over the DW-HDMI DDC master ----------------------------------- */

#define HDMI_REG(Base, Index)   ((PULONG)((Base) + ((Index) << 2)))
#define HDMI_IH_I2CM_STAT0      0x0105
#define HDMI_PHY_STAT0          0x3004
#define HDMI_PHY_HPD            0x02
#define HDMI_I2CM_SLAVE         0x7E00
#define HDMI_I2CM_ADDRESS       0x7E01
#define HDMI_I2CM_DATAI         0x7E03
#define HDMI_I2CM_OPERATION     0x7E04
#define HDMI_I2CM_DIV           0x7E07
#define HDMI_I2CM_SEGADDR       0x7E08
#define HDMI_I2CM_SOFTRSTZ      0x7E09
#define HDMI_I2CM_SEGPTR        0x7E0A
#define HDMI_I2CM_SS_SCL_HCNT_0 0x7E0C
#define HDMI_I2CM_SS_SCL_LCNT_0 0x7E0E

static BOOLEAN
Rk3328HdmiDdcWait(_In_ PUCHAR Hdmi)
{
    ULONG Tries;
    ULONG Status;

    for (Tries = 0; Tries < 200; ++Tries)
    {
        Status = READ_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_IH_I2CM_STAT0)) & 0xff;
        if (Status & 0x2)
        {
            WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_IH_I2CM_STAT0), Status);
            return TRUE;
        }
        KeStallExecutionProcessor(100);
    }
    DPRINT1("RK3328DISPLAY: DDC: transfer timed out (IH_I2CM_STAT0=%02lx)\n", Status);
    return FALSE;
}

/* Read one 128-byte EDID block through the controller's DDC master; U-Boot owns the DDC pin routing. */
static BOOLEAN
Rk3328HdmiReadEdidBlock(_In_ PUCHAR Hdmi, _In_ ULONG Block, _Out_writes_(128) PUCHAR Buffer)
{
    ULONG Attempt, Index, Shift = (Block % 2) * 0x80;
    BOOLEAN Failed;

    WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_SS_SCL_HCNT_0), 0x71);
    WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_SS_SCL_LCNT_0), 0x76);
    WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_DIV), 0);              /* standard mode */
    WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_SLAVE), 0x50);
    WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_SEGADDR), 0x30);
    WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_SEGPTR), Block >> 1);

    for (Attempt = 0; Attempt < 3; ++Attempt)
    {
        Failed = FALSE;
        for (Index = 0; Index < 128; ++Index)
        {
            WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_ADDRESS), Shift + Index);
            WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_OPERATION), Block == 0 ? 0x1 : 0x2);
            if (!Rk3328HdmiDdcWait(Hdmi))
            {
                WRITE_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_SOFTRSTZ), 0);
                Failed = TRUE;
                break;
            }
            Buffer[Index] = (UCHAR)READ_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_I2CM_DATAI));
        }
        if (!Failed)
            return TRUE;
        DPRINT1("RK3328DISPLAY: DDC: block %lu attempt %lu failed at byte %lu\n", Block, Attempt, Index);
    }
    return FALSE;
}

static VOID
Rk3328DisplayLogEdid(_In_reads_(128) const UCHAR *Edid)
{
    static const UCHAR Header[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };
    ULONG Index, Sum = 0;

    for (Index = 0; Index < 128; Index += 16)
    {
        DPRINT1("RK3328DISPLAY: EDID[%02lx] %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                Index, Edid[Index], Edid[Index + 1], Edid[Index + 2], Edid[Index + 3], Edid[Index + 4],
                Edid[Index + 5], Edid[Index + 6], Edid[Index + 7], Edid[Index + 8], Edid[Index + 9],
                Edid[Index + 10], Edid[Index + 11], Edid[Index + 12], Edid[Index + 13], Edid[Index + 14],
                Edid[Index + 15]);
    }
    for (Index = 0; Index < 128; ++Index)
        Sum += Edid[Index];
    DPRINT1("RK3328DISPLAY: EDID header %s, checksum %s, version %u.%u, %u extension block(s)\n",
            RtlEqualMemory(Edid, Header, 8) ? "ok" : "BAD", (Sum & 0xff) == 0 ? "ok" : "BAD",
            Edid[18], Edid[19], Edid[126]);
    DPRINT1("RK3328DISPLAY: EDID manufacturer %c%c%c product %04x\n", '@' + ((Edid[8] >> 2) & 0x1f),
            '@' + (((Edid[8] & 3) << 3) | (Edid[9] >> 5)), '@' + (Edid[9] & 0x1f), Edid[10] | (Edid[11] << 8));

    /* Detailed timing descriptors: the first is the preferred mode. */
    for (Index = 54; Index <= 108; Index += 18)
    {
        const UCHAR *D = Edid + Index;
        ULONG Clock = (D[0] | (D[1] << 8)) * 10;       /* kHz */
        ULONG HActive, HBlank, VActive, VBlank;

        if (Clock == 0)
            continue;
        HActive = D[2] | ((D[4] & 0xf0) << 4);
        HBlank = D[3] | ((D[4] & 0x0f) << 8);
        VActive = D[5] | ((D[7] & 0xf0) << 4);
        VBlank = D[6] | ((D[7] & 0x0f) << 8);
        DPRINT1("RK3328DISPLAY: EDID mode %lux%lu total %lux%lu clock %lu kHz%s\n", HActive, VActive,
                HActive + HBlank, VActive + VBlank, Clock, Index == 54 ? " (preferred)" : "");
    }
}

static BOOLEAN
Rk3328DisplayReadEdid(_Out_writes_(128) PUCHAR Edid)
{
    FDT_DRIVER_TREE Tree;
    ULONG64 Base;
    ULONG Size;
    PUCHAR Hdmi;
    BOOLEAN Ok = FALSE;
    ULONG PhyStat;

    if (!NT_SUCCESS(FdtDriverOpenByAddress("rockchip,rk3328-dw-hdmi", 0xff3c0000ULL, &Tree)))
    {
        DPRINT1("RK3328DISPLAY: DDC: no dw-hdmi node\n");
        return FALSE;
    }
    Hdmi = FdtDriverMapReg(&Tree, Tree.Node, 0, &Base, &Size);
    if (Hdmi != NULL)
    {
        PhyStat = READ_REGISTER_ULONG(HDMI_REG(Hdmi, HDMI_PHY_STAT0));
        DPRINT1("RK3328DISPLAY: DDC: PHY_STAT0 %02lx (HPD %s)\n", PhyStat, (PhyStat & HDMI_PHY_HPD) ? "high" : "low");
        if (PhyStat & HDMI_PHY_HPD)
            Ok = Rk3328HdmiReadEdidBlock(Hdmi, 0, Edid);
        Tree.Io->Unmap(Hdmi, Size);
    }
    FdtDriverClose(&Tree);
    if (Ok)
        Rk3328DisplayLogEdid(Edid);
    else
        DPRINT1("RK3328DISPLAY: DDC: no EDID read\n");
    return Ok;
}

/* ---- adopting the bootloader's VOP scanout ------------------------------ */

#define VOP_REG_CFG_DONE        0x000
#define VOP_WIN0_CTRL0          0x100
#define VOP_WIN0_VIR            0x10c
#define VOP_WIN0_YRGB_MST       0x110
#define VOP_WIN0_ACT_INFO       0x118
#define VOP_WIN0_CTRL0_EN       0x1UL

static PUCHAR Rk3328Vop;
static ULONG Rk3328VopWidth, Rk3328VopHeight;

static ULONG
Rk3328VopRead(_In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Rk3328Vop + Offset));
}

static VOID
Rk3328VopWrite(_In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Rk3328Vop + Offset), Value);
}

/*
 * Map the VOP and make sure the bootloader left WIN0 scanning out exactly the
 * firmware framebuffer, as an ARGB8888 window at the GOP size. Anything else
 * is not adopted, so the firmware display stays untouched.
 */
static BOOLEAN
Rk3328VopAdopt(_In_ const DXGK_DISPLAY_INFORMATION *Post)
{
    FDT_DRIVER_TREE Tree;
    ULONG64 Base;
    ULONG Size, Ctrl0, Act, Mst;

    if (Rk3328Vop != NULL)
        return TRUE;
    if (!NT_SUCCESS(FdtDriverOpenByAddress("rockchip,rk3328-vop", 0xff370000ULL, &Tree)))
        return FALSE;
    Rk3328Vop = FdtDriverMapReg(&Tree, Tree.Node, 0, &Base, &Size);
    FdtDriverClose(&Tree);
    if (Rk3328Vop == NULL || Base != 0xff370000ULL || Size < 0x200)
    {
        Rk3328Vop = NULL;
        return FALSE;
    }
    Ctrl0 = Rk3328VopRead(VOP_WIN0_CTRL0);
    Act = Rk3328VopRead(VOP_WIN0_ACT_INFO);
    Mst = Rk3328VopRead(VOP_WIN0_YRGB_MST);
    Rk3328VopWidth = (Act & 0xffff) + 1;
    Rk3328VopHeight = (Act >> 16) + 1;
    DPRINT1("RK3328DISPLAY: WIN0 ctrl0 %08lx act %lux%lu mst %08lx; GOP %lux%lu at %I64x\n", Ctrl0,
            Rk3328VopWidth, Rk3328VopHeight, Mst, (ULONG)Post->Width, (ULONG)Post->Height,
            (ULONG64)Post->PhysicAddress.QuadPart);
    if (!(Ctrl0 & VOP_WIN0_CTRL0_EN) || Rk3328VopWidth != Post->Width || Rk3328VopHeight != Post->Height ||
        (ULONG64)Mst != (ULONG64)Post->PhysicAddress.QuadPart)
    {
        DPRINT1("RK3328DISPLAY: VOP is not scanning out the GOP framebuffer; not adopting\n");
        Rk3328Vop = NULL;
        return FALSE;
    }
    return TRUE;
}

static NTSTATUS
Rk3328DisplayProgramMode(_In_ ULONG Index)
{
    const RK3328_TIMING *T = Rk3328NativeMode(Index);
    NTSTATUS Status;

    if (T == NULL || Rk3328Vop == NULL)
        return STATUS_INVALID_PARAMETER;
    Status = Rk3328NativeSetMode(Index, Rk3328VopRead(VOP_WIN0_YRGB_MST), T->HActive * 4);
    if (NT_SUCCESS(Status))
    {
        Rk3328CurrentMode = Index;
        Rk3328VopWidth = T->HActive;
        Rk3328VopHeight = T->VActive;
    }
    return Status;
}

NTSTATUS
SoftGpuPlatformValidatePdo(_In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    /*
     * DxgkDdiAddDevice runs before the HAL receives IRP_MN_START_DEVICE for
     * this PDO. The HAL publishes FdtPath while handling that start request,
     * so FdtDriverOpen cannot be used from this callback yet. The INF already
     * binds this miniport only to the RK3328 VOP hardware ID; validate the
     * actual FDT node later in SoftGpuPlatformQueryStart.
     */
    return PhysicalDeviceObject != NULL ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS
Rk3328DisplayValidateStartedPdo(_In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    FDT_DRIVER_TREE Tree;
    NTSTATUS Status;
    BOOLEAN Match;

    if (PhysicalDeviceObject == NULL)
        return STATUS_INVALID_PARAMETER;
    Status = FdtDriverOpen(PhysicalDeviceObject, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    Match = Rk3328DisplayCompatible(&Tree, "rockchip,rk3328-vop");
    FdtDriverClose(&Tree);
    return Match ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

NTSTATUS
SoftGpuPlatformQueryStart(_In_ PSOFTGPU_DEVICE Device,
                          _In_ PDXGK_INTERFACE DxgkInterface,
                          _Out_ PSOFTGPU_PLATFORM_CONFIG Config)
{
    DXGK_DEVICE_INFO Information;
    DXGK_DISPLAY_INFORMATION PostInfo;
    ULONGLONG PostLength;
    SIZE_T WorkingSetSize;
    NTSTATUS Status;

    if (Device == NULL || DxgkInterface == NULL || Config == NULL ||
        DxgkInterface->DxgkCbGetDeviceInformation == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(Config, sizeof(*Config));
    RtlZeroMemory(&Information, sizeof(Information));
    Status = DxgkInterface->DxgkCbGetDeviceInformation(DxgkInterface->DeviceHandle,
                                                       &Information);
    if (!NT_SUCCESS(Status) || Information.PhysicalDeviceObject == NULL)
        return NT_SUCCESS(Status) ? STATUS_DEVICE_CONFIGURATION_ERROR : Status;
    Status = Rk3328DisplayValidateStartedPdo(Information.PhysicalDeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Adopt the bootloader's VOP scanout (same timing, same window) only when
     * WIN0 verifiably shows the GOP framebuffer; otherwise keep BasicDisplay
     * on the firmware framebuffer so the TV output is never lost. */
    Rk3328DisplayDumpState();
    Status = SoftGpuAcquirePostDisplay(DxgkInterface, &PostInfo, &PostLength);
    if (!NT_SUCCESS(Status) || !Rk3328VopAdopt(&PostInfo))
    {
        DPRINT1("RK3328DISPLAY: native scanout unavailable; retaining GOP display\n");
        return STATUS_NOT_SUPPORTED;
    }
    DPRINT1("RK3328DISPLAY: adopting VOP WIN0 scanout\n");
    if (Rk3328DisplayReadEdid(Config->Edid))
        Config->EdidLength = SOFTGPU_EDID_SIZE;
    if (PostInfo.Width == 0 || PostInfo.Height == 0 || PostLength == 0)
        return STATUS_DEVICE_NOT_READY;

    Status = SoftGpu2dComputeAllocationSlabSize(PostInfo.Width,
                                                PostInfo.Height,
                                                SOFTGPU_2D_WORKING_SURFACE_COUNT,
                                                SOFTGPU_MAX_ALLOCATION_SLAB_SIZE,
                                                &WorkingSetSize);
    if (!NT_SUCCESS(Status))
        return Status;

    Config->Width = PostInfo.Width;
    Config->Height = PostInfo.Height;
    Config->Format = PostInfo.ColorFormat;
    Config->ScanoutPhysicalAddress = PostInfo.PhysicAddress;
    Config->ScanoutPitch = PostInfo.Pitch;
    Config->ScanoutSize = PostLength;
    Config->ScanoutCached = FALSE;
    Config->SystemDisplayDirect = TRUE;
    Config->HighestFrameBufferAddress.QuadPart = 0xffffffffLL; /* VOP WIN0 addresses 32 bits */
    Config->MinimumAllocationSlabSize = WorkingSetSize;
    {
        ULONG Index, Count = 0;

        Config->CurrentMode = 0;
        for (Index = 0; Index < Rk3328NativeModeCount() && Count < SOFTGPU_MAX_DISPLAY_MODES; ++Index)
        {
            const RK3328_TIMING *T = Rk3328NativeMode(Index);
            SIZE_T Slab;

            if (T->HActive * 4 * T->VActive > PostLength ||
                !NT_SUCCESS(SoftGpu2dComputeAllocationSlabSize(T->HActive, T->VActive,
                                                               SOFTGPU_2D_WORKING_SURFACE_COUNT,
                                                               SOFTGPU_MAX_ALLOCATION_SLAB_SIZE, &Slab)))
                continue;
            Config->Modes[Count].Width = T->HActive;
            Config->Modes[Count].Height = T->VActive;
            Config->Modes[Count].Pitch = T->HActive * 4;
            Config->Modes[Count].PlatformMode = Index;
            Config->Modes[Count].AllocationSlabSize = Slab;
            if (T->HActive == PostInfo.Width && T->VActive == PostInfo.Height)
            {
                Config->CurrentMode = Count;
                Rk3328CurrentMode = Index;
            }
            ++Count;
        }
        Config->ModeCount = Count;
        DPRINT1("RK3328DISPLAY: %lu display modes, current index %lu\n", Count, Config->CurrentMode);
    }
    Config->SetMode = Rk3328DisplaySetMode;
    return STATUS_SUCCESS;
}

ULONG
SoftGpuPlatformDmaBufferPrivateDataSize(VOID)
{
    return 0;
}

ULONG
SoftGpuPlatformDmaBufferSegmentSet(VOID)
{
    return 0;
}

NTSTATUS
SoftGpuPlatformStartScanout(_Inout_ PSOFTGPU_DEVICE Device)
{
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Device);
    DPRINT1("RK3328DISPLAY: StartScanout: programming native mode %lu\n", Rk3328CurrentMode);
    Status = Rk3328DisplayProgramMode(Rk3328CurrentMode);
    DPRINT1("RK3328DISPLAY: StartScanout: native mode set result 0x%08lx\n", Status);
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformStopScanout(_Inout_ PSOFTGPU_DEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformSetPrimary(_Inout_ PSOFTGPU_DEVICE Device,
                          _In_ PHYSICAL_ADDRESS PrimaryAddress,
                          _In_ ULONG Pitch,
                          _In_ ULONG Width,
                          _In_ ULONG Height,
                          _In_ BOOLEAN Visible)
{
    ULONG Ctrl0;

    UNREFERENCED_PARAMETER(Device);
    if (Rk3328Vop == NULL)
        return STATUS_NOT_SUPPORTED;
    /* The bootloader timing and window size are kept: only the surface changes. */
    if (Width != Rk3328VopWidth || Height != Rk3328VopHeight || (Pitch & 3) || PrimaryAddress.QuadPart < 0 ||
        PrimaryAddress.QuadPart > 0xffffffffLL)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;

    {
        static LONG Calls;
        if (InterlockedIncrement(&Calls) <= 20)
            DPRINT1("RK3328DISPLAY: SetPrimary #%ld addr %I64x pitch %lu %lux%lu visible %u (was mst %08lx ctrl0 %08lx)\n",
                    Calls, (ULONG64)PrimaryAddress.QuadPart, Pitch, Width, Height, Visible,
                    Rk3328VopRead(VOP_WIN0_YRGB_MST), Rk3328VopRead(VOP_WIN0_CTRL0));
    }
    Rk3328VopWrite(VOP_WIN0_VIR, Pitch / 4);
    Rk3328VopWrite(VOP_WIN0_YRGB_MST, (ULONG)PrimaryAddress.QuadPart);
    Ctrl0 = Rk3328VopRead(VOP_WIN0_CTRL0);
    Ctrl0 = Visible ? (Ctrl0 | VOP_WIN0_CTRL0_EN) : (Ctrl0 & ~VOP_WIN0_CTRL0_EN);
    Rk3328VopWrite(VOP_WIN0_CTRL0, Ctrl0);
    Rk3328VopWrite(VOP_REG_CFG_DONE, 1);
#if defined(_M_ARM64)
    __dsb(_ARM64_BARRIER_SY);
#endif
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuPlatformPresentDisplayOnly(_Inout_ PSOFTGPU_DEVICE Device,
                                  _In_ const DXGKARG_PRESENT_DISPLAYONLY *PresentDisplayOnly)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(PresentDisplayOnly);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformUpdatePointer(_Inout_ PSOFTGPU_DEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return STATUS_NOT_SUPPORTED;
}

VOID
SoftGpuPlatformScanoutWritten(_Inout_ PSOFTGPU_DEVICE Device,
                              _In_ const RECT *Rect)
{
    if (Device->ScanoutCached && Device->Scanout != NULL && Rect->right > Rect->left)
    {
        LONG Y;

        for (Y = Rect->top; Y < Rect->bottom; ++Y)
            SoftGpuCacheClean((PUCHAR)Device->Scanout + (SIZE_T)Y * Device->ScanoutPitch +
                                  (SIZE_T)Rect->left * sizeof(ULONG),
                              (SIZE_T)(Rect->right - Rect->left) * sizeof(ULONG));
    }
#if defined(_M_ARM64)
    __dsb(_ARM64_BARRIER_SY);
#endif
    KeMemoryBarrier();
}

VOID
SoftGpuPlatformFillNodeMetadata(_In_ ULONG NodeOrdinal,
                                _Out_ DXGKARG_GETNODEMETADATA *GetNodeMetadata)
{
    static const WCHAR FriendlyName[] = L"Software display";

    UNREFERENCED_PARAMETER(NodeOrdinal);
    GetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_OTHER;
    RtlCopyMemory(GetNodeMetadata->FriendlyName, FriendlyName, sizeof(FriendlyName));
}

VOID
SoftGpuPlatformInitializeTiming(_Inout_ PSOFTGPU_DEVICE Device)
{
    if (Device != NULL)
        InterlockedExchange(&Device->ScanoutVBlankAvailable, 0);
}

BOOLEAN
SoftGpuPlatformWaitForVerticalBlank(_Inout_ PSOFTGPU_DEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return FALSE;
}

NTSTATUS
SoftGpuPlatformQueryScanLine(_In_ const PSOFTGPU_DEVICE Device,
                             _Inout_ PDXGKARG_GETSCANLINE GetScanLine)
{
    if (Device == NULL || GetScanLine == NULL || GetScanLine->VidPnTargetId != 0)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
SoftGpuPlatformQueryDescriptor(_In_ const PSOFTGPU_DEVICE Device,
                               _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    ULONG Length;

    if (Device == NULL || DeviceDescriptor == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Device->EdidLength == 0)
        return STATUS_MONITOR_NO_DESCRIPTOR;
    if (DeviceDescriptor->DescriptorOffset >= Device->EdidLength)
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    if (DeviceDescriptor->DescriptorBuffer == NULL)
        return STATUS_INVALID_PARAMETER;
    Length = min(DeviceDescriptor->DescriptorLength, Device->EdidLength - DeviceDescriptor->DescriptorOffset);
    RtlCopyMemory(DeviceDescriptor->DescriptorBuffer, Device->Edid + DeviceDescriptor->DescriptorOffset, Length);
    DeviceDescriptor->DescriptorLength = Length;
    return STATUS_SUCCESS;
}

MEMORY_CACHING_TYPE
SoftGpuPlatformSegmentCacheType(VOID)
{
    return MmWriteCombined;
}

NTSTATUS
SoftGpuPlatformSetDisplayPower(_Inout_ PSOFTGPU_DEVICE Device,
                               _In_ BOOLEAN On)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(On);
    return STATUS_SUCCESS;
}
