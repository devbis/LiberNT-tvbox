/*
 * PROJECT:     LiberNT RK3328/RK3318 display miniport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Native HDMI output: Innosilicon HDMI PHY, DW-HDMI TX and VOP timing
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * The register sequences follow U-Boot's phy-rockchip-inno-hdmi.c, dw_hdmi.c
 * and rk_vop.c (GPL-2.0+), which are known to bring up this board.
 */

#include "softgpu.h"
#include <libernt/drivers/fdtdrv.h>
#include "rk3328_native.h"

#define NDEBUG
#include <debug.h>

#include "rk3328_hdmi_phy_tables.h"

#define LOGN(...) DPRINT1("RK3328DISPLAY: " __VA_ARGS__)

/* ---- supported modes --------------------------------------------------- */

static const RK3328_TIMING Rk3328Timings[] =
{
    /* pixel Hz, hact hfp hs hbp, vact vfp vs vbp, hsync+ vsync+  (1080p60 keeps the polarity U-Boot used) */
    { 148500000, 1920,  88,  44, 148, 1080,  4,  5, 36, TRUE,  FALSE },
    {  74250000, 1280, 110,  40, 220,  720,  5,  5, 20, TRUE,  TRUE  },
    { 108000000, 1280,  48, 112, 248, 1024,  1,  3, 38, TRUE,  TRUE  },
    {  65000000, 1024,  24, 136, 160,  768,  3,  6, 29, FALSE, FALSE },
    {  40000000,  800,  40, 128,  88,  600,  1,  4, 23, TRUE,  TRUE  },
    {  25175000,  640,  16,  96,  48,  480, 10,  2, 33, FALSE, FALSE },
};

ULONG
Rk3328NativeModeCount(VOID)
{
    return RTL_NUMBER_OF(Rk3328Timings);
}

const RK3328_TIMING *
Rk3328NativeMode(_In_ ULONG Index)
{
    return Index < RTL_NUMBER_OF(Rk3328Timings) ? &Rk3328Timings[Index] : NULL;
}

/* ---- register windows --------------------------------------------------- */

static PUCHAR Vop, Hdmi, Phy, Cru;

/* Output rate of the integer-mode PLL whose CON0 is at the given CRU offset: 24 MHz * FBDIV / (REFDIV * POSTDIV1 * POSTDIV2). */
static ULONGLONG
CruPllHz(ULONG Con0Offset)
{
    ULONG Con0 = READ_REGISTER_ULONG((PULONG)(Cru + Con0Offset));
    ULONG Con1 = READ_REGISTER_ULONG((PULONG)(Cru + Con0Offset + 4));
    ULONG Fb = Con0 & 0xfff, Pd1 = (Con0 >> 12) & 7, Ref = Con1 & 0x3f, Pd2 = (Con1 >> 6) & 7;

    if (Fb == 0 || Pd1 == 0 || Ref == 0 || Pd2 == 0)
        return 0;
    return 24000000ULL * Fb / ((ULONGLONG)Ref * Pd1 * Pd2);
}
static ULONG VopSize, HdmiSize, PhySize, CruSize;
static BOOLEAN Mapped;

static PUCHAR
MapNode(_In_z_ PCSTR Compatible, _In_ ULONG64 Address, _Out_ PULONG Size)
{
    FDT_DRIVER_TREE Tree;
    ULONG64 Base;
    PUCHAR Map;

    if (!NT_SUCCESS(FdtDriverOpenByAddress(Compatible, Address, &Tree)))
    {
        LOGN("native: no %s node at %I64x\n", Compatible, Address);
        return NULL;
    }
    Map = FdtDriverMapReg(&Tree, Tree.Node, 0, &Base, Size);
    FdtDriverClose(&Tree);
    if (Map != NULL && Base != Address)
        Map = NULL;
    return Map;
}

static BOOLEAN
MapAll(VOID)
{
    if (Mapped)
        return TRUE;
    Vop = MapNode("rockchip,rk3328-vop", 0xff370000ULL, &VopSize);
    Hdmi = MapNode("rockchip,rk3328-dw-hdmi", 0xff3c0000ULL, &HdmiSize);
    Phy = MapNode("rockchip,rk3328-hdmi-phy", 0xff430000ULL, &PhySize);
    Cru = MapNode("rockchip,rk3328-cru", 0xff440000ULL, &CruSize);
    LOGN("native: map vop %p hdmi %p phy %p cru %p\n", Vop, Hdmi, Phy, Cru);
    Mapped = (Vop && Hdmi && Phy && Cru);
    return Mapped;
}

static ULONG VopR(ULONG Offset) { return READ_REGISTER_ULONG((PULONG)(Vop + Offset)); }
static VOID VopW(ULONG Offset, ULONG Value) { WRITE_REGISTER_ULONG((PULONG)(Vop + Offset), Value); }

/* DW-HDMI registers are byte wide at 32-bit stride. */
static UCHAR HdmiR(ULONG Reg) { return (UCHAR)READ_REGISTER_ULONG((PULONG)(Hdmi + (Reg << 2))); }
static VOID HdmiW(ULONG Reg, ULONG Value) { WRITE_REGISTER_ULONG((PULONG)(Hdmi + (Reg << 2)), Value & 0xff); }
static VOID HdmiMod(ULONG Reg, ULONG Mask, ULONG Data) { HdmiW(Reg, (HdmiR(Reg) & ~Mask) | (Data & Mask)); }

static UCHAR PhyR(ULONG Reg) { return (UCHAR)READ_REGISTER_ULONG((PULONG)(Phy + (Reg << 2))); }
static VOID PhyW(ULONG Reg, ULONG Value) { WRITE_REGISTER_ULONG((PULONG)(Phy + (Reg << 2)), Value & 0xff); }
static VOID PhyMod(ULONG Reg, ULONG Mask, ULONG Data) { PhyW(Reg, (PhyR(Reg) & ~Mask) | (Data & Mask)); }

static BOOLEAN
PhyWait(_In_ ULONG Reg, _In_ ULONG Bit)
{
    ULONG Try;

    for (Try = 0; Try < 100; ++Try)
    {
        if (PhyR(Reg) & Bit)
            return TRUE;
        KeStallExecutionProcessor(100);
    }
    return FALSE;
}

/* ---- Innosilicon HDMI PHY (RK3328) -------------------------------------- */

static BOOLEAN
PhySetPixelClock(_In_ ULONG PixelHz)
{
    const INNO_PRE_PLL *Cfg;
    ULONG Val;

    for (Cfg = InnoPrePll; Cfg->PixelClock != 0; ++Cfg)
    {
        if (Cfg->PixelClock == PixelHz && Cfg->TmdsClock == PixelHz)
            break;
    }
    if (Cfg->PixelClock == 0)
    {
        LOGN("native: no pre-PLL setting for %lu Hz\n", PixelHz);
        return FALSE;
    }
    LOGN("native: pre-PLL %lu Hz prediv %u fbdiv %u frac %06lx vco5 %u\n", PixelHz, Cfg->PreDiv, Cfg->FbDiv,
         Cfg->FracDiv, Cfg->VcoDiv5);

    PhyMod(0xa0, 0x01, 0x01);                                   /* pre-PLL power down */
    PhyMod(0xa0, 0x02, (Cfg->VcoDiv5 & 1) << 1);
    PhyW(0xa1, Cfg->PreDiv & 0x3f);
    Val = 0x40;                                                 /* spread spectrum off */
    if (!Cfg->FracDiv)
        Val |= 0x30;                                            /* fractional divider disabled */
    PhyW(0xa2, ((Cfg->FbDiv >> 8) & 0xf) | Val);
    PhyW(0xa3, Cfg->FbDiv & 0xff);
    PhyW(0xa5, (Cfg->PclkDivA & 0x1f) | ((Cfg->PclkDivB & 3) << 5));
    PhyW(0xa6, (Cfg->PclkDivD & 0x1f) | ((Cfg->PclkDivC & 3) << 5));
    PhyW(0xa4, (Cfg->TmdsDivC & 3) | ((Cfg->TmdsDivB & 3) << 2) | ((Cfg->TmdsDivA & 3) << 4));
    PhyW(0xd3, Cfg->FracDiv & 0xff);
    PhyW(0xd2, (Cfg->FracDiv >> 8) & 0xff);
    PhyW(0xd1, (Cfg->FracDiv >> 16) & 0xff);
    PhyMod(0xa0, 0x01, 0);                                      /* power up */
    if (!PhyWait(0xa9, 0x01))
    {
        LOGN("native: pre-PLL did not lock\n");
        return FALSE;
    }
    LOGN("native: pre-PLL locked\n");
    return TRUE;
}

static BOOLEAN
PhyPowerOn(_In_ ULONG TmdsHz)
{
    const INNO_POST_PLL *Post;
    const INNO_PHY_CFG *Tune;
    ULONG V;

    for (Post = InnoPostPll; Post->TmdsClock != 0; ++Post)
    {
        if (TmdsHz <= Post->TmdsClock)
            break;
    }
    for (Tune = InnoPhyCfg; Tune->TmdsClock != 0; ++Tune)
    {
        if (TmdsHz <= Tune->TmdsClock)
            break;
    }
    if (Post->TmdsClock == 0 || Tune->TmdsClock == 0)
    {
        LOGN("native: TMDS %lu Hz out of PHY range\n", TmdsHz);
        return FALSE;
    }
    LOGN("native: post-PLL for %lu Hz: prediv %u fbdiv %u postdiv %u\n", TmdsHz, Post->PreDiv, Post->FbDiv,
         Post->PostDiv);

    PhyMod(0x02, 0x01, 0);                                      /* PDATA off */
    PhyMod(0xaa, 0x01, 0x01);                                   /* post-PLL power down */
    PhyW(0xac, Post->FbDiv & 0xff);
    if (Post->PostDiv == 1)
    {
        PhyW(0xab, ((Post->FbDiv >> 8) << 7) | (Post->PreDiv & 0x1f));
        PhyW(0xaa, 0x02 | 0x01);
    }
    else
    {
        PhyW(0xad, ((Post->PostDiv / 2) - 1) & 0x3);
        PhyW(0xab, ((Post->FbDiv >> 8) << 7) | (Post->PreDiv & 0x1f));
        PhyW(0xaa, 0x0c | 0x02 | 0x01);
    }
    for (V = 0; V < 14; ++V)
        PhyW(0xb5 + V, Tune->Regs[V]);
    for (V = 0; V < 4; ++V)
        PhyMod(0xc8 + V, 0xc0, 0x00);                           /* ESD detect 340 mV */
    if (Tune->TmdsClock > 340000000)
    {
        PhyW(0xc5, 0x80);
        PhyW(0xc6, 0);
        PhyW(0xc7, 3 << 1);
        PhyMod(0xc5, 0x80, 0);
    }
    else
    {
        PhyW(0xc5, 0x80);                                       /* bypass terminator calibration */
        if (Tune->TmdsClock > 165000000)
            PhyMod(0xc8, 0x3f, 0x20 | 0x10);
        for (V = 0; V < 3; ++V)
            PhyMod(0xc9 + V, 0x3f, 0x10);
    }
    PhyMod(0xaa, 0x01, 0);                                      /* post-PLL power up */
    PhyMod(0xb0, 0x04, 0x04);                                   /* bandgap */
    PhyMod(0xb2, 0x0f, 0x0f);                                   /* TMDS drivers */
    if (!PhyWait(0xaf, 0x01))
    {
        LOGN("native: post-PLL did not lock\n");
        return FALSE;
    }
    LOGN("native: post-PLL locked\n");
    PhyMod(0x02, 0x01, 0x01);                                   /* PDATA on */
    PhyW(0x05, 0x22);                                           /* PHY ESD irq enables as U-Boot */
    PhyW(0x07, 0x22);
    return TRUE;
}

static VOID
PhyInit(VOID)
{
    /* Use PHY-internal register control of rxsense/poweron/pllpd/pdata. */
    PhyW(0x01, 0x04 | 0x02 | 0x01);
    PhyW(0x02, 0x80 | 0x10 | 0x01);
    PhyW(0x05, 0);
    PhyW(0x07, 0);
}

/* ---- DW-HDMI TX --------------------------------------------------------- */

static VOID
HdmiConfigure(_In_ const RK3328_TIMING *T, _In_ BOOLEAN HdmiMode)
{
    ULONG Hbl = T->HFront + T->HSync + T->HBack;
    ULONG Vbl = T->VFront + T->VSync + T->VBack;
    ULONG Inv = (T->VSyncHigh ? 0x40 : 0) | (T->HSyncHigh ? 0x20 : 0) | 0x10 | (HdmiMode ? 0x08 : 0);

    /* av_composer */
    HdmiW(0x1000, Inv);
    HdmiW(0x1002, T->HActive >> 8);
    HdmiW(0x1001, T->HActive);
    HdmiW(0x1006, T->VActive >> 8);
    HdmiW(0x1005, T->VActive);
    HdmiW(0x1004, Hbl >> 8);
    HdmiW(0x1003, Hbl);
    HdmiW(0x1007, Vbl);
    HdmiW(0x1009, T->HFront >> 8);
    HdmiW(0x1008, T->HFront);
    HdmiW(0x100c, T->VFront);
    HdmiW(0x100b, T->HSync >> 8);
    HdmiW(0x100a, T->HSync);
    HdmiW(0x100d, T->VSync);
}

static VOID
HdmiEnableVideo(VOID)
{
    ULONG Clkdis;

    /* enable_video_path (audio clock left to the audio driver) */
    HdmiW(0x1011, 12);
    HdmiW(0x1012, 32);
    HdmiW(0x1013, 1);
    HdmiW(0x1014, 0x0b);
    HdmiW(0x1015, 0x16);
    HdmiW(0x1016, 0x21);
    HdmiW(0x4004, 0x00);                                        /* CSC bypass */
    Clkdis = HdmiR(0x4001);
    Clkdis &= ~0x01;                                            /* pixel clock */
    HdmiW(0x4001, Clkdis);
    Clkdis &= ~0x02;                                            /* TMDS clock */
    HdmiW(0x4001, Clkdis);

    /* video_packetize */
    HdmiW(0x0801, 0);
    HdmiMod(0x0802, 0x01, 0x01);
    HdmiMod(0x0804, 0x10 | 0x04, 0x00 | 0x04);
    HdmiMod(0x0802, 0x20, 1 << 5);
    HdmiW(0x0803, 0x00);
    HdmiMod(0x0804, 0x40 | 0x20 | 0x08, 0x40);
    HdmiMod(0x0802, 0x02 | 0x04, 0x02 | 0x04);
    HdmiMod(0x0804, 0x03, 0x03);

    /* video_csc: RGB in, RGB out, 8 bits */
    HdmiW(0x4100, 0x00);
    HdmiMod(0x4101, 0xf0, 0x00);

    /* video_sample: RGB888 1x24 */
    HdmiW(0x0200, (0x01 << 0));
    HdmiW(0x0201, 0x4 | 0x2 | 0x1);
    HdmiW(0x0202, 0);
    HdmiW(0x0203, 0);
    HdmiW(0x0204, 0);
    HdmiW(0x0205, 0);
    HdmiW(0x0206, 0);
    HdmiW(0x0207, 0);
}

static VOID
HdmiClearOverflow(VOID)
{
    ULONG Val, Count;

    HdmiW(0x4002, (UCHAR)~0x02);                                /* TMDS software reset */
    Val = HdmiR(0x1000);
    for (Count = 0; Count < 4; ++Count)
        HdmiW(0x1000, Val);
}

/* ---- VOP ----------------------------------------------------------------- */

#define VOP_SYS_CTRL    0x008
#define VOP_DSP_CTRL0   0x010
#define VOP_DSP_CTRL1   0x014
#define VOP_CFG_DONE    0x000
#define VOP_WIN0_CTRL0  0x100
#define VOP_WIN0_COLKEY 0x108
#define VOP_WIN0_VIR    0x10c
#define VOP_WIN0_MST    0x110
#define VOP_WIN0_ACT    0x118
#define VOP_WIN0_DSPINF 0x11c
#define VOP_WIN0_DSPST  0x120
#define VOP_POST_HACT   0x600
#define VOP_POST_VACT   0x604
#define VOP_HTOTAL      0x618
#define VOP_HACT        0x61c
#define VOP_VTOTAL      0x620
#define VOP_VACT        0x624

static VOID
VopProgram(_In_ const RK3328_TIMING *T, _In_ ULONG Fb, _In_ ULONG Pitch)
{
    ULONG Hsync = T->HSync, Hbp = T->HBack, Hact = T->HActive, Hfp = T->HFront;
    ULONG Vsync = T->VSync, Vbp = T->VBack, Vact = T->VActive, Vfp = T->VFront;
    ULONG Pol = (1 << 3) | (T->HSyncHigh ? 1 : 0) | (T->VSyncHigh ? 2 : 0);   /* DCLK invert as U-Boot */
    ULONG Lb;
    ULONG Val;

    /* rkvop_mode_set */
    Val = VopR(VOP_DSP_CTRL1);
    VopW(VOP_DSP_CTRL1, (Val & ~(0xfUL << 20)) | (Pol << 20));
    Val = VopR(VOP_SYS_CTRL);
    Val &= ~(1UL << 22);                                        /* out of standby */
    Val = (Val & ~((1UL << 15) | (1UL << 14) | (1UL << 13) | (1UL << 12))) | (1UL << 13); /* HDMI out */
    VopW(VOP_SYS_CTRL, Val);
    VopW(VOP_DSP_CTRL0, (VopR(VOP_DSP_CTRL0) & ~0xfUL) | 15);   /* 10-bit RGBaaa out as U-Boot */
    VopW(VOP_HTOTAL, (Hsync & 0x1fff) | (((Hsync + Hbp + Hact + Hfp) & 0x1fff) << 16));
    VopW(VOP_HACT, ((Hsync + Hbp + Hact) & 0x1fff) | (((Hsync + Hbp) & 0x1fff) << 16));
    VopW(VOP_VTOTAL, (Vsync & 0x1fff) | (((Vsync + Vbp + Vact + Vfp) & 0x1fff) << 16));
    VopW(VOP_VACT, ((Vsync + Vbp + Vact) & 0x1fff) | (((Vsync + Vbp) & 0x1fff) << 16));
    VopW(VOP_POST_HACT, ((Hsync + Hbp + Hact) & 0x1fff) | (((Hsync + Hbp) & 0x1fff) << 16));
    VopW(VOP_POST_VACT, ((Vsync + Vbp + Vact) & 0x1fff) | (((Vsync + Vbp) & 0x1fff) << 16));
    VopW(VOP_CFG_DONE, 1);

    /* rkvop_enable: WIN0 ARGB8888 */
    VopW(VOP_WIN0_ACT, ((Hact - 1) & 0x1fff) | (((Vact - 1) & 0x1fff) << 16));
    VopW(VOP_WIN0_DSPST, ((Hsync + Hbp) & 0x1fff) | (((Vsync + Vbp) & 0x1fff) << 16));
    VopW(VOP_WIN0_DSPINF, ((Hact - 1) & 0xfff) | (((Vact - 1) & 0xfff) << 16));
    VopW(VOP_WIN0_COLKEY, VopR(VOP_WIN0_COLKEY) & ~(0x80000000UL | 0x3fffffffUL));
    VopW(VOP_WIN0_VIR, (Pitch / 4) & 0x3fff);
    Lb = Hact > 2560 ? 2 : Hact > 1920 ? 3 : Hact > 1280 ? 4 : 5;
    VopW(VOP_WIN0_CTRL0, (VopR(VOP_WIN0_CTRL0) & ~((7UL << 5) | (7UL << 1) | 1UL)) | (Lb << 5) | 1UL);
    VopW(VOP_WIN0_MST, Fb);
    VopW(VOP_CFG_DONE, 1);
}

static VOID
VopDclkReset(VOID)
{
    /* CRU SOFTRST_CON8 bit 7 = dclk_vop reset (resets = <cru 0x87>), hiword write. */
    PULONG Reg = (PULONG)(Cru + 0x300 + 8 * 4);

    WRITE_REGISTER_ULONG(Reg, (1UL << (7 + 16)) | (1UL << 7));
    KeStallExecutionProcessor(20);
    WRITE_REGISTER_ULONG(Reg, (1UL << (7 + 16)));
    KeStallExecutionProcessor(20);
}

/* ---- entry point --------------------------------------------------------- */

NTSTATUS
Rk3328NativeSetMode(_In_ ULONG Index, _In_ ULONG FramebufferPhys, _In_ ULONG Pitch)
{
    const RK3328_TIMING *T = Rk3328NativeMode(Index);
    ULONG ClkSel40;

    if (T == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!MapAll())
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    LOGN("native: set mode %lux%lu pixclk %lu Hz fb %08lx pitch %lu\n", T->HActive, T->VActive, T->PixelHz,
         FramebufferPhys, Pitch);
    ClkSel40 = READ_REGISTER_ULONG((PULONG)(Cru + 0x100 + 40 * 4));
    LOGN("native: CRU CLKSEL40 %08lx (dclk_lcdc source: %s, src PLL %s, div %lu), PHY 0xa0..0xa6 %02x %02x %02x %02x %02x %02x %02x\n",
         ClkSel40, (ClkSel40 & 2) ? "dclk_lcdc_src" : "hdmiphy", (ClkSel40 & 1) ? "CPLL" : "GPLL",
         (ClkSel40 >> 8) & 0xff, PhyR(0xa0), PhyR(0xa1), PhyR(0xa2), PhyR(0xa3), PhyR(0xa4), PhyR(0xa5), PhyR(0xa6));

    PhyInit();
    HdmiConfigure(T, TRUE);
    if (!PhySetPixelClock(T->PixelHz))
        return STATUS_DEVICE_NOT_READY;
    /*
     * dclk_lcdc: U-Boot runs it from CPLL/GPLL through dclk_lcdc_src (CLKSEL40 bit 1 = 1), which is exact for
     * 148.5 MHz (594 MHz / 4, or 1188 MHz / 8). Keep that source whenever it already matches the target; otherwise take the
     * PHY pre-PLL output (hdmiphy): CLKSEL40 bit 1 = 0 and CRU MISC_CON bit 13 = 0 (hdmi_phy rather than xin24m).
     */
    {
        ULONG Sel = READ_REGISTER_ULONG((PULONG)(Cru + 0x100 + 40 * 4));
        ULONGLONG Pll = CruPllHz((Sel & 1) ? 0x40 : 0x60);   /* CPLL or GPLL as the boot loader left it (594 or 1188 MHz) */
        ULONGLONG Cur = Pll / (((Sel >> 8) & 0xff) + 1);

        if ((Sel & 2) && Cur >= (ULONGLONG)T->PixelHz * 99 / 100 && Cur <= (ULONGLONG)T->PixelHz * 101 / 100)
        {
            LOGN("native: keeping dclk_lcdc_src at %I64u Hz\n", Cur);
        }
        else
        {
            ULONG Misc = READ_REGISTER_ULONG((PULONG)(Cru + 0x84));

            LOGN("native: dclk_lcdc_src gives %I64u Hz; switching dclk to hdmiphy (MISC_CON %08lx)\n", Cur, Misc);
            WRITE_REGISTER_ULONG((PULONG)(Cru + 0x84), (1UL << (13 + 16)) | 0);
            WRITE_REGISTER_ULONG((PULONG)(Cru + 0x100 + 40 * 4), (1UL << (1 + 16)) | 0);
            LOGN("native: CLKSEL40 now %08lx MISC_CON now %08lx\n",
                 (ULONG)READ_REGISTER_ULONG((PULONG)(Cru + 0x100 + 40 * 4)),
                 (ULONG)READ_REGISTER_ULONG((PULONG)(Cru + 0x84)));
        }
    }
    VopProgram(T, FramebufferPhys, Pitch);
    VopDclkReset();
    if (!PhyPowerOn(T->PixelHz))
        return STATUS_DEVICE_NOT_READY;
    HdmiEnableVideo();
    HdmiClearOverflow();
    VopW(VOP_CFG_DONE, 1);
    LOGN("native: PHY post: 0x02=%02x 0xa9=%02x 0xaf=%02x 0xb0=%02x 0xb2=%02x; HDMI MC_SWRSTZ %02x FC_INVIDCONF %02x "
         "IH_PHY_STAT0 %02x\n", PhyR(0x02), PhyR(0xa9), PhyR(0xaf), PhyR(0xb0), PhyR(0xb2), HdmiR(0x4002),
         HdmiR(0x1000), HdmiR(0x0104));

    LOGN("native: mode set done: VOP sys_ctrl %08lx dsp_ctrl0 %08lx htotal %08lx vtotal %08lx win0 %08lx mst %08lx; "
         "HDMI invidconf %02x phy_stat0 %02x clkdis %02x\n",
         VopR(VOP_SYS_CTRL), VopR(VOP_DSP_CTRL0), VopR(VOP_HTOTAL), VopR(VOP_VTOTAL), VopR(VOP_WIN0_CTRL0),
         VopR(VOP_WIN0_MST), HdmiR(0x1000), HdmiR(0x3004), HdmiR(0x4001));
    return STATUS_SUCCESS;
}
