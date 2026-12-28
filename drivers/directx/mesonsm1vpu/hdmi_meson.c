/*
 * PROJECT:     LiberNT Amlogic SM1 VPU display miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     HDMI cold start: 1920x1080p60 from the VPU encoder through the DesignWare HDMI transmitter
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * The vendor loader of the S905X3 leaves only a CVBS framebuffer running. This module
 * brings up the HDMI output with a fixed CEA mode (VIC 16, 148.5 MHz, RGB
 * 8 bit on the wire, YCbCr 4:4:4 from the VPU): HDMI PLL and video clocks,
 * ENCP timing, the Amlogic HDMI TX wrapper and PHY, and the DesignWare
 * frame composer, packetizer and colour conversion. Sequences follow the
 * techniques of the Linux meson DRM driver and the Synopsys dw-hdmi core.
 * A loader that already drives HDMI is left untouched.
 */

#include "softgpu.h"
#include <libernt/drivers/fdtdrv.h>
#include <libernt/drivers/mesonsc2.h>
#include "hdmi_meson.h"

#define HDMI_REG(Reg) ((ULONG)(Reg) << 2)

#define HHI_MEM_PD_REG0        0x100
#define HHI_GCLK_MPEG2         0x148
#define HHI_VID_CLK_DIV        0x164
#define HHI_VID_CLK_CNTL       0x17c
#define HHI_VID_CLK_CNTL2      0x194
#define HHI_VID_PLL_CLK_DIV    0x1a0
#define HHI_HDMI_CLK_CNTL      0x1cc
#define HHI_HDMI_PLL_CNTL      0x320
#define HHI_HDMI_PLL_CNTL2     0x324
#define HHI_HDMI_PLL_CNTL3     0x328
#define HHI_HDMI_PLL_CNTL4     0x32c
#define HHI_HDMI_PLL_CNTL5     0x330
#define HHI_HDMI_PLL_CNTL6     0x334
#define HHI_HDMI_PLL_CNTL7     0x338
#define HHI_HDMI_PHY_CNTL0     0x3a0
#define HHI_HDMI_PHY_CNTL1     0x3a4
#define HHI_HDMI_PHY_CNTL3     0x3ac
#define HHI_HDMI_PHY_CNTL5     0x3b4
#define HHI_HDMI_PLL_COUNT     7
#define HHI_MIN_SIZE           (HHI_HDMI_PHY_CNTL5 + sizeof(ULONG))

#define GCLK_MPEG2_HTX_PCLK    (1UL << 4)
#define GCLK_MPEG2_VPU_INTR    (1UL << 25)
#define HDMI_CLK_CNTL_ENABLE   0x100
#define HDMI_CLK_PIXEL_SEL     (0xfUL << 16)
#define HDMI_CLK_SYS_SEL       (0x7UL << 9)
#define HDMI_CLK_SYS_DIV       0x7fUL
#define HDMI_CLK_SYS_EN        (1UL << 8)

#define HDMI_PLL_M             0x7b
#define HDMI_PLL_FRAC          0x18000
#define HDMI_PLL_BASE          0x0b3a0400
#define HDMI_PLL_LOOP          0x39270000
#define HDMI_PLL_ENABLE_RESET  (3UL << 28)
#define HDMI_PLL_RESET         (1UL << 29)
#define HDMI_PLL_LOCK          (3UL << 30)
#define HDMI_PLL_OD1_SHIFT     16
#define HDMI_PLL_OD2_SHIFT     18
#define HDMI_PLL_OD3_SHIFT     20
#define HDMI_PLL_OD_MASK       3UL
#define HDMI_PLL_LOCK_TRIES    10
#define HDMI_PLL_LOCK_US       10000

#define VID_PLL_EN             (1UL << 19)
#define VID_PLL_BYPASS         (1UL << 18)
#define VID_PLL_PRESET         (1UL << 15)
#define VID_PLL_SEL_MASK       (3UL << 16)
#define VID_PLL_SHIFT_MASK     0x7fffUL
#define VID_PLL_DIV5_SHIFT_VAL 0x739c
#define VID_PLL_DIV5_SEL       2UL

#define VID_CLK_SEL_MASK       (7UL << 16)
#define VID_CLK_EN             (1UL << 19)
#define VID_CLK_DIV1_EN        (1UL << 0)
#define VID_CLK_DIV_MASK       0xffUL
#define VID_CLK_ENCP_SEL_MASK  (0xfUL << 24)
#define VID_CLK2_ENCP_EN       (1UL << 2)
#define VID_CLK2_HDMI_TX_EN    (1UL << 5)
#define VID_CLK2_HDMI_FE_EN    (1UL << 9)
#define HDMI_CLK_FE_SEL        (0xfUL << 20)

#define PHY_CNTL1_INIT         0x03900000
#define PHY_CNTL0_INIT         0x000b4242
#define PHY_CNTL0_1485         0x33eb4242
#define PHY_CNTL3_1485         0x2ab0ff3b
#define PHY_CNTL5_1485         0x00000003

#define HDMITX_TOP_G12A_OFFSET 0x8000
#define TOP_SW_RESET           0x000
#define TOP_CLK_CNTL           0x001
#define TOP_INTR_MASKN         0x003
#define TOP_BIST_CNTL          0x006
#define TOP_TMDS_CLK_PTTN_01   0x00a
#define TOP_TMDS_CLK_PTTN_23   0x00b
#define TOP_TMDS_CLK_PTTN_CNTL 0x00c
#define TOP_STAT0              0x00e

#define DW_DESIGN_ID           0x0000
#define DW_REVISION_ID         0x0001
#define DW_IH_MUTE_FC_STAT2    0x0182
#define DW_TX_INVID0           0x0200
#define DW_TX_INSTUFFING       0x0201
#define DW_TX_GYDATA0          0x0202
#define DW_VP_PR_CD            0x0801
#define DW_VP_STUFF            0x0802
#define DW_VP_REMAP            0x0803
#define DW_VP_CONF             0x0804
#define DW_FC_INVIDCONF        0x1000
#define DW_FC_INHACTV0         0x1001
#define DW_FC_INHBLANK0        0x1003
#define DW_FC_INVACTV0         0x1005
#define DW_FC_INVBLANK         0x1007
#define DW_FC_HSYNCINDELAY0    0x1008
#define DW_FC_HSYNCINWIDTH0    0x100a
#define DW_FC_VSYNCINDELAY     0x100c
#define DW_FC_VSYNCINWIDTH     0x100d
#define DW_FC_CTRLDUR          0x1011
#define DW_FC_EXCTRLDUR        0x1012
#define DW_FC_EXCTRLSPAC       0x1013
#define DW_FC_CH0PREAM         0x1014
#define DW_FC_CH1PREAM         0x1015
#define DW_FC_CH2PREAM         0x1016
#define DW_FC_AVICONF3         0x1017
#define DW_FC_AVICONF0         0x1019
#define DW_FC_AVICONF1         0x101a
#define DW_FC_AVICONF2         0x101b
#define DW_FC_AVIVID           0x101c
#define DW_FC_AVIETB0          0x101d
#define DW_FC_DATAUTO3         0x10b7
#define DW_FC_PRCONF           0x10e0
#define DW_IH_I2CM_STAT0       0x0105
#define DW_IH_MUTE_I2CM_STAT0  0x0185
#define DW_I2CM_SLAVE          0x7e00
#define DW_I2CM_ADDRESS        0x7e01
#define DW_I2CM_DATAI          0x7e03
#define DW_I2CM_OPERATION      0x7e04
#define DW_I2CM_INT            0x7e05
#define DW_I2CM_CTLINT         0x7e06
#define DW_I2CM_DIV            0x7e07
#define DW_I2CM_SEGADDR        0x7e08
#define DW_I2CM_SOFTRSTZ       0x7e09
#define DW_I2CM_SEGPTR         0x7e0a
#define I2CM_OP_READ           0x01
#define I2CM_OP_READ_EXT       0x02
#define I2CM_INT_DONE_POL      0x08
#define I2CM_CTLINT_NAC_POL    0x80
#define I2CM_CTLINT_ARB_POL    0x08
#define I2CM_STAT_DONE         0x02
#define I2CM_STAT_ERROR        0x01
#define EDID_DDC_ADDRESS       0x50
#define EDID_SEGMENT_ADDRESS   0x30
#define EDID_BLOCK_SIZE        128
#define EDID_MAX_BLOCKS        4
#define EDID_I2C_POLL_US       100
#define EDID_I2C_POLL_TRIES    1000
#define CEA_VIC_1080P60        16
#define DW_MC_CLKDIS           0x4001
#define DW_MC_SWRSTZ           0x4002
#define DW_MC_FLOWCTRL         0x4004
#define DW_CSC_CFG             0x4100
#define DW_CSC_SCALE           0x4101
#define DW_CSC_COEF_A1_MSB     0x4102
#define DW_A_HDCPCFG0          0x5000
#define DW_A_HDCPCFG1          0x5001
#define DW_A_VIDPOLCFG         0x5009

#define MC_CLKDIS_ALL          0x7f
#define MC_CLKDIS_PIXEL        0x01
#define MC_CLKDIS_TMDS         0x02
#define MC_CLKDIS_AUDIO        0x08
#define MC_CLKDIS_CSC          0x10
#define MC_SWRSTZ_TMDS_REQ     0x02
#define DATAUTO3_GCP_AUTO      0x04

#define VPU_VIU_VENC_MUX_CTRL  0x271a
#define VPU_HDMI_SETTING       0x271b
#define VPU_HDMI_FMT_CTRL      0x2743
#define VPU_VIU_VENC_MUX_ENCP  0xa
#define VPU_HDMI_ENCP_TO_HDMI  (1UL << 1)
#define VPU_HDMI_INV_HSYNC     (1UL << 2)
#define VPU_HDMI_INV_VSYNC     (1UL << 3)
#define VPU_HDMI_OUT_CBYCR     (4UL << 5)
#define VPU_HDMI_WR_CLK_MASK   (0xfUL << 8)

#define VENC_VDAC_SETTING      0x1b7e
#define ENCI_VIDEO_EN          0x1b57
#define ENCP_VIDEO_EN          0x1b80
#define VENC_DVI_SETTING       0x1b62
#define ENCP_VIDEO_MODE        0x1b8d
#define ENCP_VIDEO_MODE_ADV    0x1b8e
#define VENC_VIDEO_PROG_MODE   0x1b68
#define ENCP_VIDEO_FILT_CTRL   0x1bb8
#define ENCP_VIDEO_YFP1_HTIME  0x1b94
#define ENCP_VIDEO_YFP2_HTIME  0x1b95
#define ENCP_VIDEO_MAX_PXCNT   0x1b97
#define ENCP_VIDEO_HSPULS_BEGIN 0x1b98
#define ENCP_VIDEO_HSPULS_END  0x1b99
#define ENCP_VIDEO_HSPULS_SWITCH 0x1b9a
#define ENCP_VIDEO_VSPULS_BEGIN 0x1b9b
#define ENCP_VIDEO_VSPULS_END  0x1b9c
#define ENCP_VIDEO_VSPULS_BLINE 0x1b9d
#define ENCP_VIDEO_VSPULS_ELINE 0x1b9e
#define ENCP_VIDEO_HAVON_END   0x1ba3
#define ENCP_VIDEO_HAVON_BEGIN 0x1ba4
#define ENCP_VIDEO_VAVON_BLINE 0x1ba6
#define ENCP_VIDEO_HSO_BEGIN   0x1ba7
#define ENCP_VIDEO_HSO_END     0x1ba8
#define ENCP_VIDEO_VSO_BEGIN   0x1ba9
#define ENCP_VIDEO_VSO_END     0x1baa
#define ENCP_VIDEO_VSO_BLINE   0x1bab
#define ENCP_VIDEO_VSO_ELINE   0x1bac
#define ENCP_VIDEO_MAX_LNCNT   0x1bae
#define ENCP_VIDEO_VAVON_ELINE 0x1baf
#define ENCP_DVI_HSO_BEGIN     0x1c30
#define ENCP_DVI_HSO_END       0x1c31
#define ENCP_DVI_VSO_BLINE_EVN 0x1c32
#define ENCP_DVI_VSO_ELINE_EVN 0x1c34
#define ENCP_DVI_VSO_BEGIN_EVN 0x1c36
#define ENCP_DVI_VSO_END_EVN   0x1c38
#define ENCP_DE_H_BEGIN        0x1c3a
#define ENCP_DE_H_END          0x1c3b
#define ENCP_DE_V_BEGIN_EVEN   0x1c3c
#define ENCP_DE_V_END_EVEN     0x1c3d
#define ENCP_VIDEO_MODE_DE_V_HIGH (1UL << 14)

#define VPP_POSTBLEND_H_SIZE   0x1d21
#define VPP_OUT_H_V_SIZE       0x1da5
#define VPP_OSD1_BLD_H_SCOPE   0x1df5
#define VPP_OSD1_BLD_V_SCOPE   0x1df6
#define OSD1_HDR2_CTRL         0x38a0
#define OSD1_HDR2_CTRL_CLEAR   ((1UL << 16) | (1UL << 13))
#define VPP_WRAP_OSD1_MATRIX_COEF00_01 0x3d60
#define VPP_WRAP_OSD1_MATRIX_COEF02_10 0x3d61
#define VPP_WRAP_OSD1_MATRIX_COEF11_12 0x3d62
#define VPP_WRAP_OSD1_MATRIX_COEF20_21 0x3d63
#define VPP_WRAP_OSD1_MATRIX_COEF22 0x3d64
#define VPP_WRAP_OSD1_MATRIX_OFFSET0_1 0x3d69
#define VPP_WRAP_OSD1_MATRIX_OFFSET2 0x3d6a
#define VPP_WRAP_OSD1_MATRIX_PRE_OFFSET0_1 0x3d6b
#define VPP_WRAP_OSD1_MATRIX_PRE_OFFSET2 0x3d6c
#define VPP_WRAP_OSD1_MATRIX_EN_CTRL 0x3d6d

#define RESET_APB_ID           0x13
#define RESET_TX_ID            0x42
#define RESET_PHY_ID           0x4f
#define RESET_LEVEL_OFFSET     0x7c   /* reset level bank 0, as in the meson-axg reset controller */
#define RESET_MIN_SIZE         (RESET_LEVEL_OFFSET + 3 * sizeof(ULONG))
#define RESET_BANK_BITS        32

#define HDMI_TX_PHYS           0xff600000ULL
#define SC2_HDMI_TX_PHYS       0xfe300000ULL
#define SC2_HDMI_PHY_BANDGAP   0x000b4242 /* vendor hdmitx_phy_bandgap_en_sc2 */
#define SC2_HDMI_PHY_1485      0x33eb4252 /* vendor set_phy_by_mode_sc2 */
#define SC2_HDMI_PLL_BASE      0x0b000400 /* vendor set_hpll_clk_out_sc2, 2.97 GHz */
#define SC2_HDMI_PLL_LOOP      0x39270008
#define SC2_CLOCK_PHYS         0xfe000000ULL
#define SC2_CLOCK_MIN_SIZE     0xe8
#define SC2_PLL_PHYS           0xfe008000ULL
#define SC2_PLL_MIN_SIZE       0x218
#define TOP_CLK_VIDEO          0x33 /* vendor config_hdmi20_tx */
#define HDMI_RESET_PHYS        0xffd01004ULL
#define HDMI_TX_MIN_SIZE       0x10000

#define MODE_VENC_LATENCY      2

/*
 * ENCP register image of one mode.  Zero in an optional field means the register is left as the reset state has it,
 * which is how the reference loader (U-Boot meson_venc) treats a mode it has no table entry for.
 */
typedef struct _HDMI_ENCP
{
    ULONG DviSettings, VideoMode, VideoModeAdv;
    ULONG ProgMode, FiltCtrl;                 /* 0: not written */
    ULONG Yfp1, Yfp2, MaxPx;
    ULONG HspBegin, HspEnd, HspSwitch;
    ULONG VspBegin, VspEnd, VspBline, VspEline;
    ULONG HavBegin, HavEnd, VavBline, VavEline;
    ULONG HsoBegin, HsoEnd, VsoBegin, VsoEnd, VsoBline, VsoEline;
    ULONG MaxLn;
} HDMI_ENCP;

typedef struct _HDMI_TIMING
{
    ULONG Vic;                                /* CEA-861 video identification code */
    ULONG Width, Height;
    ULONG HTotal, HSyncStart, HSyncEnd;
    ULONG VTotal, VSyncStart, VSyncEnd;
    ULONG PllOd1, PllOd2, PllOd3;             /* register encoding: 0 = /1, 1 = /2, 2 = /4 */
    HDMI_ENCP Encp;
} HDMI_TIMING;

static const HDMI_TIMING HdmiTimings[] =
{
    {   /* VIC 16: 1920x1080p60, 148.5 MHz, PLL 2.97 GHz /1 /2 /2 /5; ENCP image generated from the timing */
        16, 1920, 1080, 2200, 2008, 2052, 1125, 1084, 1089, 0, 1, 1,
        { 0 },
    },
    {   /* VIC 4: 1280x720p60, 74.25 MHz, PLL 2.97 GHz /2 /2 /2 /5; ENCP image generated from the timing */
        4, 1280, 720, 1650, 1390, 1430, 750, 725, 730, 1, 1, 1,
        { 0 },
    },
};

#define HDMI_TIMING_COUNT      (sizeof(HdmiTimings) / sizeof(HdmiTimings[0]))

static const MSM1_SOC Msm1Socs[] =
{
    { "amlogic,meson-g12a-vpu", "amlogic,meson-g12a-dw-hdmi", HDMI_TX_PHYS, HHI_HDMI_PHY_CNTL0, 0, HHI_MIN_SIZE,
      PHY_CNTL0_1485, HDMI_PLL_BASE, HDMI_PLL_LOOP, FALSE, FALSE, L"Amlogic S905X3 (SM1) VPU" },
    { "amlogic,meson-sc2-vpu", "amlogic,meson-sc2-dw-hdmi", SC2_HDMI_TX_PHYS, 0, SC2_HDMI_PHY_BANDGAP,
      2 * sizeof(ULONG), SC2_HDMI_PHY_1485, SC2_HDMI_PLL_BASE, SC2_HDMI_PLL_LOOP, TRUE, TRUE,
      L"Amlogic S905X4 (SC2) VPU" },
};

typedef struct _HDMI_ENV
{
    const MSM1_SOC *Soc;
    PFDT_DRIVER_TREE VpuTree;
    PUCHAR Vpu;
    ULONG VpuSize;
    PUCHAR Hhi;
    ULONG HhiSize;
    FDT_DRIVER_TREE TxTree;
    BOOLEAN TxOpen;
    PUCHAR Tx;
    ULONG TxSize;
    FDT_DRIVER_TREE ResetTree;
    BOOLEAN ResetOpen;
    PUCHAR Reset;
    ULONG ResetSize;
    FDT_DRIVER_TREE ClockTree;
    BOOLEAN ClockOpen;
    PUCHAR Clock;
    ULONG ClockSize;
    PUCHAR Pll;
    ULONG PllSize;
} HDMI_ENV, *PHDMI_ENV;

/* The S905X4 has the registers of the older HHI block in two blocks, clocks and PLLs, with the same bits. */
typedef struct _HDMI_MOVED_REGISTER
{
    USHORT Hhi;
    BOOLEAN InPll;
    USHORT Offset;
} HDMI_MOVED_REGISTER;

static const HDMI_MOVED_REGISTER HdmiSc2Registers[] =
{
    { HHI_VID_CLK_CNTL, FALSE, 0x0c0 },
    { HHI_VID_CLK_CNTL2, FALSE, 0x0c4 },
    { HHI_VID_CLK_DIV, FALSE, 0x0c8 },
    { HHI_HDMI_CLK_CNTL, FALSE, 0x0e0 },
    { HHI_VID_PLL_CLK_DIV, FALSE, 0x0e4 },
    { HHI_HDMI_PLL_CNTL, TRUE, 0x1c0 },
    { HHI_HDMI_PLL_CNTL2, TRUE, 0x1c4 },
    { HHI_HDMI_PLL_CNTL3, TRUE, 0x1c8 },
    { HHI_HDMI_PLL_CNTL4, TRUE, 0x1cc },
    { HHI_HDMI_PLL_CNTL5, TRUE, 0x1d0 },
    { HHI_HDMI_PLL_CNTL6, TRUE, 0x1d4 },
    { HHI_HDMI_PLL_CNTL7, TRUE, 0x1d8 },
    { HHI_HDMI_PHY_CNTL0, TRUE, 0x200 },
    { HHI_HDMI_PHY_CNTL1, TRUE, 0x204 },
    { HHI_HDMI_PHY_CNTL3, TRUE, 0x20c },
    { HHI_HDMI_PHY_CNTL5, TRUE, 0x214 },
};

/* What a mode change needs to bring the old picture back */
typedef struct _HDMI_SAVED_OUTPUT
{
    ULONG Pll[HHI_HDMI_PLL_COUNT];
    ULONG Phy;
    ULONG Route;
} HDMI_SAVED_OUTPUT, *PHDMI_SAVED_OUTPUT;

typedef struct _HDMI_COEFF_ROW
{
    USHORT Value[4];
} HDMI_COEFF_ROW;

static const HDMI_COEFF_ROW HdmiCscYuvToRgb709[3] =
{
    { { 0x2000, 0x7106, 0x7a02, 0x00a7 } },
    { { 0x2000, 0x3264, 0x0000, 0x7e6d } },
    { { 0x2000, 0x0000, 0x3b61, 0x7e25 } },
};

static const LONG HdmiOsd1MatrixRgbToYuv709[] =
{
    186, 627, 63, -102, -344, 448, 448, -406, -40
};

const MSM1_SOC *
Msm1FindSoc(_In_ PFDT_DRIVER_TREE Tree)
{
    const VOID *Compatible;
    ULONG Length, Index;

    Compatible = FdtGetProperty(&Tree->Fdt, Tree->Node, "compatible", &Length);
    for (Index = 0; Compatible != NULL && Index < RTL_NUMBER_OF(Msm1Socs); ++Index)
        if (FdtStringListContains(Compatible, Length, Msm1Socs[Index].Vpu))
            return &Msm1Socs[Index];
    return NULL;
}

NTSTATUS
Msm1OpenDisplayNode(_Out_ PFDT_DRIVER_TREE Tree)
{
    NTSTATUS Status = STATUS_NOT_FOUND;
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Msm1Socs); ++Index)
    {
        Status = FdtDriverOpenByCompatible(Msm1Socs[Index].Vpu, Tree);
        if (NT_SUCCESS(Status))
            break;
    }
    return Status;
}

static VOID
HdmiDelayMs(
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Delay;

    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
    {
        KeStallExecutionProcessor(Milliseconds * 1000);
        return;
    }
    Delay.QuadPart = -10000LL * Milliseconds;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
}

static ULONG
VpuRead(_In_ PHDMI_ENV Env, _In_ ULONG Register)
{
    ASSERT(HDMI_REG(Register) + sizeof(ULONG) <= Env->VpuSize);
    return READ_REGISTER_ULONG((PULONG)(Env->Vpu + HDMI_REG(Register)));
}

static VOID
VpuWrite(_In_ PHDMI_ENV Env, _In_ ULONG Register, _In_ ULONG Value)
{
    ASSERT(HDMI_REG(Register) + sizeof(ULONG) <= Env->VpuSize);
    WRITE_REGISTER_ULONG((PULONG)(Env->Vpu + HDMI_REG(Register)), Value);
}

static VOID
VpuUpdate(_In_ PHDMI_ENV Env, _In_ ULONG Register, _In_ ULONG Mask, _In_ ULONG Value)
{
    VpuWrite(Env, Register, (VpuRead(Env, Register) & ~Mask) | (Value & Mask));
}

static PULONG
HhiRegister(_In_ PHDMI_ENV Env, _In_ ULONG Offset)
{
    ULONG Index;

    for (Index = 0; Env->Clock != NULL && Index < RTL_NUMBER_OF(HdmiSc2Registers); ++Index)
        if (HdmiSc2Registers[Index].Hhi == Offset)
            return (PULONG)((HdmiSc2Registers[Index].InPll ? Env->Pll : Env->Clock) + HdmiSc2Registers[Index].Offset);
    ASSERT(Offset + sizeof(ULONG) <= Env->HhiSize);
    return (PULONG)(Env->Hhi + Offset);
}

static ULONG
HhiRead(_In_ PHDMI_ENV Env, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG(HhiRegister(Env, Offset));
}

static VOID
HhiWrite(_In_ PHDMI_ENV Env, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG(HhiRegister(Env, Offset), Value);
    KeMemoryBarrier();
}

static VOID
HhiUpdate(_In_ PHDMI_ENV Env, _In_ ULONG Offset, _In_ ULONG Mask, _In_ ULONG Value)
{
    HhiWrite(Env, Offset, (HhiRead(Env, Offset) & ~Mask) | (Value & Mask));
}

static ULONG
TopRead(_In_ PHDMI_ENV Env, _In_ ULONG Address)
{
    return READ_REGISTER_ULONG((PULONG)(Env->Tx + HDMITX_TOP_G12A_OFFSET + (Address << 2)));
}

static VOID
TopWrite(_In_ PHDMI_ENV Env, _In_ ULONG Address, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Env->Tx + HDMITX_TOP_G12A_OFFSET + (Address << 2)), Value);
    KeMemoryBarrier();
}

static UCHAR
DwRead(_In_ PHDMI_ENV Env, _In_ ULONG Address)
{
    ASSERT(Address < HDMITX_TOP_G12A_OFFSET);
    return READ_REGISTER_UCHAR(Env->Tx + Address);
}

static VOID
DwWrite(_In_ PHDMI_ENV Env, _In_ ULONG Address, _In_ ULONG Value)
{
    ASSERT(Address < HDMITX_TOP_G12A_OFFSET);
    WRITE_REGISTER_UCHAR(Env->Tx + Address, (UCHAR)Value);
    KeMemoryBarrier();
}

static VOID
DwUpdate(_In_ PHDMI_ENV Env, _In_ ULONG Address, _In_ ULONG Mask, _In_ ULONG Value)
{
    DwWrite(Env, Address, (DwRead(Env, Address) & ~Mask) | (Value & Mask));
}

static VOID
HdmiReleaseEnv(_Inout_ PHDMI_ENV Env)
{
    if (Env->Hhi != NULL)
        Env->VpuTree->Io->Unmap(Env->Hhi, Env->HhiSize);
    if (Env->TxOpen)
    {
        if (Env->Tx != NULL)
            Env->TxTree.Io->Unmap(Env->Tx, Env->TxSize);
        FdtDriverClose(&Env->TxTree);
    }
    if (Env->ResetOpen)
    {
        if (Env->Reset != NULL)
            Env->ResetTree.Io->Unmap(Env->Reset, Env->ResetSize);
        FdtDriverClose(&Env->ResetTree);
    }
    if (Env->ClockOpen)
    {
        if (Env->Pll != NULL)
            Env->ClockTree.Io->Unmap(Env->Pll, Env->PllSize);
        if (Env->Clock != NULL)
            Env->ClockTree.Io->Unmap(Env->Clock, Env->ClockSize);
        FdtDriverClose(&Env->ClockTree);
    }
}

static NTSTATUS
HdmiMapBlock(
    _Out_ PFDT_DRIVER_TREE Tree,
    _Out_ PBOOLEAN Open,
    _Out_ PUCHAR *Base,
    _Out_ PULONG Size,
    _In_z_ PCSTR Compatible,
    _In_ ULONG64 Address,
    _In_ ULONG MinSize)
{
    ULONG64 Found = 0;
    NTSTATUS Status;

    *Open = FALSE;
    *Base = NULL;
    *Size = 0;
    Status = FdtDriverOpenByAddress(Compatible, Address, Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    *Open = TRUE;
    *Base = FdtDriverMapReg(Tree, Tree->Node, 0, &Found, Size);
    if (*Base == NULL || *Size < MinSize || Found != Address)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS
HdmiMapTransmitter(_Inout_ PHDMI_ENV Env)
{
    if (Env->Soc == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return HdmiMapBlock(&Env->TxTree, &Env->TxOpen, &Env->Tx, &Env->TxSize,
                        Env->Soc->Transmitter, Env->Soc->TransmitterPhys, HDMI_TX_MIN_SIZE);
}

static NTSTATUS
HdmiMapClocks(_Inout_ PHDMI_ENV Env)
{
    ULONG64 Found = 0;
    NTSTATUS Status;

    Status = HdmiMapBlock(&Env->ClockTree, &Env->ClockOpen, &Env->Clock, &Env->ClockSize,
                          "amlogic,sc2-clkc", SC2_CLOCK_PHYS, SC2_CLOCK_MIN_SIZE);
    if (!NT_SUCCESS(Status))
        return Status;
    Env->Pll = FdtDriverMapReg(&Env->ClockTree, Env->ClockTree.Node, 1, &Found, &Env->PllSize);
    if (Env->Pll == NULL || Env->PllSize < SC2_PLL_MIN_SIZE || Found != SC2_PLL_PHYS)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

/* A read of the transmitter without its clock hangs the CPU, so this comes before any other call. */
NTSTATUS
Msm1HdmiPrepare(_In_ PFDT_DRIVER_TREE VpuTree)
{
    HDMI_ENV Env;
    NTSTATUS Status;

    RtlZeroMemory(&Env, sizeof(Env));
    Env.VpuTree = VpuTree;
    Env.Soc = Msm1FindSoc(VpuTree);
    Status = HdmiMapTransmitter(&Env);
    if (NT_SUCCESS(Status) && Env.Soc->ClockGated)
        Status = MesonSc2EnableClock(&Env.TxTree, Env.TxTree.Node, 0);
    HdmiReleaseEnv(&Env);
    return Status;
}

static VOID
HdmiResetPulse(_In_ PHDMI_ENV Env, _In_ ULONG Id)
{
    ULONG Offset = RESET_LEVEL_OFFSET + (Id / RESET_BANK_BITS) * sizeof(ULONG);
    ULONG Mask = 1UL << (Id % RESET_BANK_BITS);
    PULONG Register = (PULONG)(Env->Reset + Offset);

    /* Assert and release the level bit, leaving the other lines of the bank alone (as U-Boot and the USB driver do). */
    ASSERT(Offset + sizeof(ULONG) <= Env->ResetSize);
    WRITE_REGISTER_ULONG(Register, READ_REGISTER_ULONG(Register) & ~Mask);
    KeMemoryBarrier();
    KeStallExecutionProcessor(10);
    WRITE_REGISTER_ULONG(Register, READ_REGISTER_ULONG(Register) | Mask);
    KeMemoryBarrier();
    KeStallExecutionProcessor(10);
}

static BOOLEAN
HdmiAlreadyActive(_In_ PHDMI_ENV Env)
{
    ULONG Out = VpuRead(Env, VPP_OUT_H_V_SIZE);

    return (VpuRead(Env, VPU_HDMI_SETTING) & VPU_HDMI_ENCP_TO_HDMI) != 0 &&
           (Out >> 16) >= 1280 && (Out & 0xffff) >= 720;
}

static VOID
HdmiPowerClocks(_In_ PHDMI_ENV Env)
{
    HhiUpdate(Env, HHI_GCLK_MPEG2, GCLK_MPEG2_HTX_PCLK | GCLK_MPEG2_VPU_INTR,
              GCLK_MPEG2_HTX_PCLK | GCLK_MPEG2_VPU_INTR);
    HhiUpdate(Env, HHI_HDMI_CLK_CNTL, 0xffff, HDMI_CLK_CNTL_ENABLE);
    HhiUpdate(Env, HHI_MEM_PD_REG0, 0xffUL << 8, 0);
}

static BOOLEAN
HdmiPllLock(_In_ PHDMI_ENV Env)
{
    ULONG Try, Waited;

    for (Try = 0; Try < HDMI_PLL_LOCK_TRIES; ++Try)
    {
        HhiUpdate(Env, HHI_HDMI_PLL_CNTL, HDMI_PLL_RESET, HDMI_PLL_RESET);
        HhiUpdate(Env, HHI_HDMI_PLL_CNTL, HDMI_PLL_RESET, 0);
        for (Waited = 0; Waited < HDMI_PLL_LOCK_US; Waited += 10)
        {
            if ((HhiRead(Env, HHI_HDMI_PLL_CNTL) & HDMI_PLL_LOCK) == HDMI_PLL_LOCK)
                return TRUE;
            KeStallExecutionProcessor(10);
        }
    }
    return FALSE;
}

static NTSTATUS
HdmiPllStart(_In_ PHDMI_ENV Env, _In_ const HDMI_TIMING *T)
{
    HhiWrite(Env, HHI_HDMI_PLL_CNTL, Env->Soc->PllBase | HDMI_PLL_M);
    HhiUpdate(Env, HHI_HDMI_PLL_CNTL, HDMI_PLL_ENABLE_RESET, HDMI_PLL_ENABLE_RESET);
    HhiWrite(Env, HHI_HDMI_PLL_CNTL2, HDMI_PLL_FRAC);
    HhiWrite(Env, HHI_HDMI_PLL_CNTL3, 0);
    HhiWrite(Env, HHI_HDMI_PLL_CNTL4, 0x0a691c00);
    HhiWrite(Env, HHI_HDMI_PLL_CNTL5, 0x33771290);
    HhiWrite(Env, HHI_HDMI_PLL_CNTL6, Env->Soc->PllLoop);
    HhiWrite(Env, HHI_HDMI_PLL_CNTL7, 0x50540000);

    if (!HdmiPllLock(Env))
        return STATUS_IO_TIMEOUT;

    HhiUpdate(Env, HHI_HDMI_PLL_CNTL, HDMI_PLL_OD_MASK << HDMI_PLL_OD1_SHIFT,
              T->PllOd1 << HDMI_PLL_OD1_SHIFT);
    HhiUpdate(Env, HHI_HDMI_PLL_CNTL, HDMI_PLL_OD_MASK << HDMI_PLL_OD2_SHIFT,
              T->PllOd2 << HDMI_PLL_OD2_SHIFT);
    HhiUpdate(Env, HHI_HDMI_PLL_CNTL, HDMI_PLL_OD_MASK << HDMI_PLL_OD3_SHIFT,
              T->PllOd3 << HDMI_PLL_OD3_SHIFT);
    return STATUS_SUCCESS;
}

static VOID
HdmiVideoClocks(_In_ PHDMI_ENV Env)
{
    HhiUpdate(Env, HHI_HDMI_CLK_CNTL, HDMI_CLK_SYS_SEL, 0);
    HhiUpdate(Env, HHI_HDMI_CLK_CNTL, HDMI_CLK_SYS_DIV, 0);
    HhiUpdate(Env, HHI_HDMI_CLK_CNTL, HDMI_CLK_SYS_EN, HDMI_CLK_SYS_EN);
}

static VOID
HdmiVidPllDivider(_In_ PHDMI_ENV Env)
{
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_EN, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_PRESET, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_BYPASS, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_SEL_MASK, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_PRESET, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_SHIFT_MASK, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_SEL_MASK, VID_PLL_DIV5_SEL << 16);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_PRESET, VID_PLL_PRESET);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_SHIFT_MASK, VID_PLL_DIV5_SHIFT_VAL);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_PRESET, 0);
    HhiUpdate(Env, HHI_VID_PLL_CLK_DIV, VID_PLL_EN, VID_PLL_EN);
}

static VOID
HdmiVclkRoute(_In_ PHDMI_ENV Env)
{
    HhiUpdate(Env, HHI_VID_CLK_CNTL, VID_CLK_SEL_MASK, 0);
    HhiUpdate(Env, HHI_VID_CLK_DIV, VID_CLK_DIV_MASK, 0);
    HhiUpdate(Env, HHI_VID_CLK_CNTL, VID_CLK_DIV1_EN, VID_CLK_DIV1_EN);
    HhiUpdate(Env, HHI_HDMI_CLK_CNTL, HDMI_CLK_PIXEL_SEL, 0);
    HhiUpdate(Env, HHI_VID_CLK_CNTL2, VID_CLK2_HDMI_TX_EN, VID_CLK2_HDMI_TX_EN);
    HhiUpdate(Env, HHI_VID_CLK_CNTL, VID_CLK_DIV1_EN, VID_CLK_DIV1_EN);
    HhiUpdate(Env, HHI_VID_CLK_DIV, VID_CLK_ENCP_SEL_MASK, 0);
    HhiUpdate(Env, HHI_VID_CLK_CNTL2, VID_CLK2_ENCP_EN, VID_CLK2_ENCP_EN);
    HhiUpdate(Env, HHI_VID_CLK_CNTL, VID_CLK_EN, VID_CLK_EN);
    if (Env->Soc->LiveSwitch)
    {
        HhiUpdate(Env, HHI_VID_CLK_CNTL2, VID_CLK2_HDMI_FE_EN, VID_CLK2_HDMI_FE_EN);
        HhiUpdate(Env, HHI_HDMI_CLK_CNTL, HDMI_CLK_FE_SEL, 0);
    }
}

/*
 * The ENCP image for a timing that has no table of its own: the generator the reference loader runs for every mode on
 * this SoC family (U-Boot meson_venc_hdmi_get_dmt_vmode).  Sync outputs are left to the DVI-side registers that
 * HdmiEncpProgram derives from the same timing afterwards.
 */
static VOID
HdmiEncpGenerate(_In_ const HDMI_TIMING *T, _Out_ HDMI_ENCP *E)
{
    RtlZeroMemory(E, sizeof(*E));
    E->DviSettings = 0x21;
    E->VideoMode = 0x4040;
    E->VideoModeAdv = 0x18;
    E->MaxPx = T->HTotal - 1;
    E->HavBegin = T->HTotal - T->HSyncStart;          /* back porch + sync */
    E->HavEnd = E->HavBegin + T->Width - 1;
    E->VavBline = T->VTotal - T->VSyncStart;          /* back porch + sync */
    E->VavEline = E->VavBline + T->Height - 1;
    E->HsoBegin = 0;
    E->HsoEnd = T->HSyncEnd - T->HSyncStart;
    E->VsoBegin = 30;
    E->VsoEnd = 50;
    E->VsoBline = 0;
    E->VsoEline = T->VSyncEnd - T->VSyncStart;
    E->MaxLn = T->VTotal - 1;
}

static const HDMI_TIMING *
HdmiFindTiming(_In_ ULONG Width, _In_ ULONG Height)
{
    ULONG i;

    for (i = 0; i < HDMI_TIMING_COUNT; ++i)
        if (HdmiTimings[i].Width == Width && HdmiTimings[i].Height == Height)
            return &HdmiTimings[i];
    return NULL;
}

static VOID
HdmiEncpProgram(_In_ PHDMI_ENV Env, _In_ const HDMI_TIMING *T)
{
    HDMI_ENCP Generated;
    const HDMI_ENCP *E = &T->Encp;
    ULONG HTotal = T->HTotal, Width = T->Width, Height = T->Height, VTotal = T->VTotal;
    ULONG DeHBegin, DeHEnd, DeVBegin, DeVEnd, HsBegin, HsEnd;
    ULONG VsBline, VsEline, VsAdjust, Reg;
    ULONG FrontPorch = T->HSyncStart - T->Width;
    ULONG HsyncPixels = T->HSyncEnd - T->HSyncStart;
    ULONG SofLines = T->VTotal - T->VSyncEnd;
    ULONG VsyncLines = T->VSyncEnd - T->VSyncStart;

    if (E->MaxPx == 0)
    {
        HdmiEncpGenerate(T, &Generated);
        E = &Generated;
    }

    VpuUpdate(Env, VENC_VDAC_SETTING, 0xff, 0xff);
    VpuWrite(Env, ENCI_VIDEO_EN, 0);
    VpuWrite(Env, ENCP_VIDEO_EN, 0);

    VpuWrite(Env, VENC_DVI_SETTING, E->DviSettings);
    VpuWrite(Env, ENCP_VIDEO_MODE, E->VideoMode);
    VpuWrite(Env, ENCP_VIDEO_MODE_ADV, E->VideoModeAdv);
    if (E->ProgMode != 0)
        VpuWrite(Env, VENC_VIDEO_PROG_MODE, E->ProgMode);
    if (E->FiltCtrl != 0)
        VpuWrite(Env, ENCP_VIDEO_FILT_CTRL, E->FiltCtrl);
    VpuWrite(Env, ENCP_VIDEO_YFP1_HTIME, E->Yfp1);
    VpuWrite(Env, ENCP_VIDEO_YFP2_HTIME, E->Yfp2);
    VpuWrite(Env, ENCP_VIDEO_MAX_PXCNT, E->MaxPx);
    VpuWrite(Env, ENCP_VIDEO_HSPULS_BEGIN, E->HspBegin);
    VpuWrite(Env, ENCP_VIDEO_HSPULS_END, E->HspEnd);
    VpuWrite(Env, ENCP_VIDEO_HSPULS_SWITCH, E->HspSwitch);
    VpuWrite(Env, ENCP_VIDEO_VSPULS_BEGIN, E->VspBegin);
    VpuWrite(Env, ENCP_VIDEO_VSPULS_END, E->VspEnd);
    VpuWrite(Env, ENCP_VIDEO_VSPULS_BLINE, E->VspBline);
    VpuWrite(Env, ENCP_VIDEO_VSPULS_ELINE, E->VspEline);
    VpuWrite(Env, ENCP_VIDEO_HAVON_BEGIN, E->HavBegin);
    VpuWrite(Env, ENCP_VIDEO_HAVON_END, E->HavEnd);
    VpuWrite(Env, ENCP_VIDEO_VAVON_BLINE, E->VavBline);
    VpuWrite(Env, ENCP_VIDEO_VAVON_ELINE, E->VavEline);
    VpuWrite(Env, ENCP_VIDEO_HSO_BEGIN, E->HsoBegin);
    VpuWrite(Env, ENCP_VIDEO_HSO_END, E->HsoEnd);
    VpuWrite(Env, ENCP_VIDEO_VSO_BEGIN, E->VsoBegin);
    VpuWrite(Env, ENCP_VIDEO_VSO_END, E->VsoEnd);
    VpuWrite(Env, ENCP_VIDEO_VSO_BLINE, E->VsoBline);
    VpuWrite(Env, ENCP_VIDEO_VSO_ELINE, E->VsoEline);
    VpuWrite(Env, ENCP_VIDEO_MAX_LNCNT, E->MaxLn);

    VpuWrite(Env, ENCP_VIDEO_EN, 1);
    VpuUpdate(Env, ENCP_VIDEO_MODE, ENCP_VIDEO_MODE_DE_V_HIGH, ENCP_VIDEO_MODE_DE_V_HIGH);

    DeHBegin = (VpuRead(Env, ENCP_VIDEO_HAVON_BEGIN) + MODE_VENC_LATENCY) % HTotal;
    DeHEnd = (DeHBegin + Width) % HTotal;
    VpuWrite(Env, ENCP_DE_H_BEGIN, DeHBegin);
    VpuWrite(Env, ENCP_DE_H_END, DeHEnd);

    DeVBegin = VpuRead(Env, ENCP_VIDEO_VAVON_BLINE);
    DeVEnd = DeVBegin + Height;
    VpuWrite(Env, ENCP_DE_V_BEGIN_EVEN, DeVBegin);
    VpuWrite(Env, ENCP_DE_V_END_EVEN, DeVEnd);

    if (DeHEnd + FrontPorch >= HTotal)
    {
        HsBegin = DeHEnd + FrontPorch - HTotal;
        VsAdjust = 1;
    }
    else
    {
        HsBegin = DeHEnd + FrontPorch;
        VsAdjust = 0;
    }
    HsEnd = (HsBegin + HsyncPixels) % HTotal;
    VpuWrite(Env, ENCP_DVI_HSO_BEGIN, HsBegin);
    VpuWrite(Env, ENCP_DVI_HSO_END, HsEnd);

    if (DeVBegin >= SofLines + VsyncLines + (1 - VsAdjust))
        VsBline = DeVBegin - SofLines - VsyncLines - (1 - VsAdjust);
    else
        VsBline = VTotal + DeVBegin - SofLines - VsyncLines - (1 - VsAdjust);
    VsEline = (VsBline + VsyncLines) % VTotal;
    VpuWrite(Env, ENCP_DVI_VSO_BLINE_EVN, VsBline);
    VpuWrite(Env, ENCP_DVI_VSO_ELINE_EVN, VsEline);
    VpuWrite(Env, ENCP_DVI_VSO_BEGIN_EVN, HsBegin);
    VpuWrite(Env, ENCP_DVI_VSO_END_EVN, HsBegin);

    VpuWrite(Env, VPU_VIU_VENC_MUX_CTRL, VPU_VIU_VENC_MUX_ENCP);

    Reg = VPU_HDMI_ENCP_TO_HDMI | VPU_HDMI_INV_HSYNC | VPU_HDMI_INV_VSYNC | VPU_HDMI_OUT_CBYCR;
    VpuWrite(Env, VPU_HDMI_SETTING, Reg);
    VpuWrite(Env, VPU_HDMI_FMT_CTRL, 0);
    VpuWrite(Env, ENCP_VIDEO_EN, 1);
}

static VOID
HdmiVppSize(_In_ PHDMI_ENV Env, _In_ const HDMI_TIMING *T)
{
    VpuWrite(Env, VPP_POSTBLEND_H_SIZE, T->Width | (T->Height << 16));
    VpuWrite(Env, VPP_OSD1_BLD_H_SCOPE, T->Width - 1);
    VpuWrite(Env, VPP_OSD1_BLD_V_SCOPE, T->Height - 1);
    VpuWrite(Env, VPP_OUT_H_V_SIZE, (T->Width << 16) | T->Height);
}

/* The vendor loader of the Vontar X4 keeps the overscan area of Android here, so the encoder tells the real size. */
static VOID
HdmiFixLoaderSize(_In_ PHDMI_ENV Env)
{
    ULONG Width = VpuRead(Env, ENCP_VIDEO_HAVON_END) - VpuRead(Env, ENCP_VIDEO_HAVON_BEGIN) + 1;
    ULONG Height = VpuRead(Env, ENCP_VIDEO_VAVON_ELINE) - VpuRead(Env, ENCP_VIDEO_VAVON_BLINE) + 1;
    const HDMI_TIMING *T = HdmiFindTiming(Width, Height);

    DbgPrintEx(101, 0, "MESONSM1VPU: the encoder drives %lux%lu\n", Width, Height);
    if (T != NULL && VpuRead(Env, VPP_OUT_H_V_SIZE) != ((Width << 16) | Height))
        HdmiVppSize(Env, T);
}

static VOID
HdmiVppProgram(_In_ PHDMI_ENV Env, _In_ const HDMI_TIMING *T)
{
    ULONG Index;

    HdmiVppSize(Env, T);

    VpuWrite(Env, VPP_WRAP_OSD1_MATRIX_PRE_OFFSET0_1, 0);
    VpuWrite(Env, VPP_WRAP_OSD1_MATRIX_PRE_OFFSET2, 0);
    for (Index = 0; Index < 4; ++Index)
    {
        ULONG First = (ULONG)HdmiOsd1MatrixRgbToYuv709[Index * 2] & 0x1fff;
        ULONG Second = (ULONG)HdmiOsd1MatrixRgbToYuv709[Index * 2 + 1] & 0x1fff;

        VpuWrite(Env, VPP_WRAP_OSD1_MATRIX_COEF00_01 + Index, (First << 16) | Second);
    }
    VpuWrite(Env, VPP_WRAP_OSD1_MATRIX_COEF22, (ULONG)HdmiOsd1MatrixRgbToYuv709[8] & 0x1fff);
    VpuWrite(Env, VPP_WRAP_OSD1_MATRIX_OFFSET0_1, (64UL << 16) | 512);
    VpuWrite(Env, VPP_WRAP_OSD1_MATRIX_OFFSET2, 512);
    VpuUpdate(Env, VPP_WRAP_OSD1_MATRIX_EN_CTRL, 1, 1);
    VpuUpdate(Env, OSD1_HDR2_CTRL, OSD1_HDR2_CTRL_CLEAR, 0);
}

static VOID
HdmiTxWrapperInit(_In_ PHDMI_ENV Env)
{
    HdmiResetPulse(Env, RESET_APB_ID);
    HdmiResetPulse(Env, RESET_TX_ID);
    HdmiResetPulse(Env, RESET_PHY_ID);

    TopWrite(Env, TOP_SW_RESET, 0);
    HdmiDelayMs(20);
    TopWrite(Env, TOP_CLK_CNTL, 0xff);
    TopWrite(Env, TOP_BIST_CNTL, 1UL << 12);
    HhiWrite(Env, HHI_HDMI_PHY_CNTL1, PHY_CNTL1_INIT);
    HhiWrite(Env, HHI_HDMI_PHY_CNTL0, PHY_CNTL0_INIT);
    TopWrite(Env, TOP_INTR_MASKN, 0);
}

typedef struct _HDMI_EDID_INFO
{
    BOOLEAN Valid;
    BOOLEAN HdmiSink;
    BOOLEAN Supports1080p60;
    BOOLEAN Supports720p60;
    ULONG Blocks;
    ULONG PreferredWidth;
    ULONG PreferredHeight;
    ULONG PreferredHz;
} HDMI_EDID_INFO, *PHDMI_EDID_INFO;

/* Sequence from the Synopsys dw-hdmi I2C master as used by the Linux DRM core. */
static VOID
HdmiI2cInit(_In_ PHDMI_ENV Env)
{
    DwWrite(Env, DW_I2CM_SOFTRSTZ, 0);
    DwWrite(Env, DW_I2CM_DIV, 0);
    DwWrite(Env, DW_I2CM_INT, I2CM_INT_DONE_POL);
    DwWrite(Env, DW_I2CM_CTLINT, I2CM_CTLINT_NAC_POL | I2CM_CTLINT_ARB_POL);
    DwWrite(Env, DW_IH_I2CM_STAT0, I2CM_STAT_ERROR | I2CM_STAT_DONE);
    DwWrite(Env, DW_IH_MUTE_I2CM_STAT0, I2CM_STAT_ERROR | I2CM_STAT_DONE);
}

static BOOLEAN
HdmiI2cReadByte(_In_ PHDMI_ENV Env, _In_ ULONG Segment, _In_ ULONG Offset, _Out_ PUCHAR Value)
{
    ULONG Try;

    DwWrite(Env, DW_IH_I2CM_STAT0, I2CM_STAT_ERROR | I2CM_STAT_DONE);
    DwWrite(Env, DW_I2CM_ADDRESS, Offset);
    if (Segment != 0)
    {
        DwWrite(Env, DW_I2CM_SEGADDR, EDID_SEGMENT_ADDRESS);
        DwWrite(Env, DW_I2CM_SEGPTR, Segment);
        DwWrite(Env, DW_I2CM_OPERATION, I2CM_OP_READ_EXT);
    }
    else
    {
        DwWrite(Env, DW_I2CM_OPERATION, I2CM_OP_READ);
    }

    for (Try = 0; Try < EDID_I2C_POLL_TRIES; ++Try)
    {
        UCHAR Stat = DwRead(Env, DW_IH_I2CM_STAT0);

        if (Stat & I2CM_STAT_ERROR)
        {
            DwWrite(Env, DW_IH_I2CM_STAT0, I2CM_STAT_ERROR);
            return FALSE;
        }
        if (Stat & I2CM_STAT_DONE)
        {
            DwWrite(Env, DW_IH_I2CM_STAT0, I2CM_STAT_DONE);
            *Value = DwRead(Env, DW_I2CM_DATAI);
            return TRUE;
        }
        KeStallExecutionProcessor(EDID_I2C_POLL_US);
    }
    return FALSE;
}

static BOOLEAN
HdmiEdidBlockValid(_In_reads_bytes_(EDID_BLOCK_SIZE) const UCHAR *Block)
{
    ULONG Index;
    UCHAR Sum = 0;

    for (Index = 0; Index < EDID_BLOCK_SIZE; ++Index)
        Sum = (UCHAR)(Sum + Block[Index]);
    return Sum == 0;
}

static VOID
HdmiEdidNoteTiming(_In_reads_bytes_(18) const UCHAR *Dtd, _Inout_ PHDMI_EDID_INFO Info, _In_ BOOLEAN First)
{
    ULONG Clock10k = Dtd[0] | ((ULONG)Dtd[1] << 8);
    ULONG HActive = Dtd[2] | ((ULONG)(Dtd[4] & 0xf0) << 4);
    ULONG HBlank = Dtd[3] | ((ULONG)(Dtd[4] & 0x0f) << 8);
    ULONG VActive = Dtd[5] | ((ULONG)(Dtd[7] & 0xf0) << 4);
    ULONG VBlank = Dtd[6] | ((ULONG)(Dtd[7] & 0x0f) << 8);
    ULONG Total = (HActive + HBlank) * (VActive + VBlank);
    ULONG Hz;

    if (Clock10k == 0 || Total == 0)
        return;
    Hz = (ULONG)(((ULONGLONG)Clock10k * 10000 + Total / 2) / Total);
    if (First && Info->PreferredWidth == 0)
    {
        Info->PreferredWidth = HActive;
        Info->PreferredHeight = VActive;
        Info->PreferredHz = Hz;
    }
    if (HActive == 1920 && VActive == 1080 && Hz >= 59 && Hz <= 61)
        Info->Supports1080p60 = TRUE;
    if (HActive == 1280 && VActive == 720 && Hz >= 59 && Hz <= 61)
        Info->Supports720p60 = TRUE;
}

static VOID
HdmiEdidParse(_In_reads_bytes_(Blocks * EDID_BLOCK_SIZE) const UCHAR *Edid, _In_ ULONG Blocks, _Out_ PHDMI_EDID_INFO Info)
{
    static const UCHAR Header[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };
    ULONG Block, Index;

    RtlZeroMemory(Info, sizeof(*Info));
    if (Blocks == 0 || RtlCompareMemory(Edid, Header, sizeof(Header)) != sizeof(Header) ||
        !HdmiEdidBlockValid(Edid))
        return;

    Info->Valid = TRUE;
    Info->Blocks = Blocks;
    for (Index = 0; Index < 4; ++Index)
        HdmiEdidNoteTiming(Edid + 54 + Index * 18, Info, Index == 0);

    for (Block = 1; Block < Blocks; ++Block)
    {
        const UCHAR *Ext = Edid + Block * EDID_BLOCK_SIZE;
        ULONG DtdOffset, Pos;

        if (Ext[0] != 0x02 || !HdmiEdidBlockValid(Ext))
            continue;
        DtdOffset = Ext[2];
        if (DtdOffset < 4 || DtdOffset > EDID_BLOCK_SIZE - 1)
            continue;

        for (Pos = 4; Pos < DtdOffset;)
        {
            ULONG Tag = Ext[Pos] >> 5;
            ULONG Len = Ext[Pos] & 0x1f;

            if (Pos + 1 + Len > DtdOffset)
                break;
            if (Tag == 2)
            {
                for (Index = 0; Index < Len; ++Index)
                {
                    ULONG Vic = Ext[Pos + 1 + Index];

                    if (Vic <= 64 || Vic >= 129)
                        Vic &= 0x7f;
                    if (Vic == CEA_VIC_1080P60)
                        Info->Supports1080p60 = TRUE;
                    if (Vic == 4)
                        Info->Supports720p60 = TRUE;
                }
            }
            else if (Tag == 3 && Len >= 3 && Ext[Pos + 1] == 0x03 && Ext[Pos + 2] == 0x0c &&
                     Ext[Pos + 3] == 0x00)
            {
                Info->HdmiSink = TRUE;
            }
            Pos += 1 + Len;
        }
        for (Pos = DtdOffset; Pos + 18 <= EDID_BLOCK_SIZE - 1; Pos += 18)
            HdmiEdidNoteTiming(Ext + Pos, Info, FALSE);
    }
}

/*
 * Reads the sink EDID through the DW HDMI DDC master. Read-only: it changes no
 * video state, and any failure just means "unknown sink".
 */
static VOID
HdmiProbeEdid(
    _In_ PHDMI_ENV Env,
    _Out_writes_bytes_(EDID_MAX_BLOCKS * EDID_BLOCK_SIZE) PUCHAR Out,
    _Out_ PULONG OutLength)
{
    UCHAR Edid[EDID_MAX_BLOCKS * EDID_BLOCK_SIZE];
    HDMI_EDID_INFO Info;
    ULONG Blocks = 1, Block, Index, Good;

    *OutLength = 0;
    RtlZeroMemory(Edid, sizeof(Edid));
    HdmiI2cInit(Env);
    DwWrite(Env, DW_I2CM_SLAVE, EDID_DDC_ADDRESS);

    for (Block = 0; Block < Blocks; ++Block)
    {
        for (Index = 0; Index < EDID_BLOCK_SIZE; ++Index)
        {
            ULONG Offset = (Block & 1) * EDID_BLOCK_SIZE + Index;

            if (!HdmiI2cReadByte(Env, Block / 2, Offset, &Edid[Block * EDID_BLOCK_SIZE + Index]))
            {
                DbgPrintEx(101, 0, "MESONSM1VPU: EDID read failed at block %lu byte %lu\n", Block, Index);
                return;
            }
        }
        if (Block == 0)
            Blocks = min(1UL + Edid[126], (ULONG)EDID_MAX_BLOCKS);
    }

    HdmiEdidParse(Edid, Blocks, &Info);
    if (!Info.Valid)
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: EDID invalid\n");
        return;
    }

    /* Publish the blocks that check out, in order: the base block, then the extensions up to the first bad one. */
    for (Good = 0; Good < Blocks && HdmiEdidBlockValid(Edid + Good * EDID_BLOCK_SIZE); ++Good)
        NOTHING;
    if (Good < Blocks)
        DbgPrintEx(101, 0, "MESONSM1VPU: EDID block %lu has a bad checksum; publishing %lu block(s)\n", Good, Good);
    RtlCopyMemory(Out, Edid, Good * EDID_BLOCK_SIZE);
    *OutLength = Good * EDID_BLOCK_SIZE;
    DbgPrintEx(101, 0, "MESONSM1VPU: EDID %lu block(s), preferred %lux%lu@%luHz, %s sink, 1080p60 %s\n",
               Info.Blocks, Info.PreferredWidth, Info.PreferredHeight, Info.PreferredHz,
               Info.HdmiSink ? "HDMI" : "DVI/unknown",
               Info.Supports1080p60 ? "supported" : "NOT advertised");
}

static VOID
HdmiPhyReset(_In_ PHDMI_ENV Env)
{
    ULONG PhyClock = Env->Soc->PhyControl + sizeof(ULONG);

    HhiUpdate(Env, PhyClock, 0xf, 0xf);
    HdmiDelayMs(2);
    HhiUpdate(Env, PhyClock, 0xf, 0xe);
    HdmiDelayMs(2);
}

static VOID
HdmiPhySwitch(_In_ PHDMI_ENV Env, _Inout_ PULONG PhyControl, _In_ BOOLEAN On)
{
    ULONG Pass;

    if (!On)
    {
        ULONG Live = HhiRead(Env, Env->Soc->PhyControl);

        if (Live != Env->Soc->PhyIdle)
            *PhyControl = Live;
        HhiWrite(Env, Env->Soc->PhyControl, Env->Soc->PhyIdle);
        return;
    }
    if (*PhyControl == 0)
        return;
    HhiWrite(Env, Env->Soc->PhyControl, *PhyControl);
    *PhyControl = 0;
    HdmiDelayMs(2);
    for (Pass = 0; Pass < 3; ++Pass)
        HdmiPhyReset(Env);
}

static VOID
HdmiPhyStart(_In_ PHDMI_ENV Env)
{
    ULONG WrClk = VpuRead(Env, VPU_HDMI_SETTING);
    ULONG Pass;

    TopWrite(Env, TOP_TMDS_CLK_PTTN_01, 0x001f001f);
    TopWrite(Env, TOP_TMDS_CLK_PTTN_23, 0x001f001f);
    TopWrite(Env, TOP_TMDS_CLK_PTTN_CNTL, 0x1);
    HdmiDelayMs(20);
    TopWrite(Env, TOP_TMDS_CLK_PTTN_CNTL, 0x2);

    HhiWrite(Env, HHI_HDMI_PHY_CNTL0, Env->Soc->PhyRunning);
    HhiWrite(Env, HHI_HDMI_PHY_CNTL3, PHY_CNTL3_1485);
    HhiWrite(Env, HHI_HDMI_PHY_CNTL5, PHY_CNTL5_1485);
    HhiUpdate(Env, HHI_HDMI_PHY_CNTL1, 0xf, 0);
    HdmiDelayMs(100);
    for (Pass = 0; Pass < 3; ++Pass)
        HdmiPhyReset(Env);

    VpuWrite(Env, ENCP_VIDEO_EN, 0);
    VpuUpdate(Env, VPU_HDMI_SETTING, 0x3, 0);
    VpuUpdate(Env, VPU_HDMI_SETTING, VPU_HDMI_WR_CLK_MASK, 0);
    VpuWrite(Env, ENCP_VIDEO_EN, 1);
    VpuUpdate(Env, VPU_HDMI_SETTING, VPU_HDMI_WR_CLK_MASK, WrClk & VPU_HDMI_WR_CLK_MASK);
    VpuUpdate(Env, VPU_HDMI_SETTING, 0x3, 2);
}

/* Signal, encoder and link stop in the order of the vendor driver, before the PLL loses its rate. */
static VOID
HdmiOutputStop(_In_ PHDMI_ENV Env, _Out_ PHDMI_SAVED_OUTPUT Saved)
{
    ULONG Index;

    for (Index = 0; Index < HHI_HDMI_PLL_COUNT; ++Index)
        Saved->Pll[Index] = HhiRead(Env, HHI_HDMI_PLL_CNTL + Index * sizeof(ULONG));
    Saved->Phy = HhiRead(Env, HHI_HDMI_PHY_CNTL0);
    Saved->Route = VpuRead(Env, VPU_HDMI_SETTING);

    HhiWrite(Env, HHI_HDMI_PHY_CNTL0, Env->Soc->PhyIdle);
    VpuWrite(Env, ENCP_VIDEO_EN, 0);
    HdmiDelayMs(1);
    VpuUpdate(Env, VPU_HDMI_SETTING, 0x3, 0);
}

static VOID
HdmiOutputResume(_In_ PHDMI_ENV Env, _In_ const HDMI_SAVED_OUTPUT *Saved)
{
    ULONG Index;

    HhiWrite(Env, HHI_HDMI_PLL_CNTL, (Saved->Pll[0] & ~HDMI_PLL_LOCK) | HDMI_PLL_RESET);
    for (Index = 1; Index < HHI_HDMI_PLL_COUNT; ++Index)
        HhiWrite(Env, HHI_HDMI_PLL_CNTL + Index * sizeof(ULONG), Saved->Pll[Index]);
    if (!HdmiPllLock(Env))
        DbgPrintEx(101, 0, "MESONSM1VPU: the old HDMI PLL setting does not lock either\n");

    VpuWrite(Env, VPU_HDMI_SETTING, Saved->Route);
    VpuWrite(Env, ENCP_VIDEO_EN, 1);
    HhiWrite(Env, HHI_HDMI_PHY_CNTL0, Saved->Phy);
    HdmiDelayMs(2);
    for (Index = 0; Index < 3; ++Index)
        HdmiPhyReset(Env);
}

static VOID
HdmiDwFrameComposer(_In_ PHDMI_ENV Env, _In_ const HDMI_TIMING *T)
{
    ULONG MODE_WIDTH = T->Width, MODE_HEIGHT = T->Height;
    ULONG HBlank = T->HTotal - T->Width;
    ULONG VBlank = T->VTotal - T->Height;
    ULONG HDeHs = T->HSyncStart - T->Width;
    ULONG HsyncLen = T->HSyncEnd - T->HSyncStart;
    ULONG VDeVs = T->VSyncStart - T->Height;
    ULONG VsyncLen = T->VSyncEnd - T->VSyncStart;

    DwWrite(Env, DW_IH_MUTE_FC_STAT2, 0x03);

    DwWrite(Env, DW_FC_INVIDCONF, 0x40 | 0x20 | 0x10 | 0x08);
    DwWrite(Env, DW_FC_INHACTV0, MODE_WIDTH);
    DwWrite(Env, DW_FC_INHACTV0 + 1, MODE_WIDTH >> 8);
    DwWrite(Env, DW_FC_INVACTV0, MODE_HEIGHT);
    DwWrite(Env, DW_FC_INVACTV0 + 1, MODE_HEIGHT >> 8);
    DwWrite(Env, DW_FC_INHBLANK0, HBlank);
    DwWrite(Env, DW_FC_INHBLANK0 + 1, HBlank >> 8);
    DwWrite(Env, DW_FC_INVBLANK, VBlank);
    DwWrite(Env, DW_FC_HSYNCINDELAY0, HDeHs);
    DwWrite(Env, DW_FC_HSYNCINDELAY0 + 1, HDeHs >> 8);
    DwWrite(Env, DW_FC_VSYNCINDELAY, VDeVs);
    DwWrite(Env, DW_FC_HSYNCINWIDTH0, HsyncLen);
    DwWrite(Env, DW_FC_HSYNCINWIDTH0 + 1, HsyncLen >> 8);
    DwWrite(Env, DW_FC_VSYNCINWIDTH, VsyncLen);
}

static VOID
HdmiDwVideoPath(_In_ PHDMI_ENV Env, _In_ const HDMI_TIMING *T)
{
    ULONG Row, Column;
    ULONG ClkDis = MC_CLKDIS_ALL;

    DwWrite(Env, DW_FC_CTRLDUR, 12);
    DwWrite(Env, DW_FC_EXCTRLDUR, 32);
    DwWrite(Env, DW_FC_EXCTRLSPAC, 1);
    DwWrite(Env, DW_FC_CH0PREAM, 0x0b);
    DwWrite(Env, DW_FC_CH1PREAM, 0x16);
    DwWrite(Env, DW_FC_CH2PREAM, 0x21);

    if (Env->Soc->LiveSwitch && !(DwRead(Env, DW_MC_CLKDIS) & MC_CLKDIS_AUDIO))
        ClkDis &= ~MC_CLKDIS_AUDIO;
    ClkDis &= ~MC_CLKDIS_PIXEL;
    DwWrite(Env, DW_MC_CLKDIS, ClkDis);
    ClkDis &= ~MC_CLKDIS_TMDS;
    DwWrite(Env, DW_MC_CLKDIS, ClkDis);
    ClkDis &= ~MC_CLKDIS_CSC;
    DwWrite(Env, DW_MC_CLKDIS, ClkDis);
    DwWrite(Env, DW_MC_FLOWCTRL, 1);

    DwWrite(Env, DW_FC_AVICONF0, 0x40);
    DwWrite(Env, DW_FC_AVICONF1, 0x28);
    DwWrite(Env, DW_FC_AVICONF2, 0x04);
    DwWrite(Env, DW_FC_AVIVID, T->Vic);
    DwWrite(Env, DW_FC_PRCONF, 0x10);
    DwWrite(Env, DW_FC_AVICONF3, 0);
    for (Row = 0; Row < 8; ++Row)
        DwWrite(Env, DW_FC_AVIETB0 + Row, 0);

    DwWrite(Env, DW_VP_PR_CD, 4UL << 4);
    DwUpdate(Env, DW_FC_DATAUTO3, DATAUTO3_GCP_AUTO, 0);
    DwUpdate(Env, DW_VP_STUFF, 0x1, 0x1);
    DwUpdate(Env, DW_VP_CONF, 0x10 | 0x4, 0x4);
    DwUpdate(Env, DW_VP_STUFF, 0x20, 0x20);
    DwWrite(Env, DW_VP_REMAP, 0);
    DwUpdate(Env, DW_VP_CONF, 0x40 | 0x20 | 0x8, 0x40);
    DwUpdate(Env, DW_VP_STUFF, 0x2 | 0x4, 0x2 | 0x4);
    DwUpdate(Env, DW_VP_CONF, 0x3, 0x3);

    DwWrite(Env, DW_CSC_CFG, 0);
    DwUpdate(Env, DW_CSC_SCALE, 0xf0, 0);
    for (Column = 0; Column < 4; ++Column)
    {
        USHORT A = HdmiCscYuvToRgb709[0].Value[Column];
        USHORT B = HdmiCscYuvToRgb709[1].Value[Column];
        USHORT C = HdmiCscYuvToRgb709[2].Value[Column];

        DwWrite(Env, DW_CSC_COEF_A1_MSB + 1 + Column * 2, A & 0xff);
        DwWrite(Env, DW_CSC_COEF_A1_MSB + Column * 2, A >> 8);
        DwWrite(Env, DW_CSC_COEF_A1_MSB + 8 + 1 + Column * 2, B & 0xff);
        DwWrite(Env, DW_CSC_COEF_A1_MSB + 8 + Column * 2, B >> 8);
        DwWrite(Env, DW_CSC_COEF_A1_MSB + 16 + 1 + Column * 2, C & 0xff);
        DwWrite(Env, DW_CSC_COEF_A1_MSB + 16 + Column * 2, C >> 8);
    }
    DwUpdate(Env, DW_CSC_SCALE, 0x3, 1);

    DwWrite(Env, DW_TX_INVID0, 0x09);
    DwWrite(Env, DW_TX_INSTUFFING, 0x7);
    for (Row = 0; Row < 6; ++Row)
        DwWrite(Env, DW_TX_GYDATA0 + Row, 0);

    DwUpdate(Env, DW_A_HDCPCFG0, 0x4, 0);
    DwUpdate(Env, DW_A_VIDPOLCFG, 0x10, 0x10);
    DwUpdate(Env, DW_A_HDCPCFG1, 0x2, 0x2);

    DwWrite(Env, DW_MC_SWRSTZ, (UCHAR)~MC_SWRSTZ_TMDS_REQ);
    DwWrite(Env, DW_FC_INVIDCONF, DwRead(Env, DW_FC_INVIDCONF));
}

/*
 * Bring the whole output up from scratch at one timing: clocks, PLL, encoder, frame composer, PHY.  The sequence does
 * not depend on what the loader left behind, which is why it can also re-time an output that is already running.
 * KeepLoaderMode returns early when the loader already drives HDMI (the cold start); a mode change passes FALSE.
 */
static NTSTATUS
HdmiStart(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _In_ PUCHAR Vpu,
    _In_ ULONG VpuSize,
    _In_ const HDMI_TIMING *T,
    _In_ BOOLEAN KeepLoaderMode,
    _Out_ PULONG Width,
    _Out_ PULONG Height)
{
    HDMI_ENV Env;
    HDMI_SAVED_OUTPUT Saved;
    ULONG64 Found = 0;
    ULONG Id0;
    NTSTATUS Status;

    *Width = 0;
    *Height = 0;
    if (VpuTree == NULL || Vpu == NULL || VpuSize < HDMI_REG(OSD1_HDR2_CTRL) + sizeof(ULONG) ||
        VpuSize < HDMI_REG(VPP_WRAP_OSD1_MATRIX_EN_CTRL) + sizeof(ULONG))
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&Env, sizeof(Env));
    Env.VpuTree = VpuTree;
    Env.Vpu = Vpu;
    Env.VpuSize = VpuSize;
    Env.Soc = Msm1FindSoc(VpuTree);
    if (Env.Soc == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    if (KeepLoaderMode && HdmiAlreadyActive(&Env))
    {
        ULONG Out;

        if (Env.Soc->LiveSwitch)
            HdmiFixLoaderSize(&Env);
        Out = VpuRead(&Env, VPP_OUT_H_V_SIZE);
        *Width = Out >> 16;
        *Height = Out & 0xffff;
        DbgPrintEx(101, 0, "MESONSM1VPU: loader already drives HDMI at %lux%lu\n", *Width, *Height);
        return STATUS_SUCCESS;
    }

    if (KeepLoaderMode && Env.Soc->LiveSwitch)
        return STATUS_NOT_SUPPORTED;

    Env.Hhi = FdtDriverMapReg(VpuTree, VpuTree->Node, 1, &Found, &Env.HhiSize);
    if (Env.Hhi == NULL || Env.HhiSize < Env.Soc->PhyRegionSize)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    Status = HdmiMapTransmitter(&Env);
    if (!NT_SUCCESS(Status))
        goto Done;
    if (Env.Soc->LiveSwitch)
        Status = HdmiMapClocks(&Env);
    else
        Status = HdmiMapBlock(&Env.ResetTree, &Env.ResetOpen, &Env.Reset, &Env.ResetSize,
                              "amlogic,meson-axg-reset", HDMI_RESET_PHYS, RESET_MIN_SIZE);
    if (!NT_SUCCESS(Status))
        goto Done;

    if (!Env.Soc->LiveSwitch)
    {
        HdmiPowerClocks(&Env);
        HdmiTxWrapperInit(&Env);
    }

    Id0 = DwRead(&Env, DW_DESIGN_ID);
    DbgPrintEx(101, 0, "MESONSM1VPU: HDMI TX design 0x%02lx revision 0x%02lx, HPD %s\n", Id0,
               (ULONG)DwRead(&Env, DW_REVISION_ID), TopRead(&Env, TOP_STAT0) ? "high" : "low");
    if (Id0 == 0 || Id0 == 0xff)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    if (Env.Soc->LiveSwitch)
    {
        HdmiOutputStop(&Env, &Saved);
        TopWrite(&Env, TOP_CLK_CNTL, TopRead(&Env, TOP_CLK_CNTL) | TOP_CLK_VIDEO);
    }
    HdmiVideoClocks(&Env);
    Status = HdmiPllStart(&Env, T);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: HDMI PLL did not lock\n");
        if (Env.Soc->LiveSwitch)
            HdmiOutputResume(&Env, &Saved);
        goto Done;
    }
    HdmiVidPllDivider(&Env);
    HdmiVclkRoute(&Env);
    HdmiEncpProgram(&Env, T);
    HdmiVppProgram(&Env, T);

    HdmiDwFrameComposer(&Env, T);
    HdmiPhyStart(&Env);
    HdmiDwVideoPath(&Env, T);

    *Width = T->Width;
    *Height = T->Height;
    DbgPrintEx(101, 0, "MESONSM1VPU: HDMI started at %lux%lu (VIC %lu)\n", T->Width, T->Height, T->Vic);
    Status = STATUS_SUCCESS;

Done:
    HdmiReleaseEnv(&Env);
    return Status;
}

NTSTATUS
Msm1HdmiColdStart(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _In_ PUCHAR Vpu,
    _In_ ULONG VpuSize,
    _Out_ PULONG Width,
    _Out_ PULONG Height)
{
    return HdmiStart(VpuTree, Vpu, VpuSize, HdmiFindTiming(1920, 1080), TRUE, Width, Height);
}

/*
 * Whether the sink advertises a size, by the EDID the driver published.  No usable EDID means an unknown sink, and
 * an unknown sink is offered every timing the driver has.
 */
BOOLEAN
Msm1HdmiEdidAllowsMode(
    _In_reads_bytes_(Length) const UCHAR *Edid,
    _In_ ULONG Length,
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    HDMI_EDID_INFO Info;

    HdmiEdidParse(Edid, Length / EDID_BLOCK_SIZE, &Info);
    if (!Info.Valid)
        return TRUE;
    if (Width == 1920 && Height == 1080)
        return Info.Supports1080p60;
    if (Width == 1280 && Height == 720)
        return Info.Supports720p60;
    return FALSE;
}

/* The encoder keeps running, so the desktop and its vertical blank carry on while the sink sees no signal. */
NTSTATUS
Msm1HdmiSetSignal(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _Inout_ PULONG PhyControl,
    _In_ BOOLEAN On)
{
    HDMI_ENV Env;
    ULONG64 Found = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    RtlZeroMemory(&Env, sizeof(Env));
    Env.VpuTree = VpuTree;
    Env.Hhi = FdtDriverMapReg(VpuTree, VpuTree->Node, 1, &Found, &Env.HhiSize);
    Env.Soc = Msm1FindSoc(VpuTree);
    if (Env.Hhi != NULL && Env.Soc != NULL && Env.HhiSize >= Env.Soc->PhyRegionSize)
        HdmiPhySwitch(&Env, PhyControl, On);
    else
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    HdmiReleaseEnv(&Env);
    return Status;
}

/* The sink's hot-plug line.  Maps the transmitter for the read alone, so it can be polled from a thread. */
BOOLEAN
Msm1HdmiSinkPresent(_In_ PFDT_DRIVER_TREE VpuTree)
{
    HDMI_ENV Env;
    BOOLEAN Present = FALSE;

    RtlZeroMemory(&Env, sizeof(Env));
    Env.VpuTree = VpuTree;
    Env.Soc = Msm1FindSoc(VpuTree);
    if (NT_SUCCESS(HdmiMapTransmitter(&Env)))
        Present = TopRead(&Env, TOP_STAT0) != 0;
    HdmiReleaseEnv(&Env);
    return Present;
}

/* The encoder line the active picture starts at and the frame's line count, for a size the table has. */
BOOLEAN
Msm1HdmiVerticalWindow(_In_ ULONG Width, _In_ ULONG Height, _Out_ PULONG FirstLine, _Out_ PULONG TotalLines)
{
    const HDMI_TIMING *T = HdmiFindTiming(Width, Height);

    if (T == NULL)
        return FALSE;
    *FirstLine = T->VTotal - T->VSyncStart;     /* where the generated image puts VAVON_BLINE */
    *TotalLines = T->VTotal;
    return TRUE;
}

BOOLEAN
Msm1HdmiModeSupported(_In_ PFDT_DRIVER_TREE VpuTree, _In_ ULONG Width, _In_ ULONG Height)
{
    const MSM1_SOC *Soc = Msm1FindSoc(VpuTree);

    return Soc != NULL && HdmiFindTiming(Width, Height) != NULL;
}

NTSTATUS
Msm1HdmiSetMode(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _In_ PUCHAR Vpu,
    _In_ ULONG VpuSize,
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    const HDMI_TIMING *T = HdmiFindTiming(Width, Height);
    ULONG OutWidth, OutHeight;

    if (T == NULL)
        return STATUS_NOT_SUPPORTED;
    return HdmiStart(VpuTree, Vpu, VpuSize, T, FALSE, &OutWidth, &OutHeight);
}

/*
 * The sink's EDID, whichever way the output was brought up.  When the loader already drives HDMI the cold start
 * returns before it touches the transmitter, so the EDID is read here on a mapping of its own.  Read-only: the
 * DDC master is the only block that is reset.  A missing or unreadable sink is not an error, just no descriptor.
 */
NTSTATUS
Msm1HdmiReadEdid(
    _In_ PFDT_DRIVER_TREE VpuTree,
    _Out_writes_bytes_(MSM1_EDID_MAX_SIZE) PUCHAR Edid,
    _Out_ PULONG Length)
{
    HDMI_ENV Env;
    NTSTATUS Status;

    *Length = 0;
    if (VpuTree == NULL || Edid == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&Env, sizeof(Env));
    Env.VpuTree = VpuTree;
    Env.Soc = Msm1FindSoc(VpuTree);
    Status = HdmiMapTransmitter(&Env);
    if (!NT_SUCCESS(Status))
        goto Done;

    if (!TopRead(&Env, TOP_STAT0))
    {
        DbgPrintEx(101, 0, "MESONSM1VPU: no sink (HPD low), no EDID\n");
        goto Done;
    }
    HdmiProbeEdid(&Env, Edid, Length);

Done:
    HdmiReleaseEnv(&Env);
    return Status;
}
