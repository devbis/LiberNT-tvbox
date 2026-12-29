/*
 * PROJECT:     LiberNT Amlogic HDMI Audio Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Registers between the memory and the HDMI transmitter
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include "audiopath.h"

#define FRDDR_CTRL0             0x00
#define FRDDR_CTRL1             0x04
#define FRDDR_START_ADDR        0x08
#define FRDDR_FINISH_ADDR       0x0c
#define FRDDR_INT_ADDR          0x10
#define FRDDR_STATUS2           0x18
#define FRDDR_INIT_ADDR         0x24
#define FRDDR_CTRL2             0x28
#define FRDDR_DMA_ENABLE        (1u << 31)
#define FRDDR_PP_MODE           (1u << 30)
#define FRDDR_CTRL0_INT_MASK    (0xffu << 16)
#define FRDDR_STATUS2_SEL_MASK  (0xfu << 8)
#define FRDDR_FORCE_FINISH      (1u << 12)
#define FRDDR_DEPTH_MASK        (0xffu << 24)
#define FRDDR_OUT1_SELECT_MASK  0x1fu
#define FRDDR_OUT1_ENABLE       (1u << 4)

#define TDMOUT_CTRL0            0x00
#define TDMOUT_CTRL1            0x04
#define TDMOUT_SWAP             0x08
#define TDMOUT_MASK0            0x0c
#define TDMOUT_MASK1            0x10
#define TDMOUT_MASK2            0x14
#define TDMOUT_MASK3            0x18
#define TDMOUT_GAIN0            0x20
#define TDMOUT_ENABLE           (1u << 31)
#define TDMOUT_RESET_OUT        (1u << 29)
#define TDMOUT_RESET_IN         (1u << 28)
#define TDMOUT_WS_INVERT         (1u << 28)
#define TDMOUT_GAIN_ENABLE      (1u << 26)
#define TDMOUT_CTRL0_FORMAT_MASK 0x000fffffu

#define TOHDMITX_I2S_BLOCK_INV  (1u << 7)
#define TOHDMITX_INPUT_B        ((1u << 12) | (1u << 8) | (1u << 4))

#define FIX_PLL_ENABLE      (1u << 28)
#define FIX_PLL_LOCKED      (1u << 31)
#define MPLL_CNTL6_INIT         0x40000033u
#define MPLL_SDM_MASK           0x3fffu
#define MPLL_N2_SHIFT           20
#define MPLL_N2_MASK            (0x1ffu << MPLL_N2_SHIFT)
#define MPLL_SSEN               (1u << 29)
#define MPLL_SDM_ENABLE         (1u << 30)
#define MPLL_GATE               (1u << 31)
#define MPLL2_N2                6u
#define MPLL2_SDM               12807u
#define MPLL2_SETTLE_US         100

#define AUDIO_CLK_GATE_EN       0x00
#define AUDIO_MCLK_B_CTRL       0x0c
#define AUDIO_MST_B_SCLK_CTRL0  0x48
#define AUDIO_MST_B_SCLK_CTRL1  0x4c
#define AUDIO_TDMOUT_B_CTRL     0x94

#define AUDIO_CLK_DDR_ARB       (1u << 0)
#define AUDIO_CLK_TDMOUT_B      (1u << 7)
#define AUDIO_CLK_FRDDR_A       (1u << 9)
#define AUDIO_MCLK_ENABLE       (1u << 31)
#define AUDIO_MCLK_PARENT_MASK  (7u << 24)
#define AUDIO_MCLK_DIV_MASK     0xffffu
#define AUDIO_SCLK_PRE_ENABLE   (1u << 31)
#define AUDIO_SCLK_POST_ENABLE  (1u << 30)
#define AUDIO_SCLK_DIV_MASK     (0x3ffu << 20)
#define AUDIO_LRCLK_DIV_MASK    0x000fffffu
#define AUDIO_TDM_SCLK_PARENT   (0xfu << 24)
#define AUDIO_TDM_LRCLK_PARENT  (0xfu << 20)
#define AUDIO_TDM_SCLK_ENABLE   (1u << 31)
#define AUDIO_TDM_LRCLK_ENABLE  (1u << 30)

#define HDMI_PHY_STAT0          0x3004
#define HDMI_PHY_HPD            0x02
#define HDMI_TOP_STAT0          (0x8000 + (0x00e << 2))
#define HDMI_TOP_CLK_CNTL       (0x8000 + (0x001 << 2))
#define HDMI_TOP_CLK_AUDIO      0x0c
#define HDMI_AUD_CONF0          0x3100
#define HDMI_AUD_CONF1          0x3101
#define HDMI_AUD_N1             0x3200
#define HDMI_AUD_N2             0x3201
#define HDMI_AUD_N3             0x3202
#define HDMI_AUD_N_ATOMIC       0x80
#define HDMI_AUD_CTS1           0x3203
#define HDMI_AUD_CTS2           0x3204
#define HDMI_AUD_CTS3           0x3205
#define HDMI_AUD_INPUTCLKFS     0x3206
#define HDMI_AUD_I2S_ENABLE0    0x01
#define HDMI_AUD_I2S_SELECT     0x20
#define HDMI_AUD_FIFO_RESET     0x80
#define HDMI_AUD_INPUTCLKFS_64  0x04
#define HDMI_FC_AUDICONF0       0x1025
#define HDMI_FC_AUDICONF1       0x1026
#define HDMI_FC_AUDICONF2       0x1027
#define HDMI_FC_AUDICONF3       0x1028
#define HDMI_FC_AUDSCONF        0x1063
#define HDMI_FC_AUDSCONF_8CH    0x01
#define HDMI_FC_AUDSV           0x1065
#define HDMI_FC_AUDSCHNLS0      0x1067
#define HDMI_FC_AUDSCHNLS2      0x1069
#define HDMI_FC_AUDSCHNLS3      0x106a
#define HDMI_FC_AUDSCHNLS4      0x106b
#define HDMI_FC_AUDSCHNLS5      0x106c
#define HDMI_FC_AUDSCHNLS6      0x106d
#define HDMI_FC_AUDSCHNLS7      0x106e
#define HDMI_FC_AUDSCHNLS8      0x106f
#define HDMI_FC_DATAUTO3        0x10b7
#define HDMI_FC_PACKET_TX_EN    0x10e3
#define HDMI_FC_AUDIO_PACKETS   0x09
#define HDMI_MC_CLKDIS          0x4001
#define HDMI_MC_SWRSTZ          0x4002
#define HDMI_MC_SWRSTZ_AUDIO    0xe7
#define HDMI_MC_AUDCLK_DISABLE  0x08
#define HDMI_FC_AUDIO_AUTO_MASK 0x03
#define HDMI_AUDIO_N_48KHZ      6144u

/* As in rk3328hdmi: full scale distorts downstream, so 100% on the slider is -30 dB (5 steps of 6 dB) */
#define OUTPUT_HEADROOM_STEPS   5
#define OUTPUT_SILENT_STEPS     10

#define HDMI_I2S_SETTLE_US      40

#define FRDDR_BURST_BYTES       8
#define FRDDR_THRESHOLD_SHIFT   16
#define FRDDR_CHANNELS_SHIFT    24

const MESON_AUDIO_SOC MesonAudioSm1 =
{
    .FixPll = 0x2a0,
    .Mpll = 0x28c,
    .ToHdmiEnable = { 1u << 31 },
    .ClockPhaseMask = 0x15,
    .ClockPhase = 0x15,
    .FrddrFifoBytes = 256,
    .HdmiSampleBits = 16,
    .HdmiInfoRate = 0x0d,
    .HdmiStatusRate = 0x32,
};

/* Offsets of sc2.h, bits of auge/tdm_hw.c and auge/ddr_mngr.c in the vendor kernel */
const MESON_AUDIO_SOC MesonAudioSc2 =
{
    .FixPll = 0x040,
    .Mpll = 0x194,
    .ToHdmiClock = (1u << 20) | (1u << 19) | (1u << 16),
    .ToHdmiEnable = { 1u << 28, 1u << 29 },
    .ClockPhaseMask = 0x3f,
    .ClockPhase = 0x23,
    .TdmoutClockMask = (1u << 29) | (1u << 28),
    .TdmoutClock = 1u << 28,
    .FrddrChannels = 0xffu << FRDDR_CHANNELS_SHIFT,
    .FrddrThresholdMask = 0xffu << FRDDR_THRESHOLD_SHIFT,
    .FrddrUrgent = 1u << 0,
    .FrddrFifoBytes = 1024,
    .ArbiterEnable = (1u << 31) | 0xfff,
    .ResetOffset = 0x28,
    .ResetBits = (1u << 13) | (1u << 9),
    .HotPlugStatus = HDMI_TOP_STAT0,
    .HdmiStartsMuted = TRUE,
    .HdmiSampleBits = 24,
    .HdmiInfoRate = 0,
    .HdmiStatusRate = 0x02,
};

static ULONG
Read(PUCHAR Register)
{
    return READ_REGISTER_ULONG((PULONG)Register);
}

static VOID
Write(PUCHAR Register, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)Register, Value);
}

static VOID
Update(PUCHAR Register, ULONG Mask, ULONG Value)
{
    Write(Register, (Read(Register) & ~Mask) | (Value & Mask));
}

static UCHAR
ReadHdmi(const MESON_AUDIO_PATH *Path, ULONG Offset)
{
    return READ_REGISTER_UCHAR(Path->HdmiTx + Offset);
}

static VOID
WriteHdmi(const MESON_AUDIO_PATH *Path, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_UCHAR(Path->HdmiTx + Offset, (UCHAR)Value);
}

/* Order and bits of audio_mute_op and set_aud_fifo_rst in the vendor hdmi_tx_hw.c */
static VOID
UnmuteHdmi(const MESON_AUDIO_PATH *Path)
{
    Update(Path->HdmiTx + HDMI_TOP_CLK_CNTL, HDMI_TOP_CLK_AUDIO, HDMI_TOP_CLK_AUDIO);
    WriteHdmi(Path, HDMI_FC_PACKET_TX_EN, ReadHdmi(Path, HDMI_FC_PACKET_TX_EN) | HDMI_FC_AUDIO_PACKETS);
    WriteHdmi(Path, HDMI_AUD_CONF0, HDMI_AUD_I2S_SELECT | HDMI_AUD_I2S_ENABLE0);
    KeStallExecutionProcessor(HDMI_I2S_SETTLE_US);
    WriteHdmi(Path, HDMI_AUD_CONF0, HDMI_AUD_FIFO_RESET | HDMI_AUD_I2S_SELECT | HDMI_AUD_I2S_ENABLE0);
    WriteHdmi(Path, HDMI_AUD_CONF0, HDMI_AUD_I2S_SELECT | HDMI_AUD_I2S_ENABLE0);
    WriteHdmi(Path, HDMI_MC_SWRSTZ, HDMI_MC_SWRSTZ_AUDIO);
    WriteHdmi(Path, HDMI_AUD_N1, HDMI_AUDIO_N_48KHZ & 0xff);
}

static VOID
MuteHdmi(const MESON_AUDIO_PATH *Path)
{
    WriteHdmi(Path, HDMI_FC_PACKET_TX_EN, ReadHdmi(Path, HDMI_FC_PACKET_TX_EN) & ~HDMI_FC_AUDIO_PACKETS);
    Update(Path->HdmiTx + HDMI_TOP_CLK_CNTL, HDMI_TOP_CLK_AUDIO, 0);
}

static NTSTATUS
StartMpll2(const MESON_AUDIO_PATH *Path)
{
    PUCHAR Mpll = Path->Pll + Path->Soc->Mpll;
    ULONG Current, Config, Mask;

    Current = Read(Path->Pll + Path->Soc->FixPll);
    if ((Current & (FIX_PLL_ENABLE | FIX_PLL_LOCKED)) != (FIX_PLL_ENABLE | FIX_PLL_LOCKED))
        return STATUS_DEVICE_NOT_READY;

    Config = MPLL_SDM_ENABLE | (MPLL2_N2 << MPLL_N2_SHIFT) | MPLL2_SDM;
    Mask = MPLL_GATE | MPLL_SSEN | MPLL_SDM_ENABLE | MPLL_N2_MASK | MPLL_SDM_MASK;
    Current = Read(Mpll);
    if ((Current & Mask) == (MPLL_GATE | Config))
        return STATUS_SUCCESS;

    Write(Mpll, Current & ~Mask);
    Write(Mpll + sizeof(ULONG), MPLL_CNTL6_INIT);
    Write(Mpll, (Current & ~Mask) | Config);
    KeMemoryBarrier();
    Write(Mpll, (Current & ~Mask) | Config | MPLL_GATE);
    KeMemoryBarrier();
    KeStallExecutionProcessor(MPLL2_SETTLE_US);
    return STATUS_SUCCESS;
}

NTSTATUS
MesonAudioStartClocks(_In_ const MESON_AUDIO_PATH *Path)
{
    NTSTATUS Status = StartMpll2(Path);

    if (!NT_SUCCESS(Status))
        return Status;

    /* The audio clocks use MPLL2 (294.912 MHz) for a 12.288 MHz MCLK. */
    Update(Path->Clock + AUDIO_CLK_GATE_EN,
                 AUDIO_CLK_DDR_ARB | AUDIO_CLK_TDMOUT_B | AUDIO_CLK_FRDDR_A,
                 AUDIO_CLK_DDR_ARB | AUDIO_CLK_TDMOUT_B | AUDIO_CLK_FRDDR_A);
    Update(Path->Clock + AUDIO_MCLK_B_CTRL,
                 AUDIO_MCLK_ENABLE | AUDIO_MCLK_PARENT_MASK | AUDIO_MCLK_DIV_MASK,
                 AUDIO_MCLK_ENABLE | (2u << 24) | 23u);

    /* 48 kHz stereo I2S: 64-bit frame, 3.072 MHz SCLK and 48 kHz LRCLK. */
    Update(Path->Clock + AUDIO_MST_B_SCLK_CTRL0,
                 AUDIO_SCLK_PRE_ENABLE | AUDIO_SCLK_POST_ENABLE | AUDIO_SCLK_DIV_MASK |
                     AUDIO_LRCLK_DIV_MASK,
                 AUDIO_SCLK_PRE_ENABLE | AUDIO_SCLK_POST_ENABLE | (3u << 20) |
                     (31u << 10) | 63u);
    Update(Path->Clock + AUDIO_MST_B_SCLK_CTRL1,
                 Path->Soc->ClockPhaseMask, Path->Soc->ClockPhase);

    /* TDMOUT_B takes the B master SCLK/LRCLK pair. */
    Update(Path->Clock + AUDIO_TDMOUT_B_CTRL,
                 AUDIO_TDM_SCLK_ENABLE | AUDIO_TDM_LRCLK_ENABLE |
                     AUDIO_TDM_SCLK_PARENT | AUDIO_TDM_LRCLK_PARENT | Path->Soc->TdmoutClockMask,
                 AUDIO_TDM_SCLK_ENABLE | AUDIO_TDM_LRCLK_ENABLE |
                     (1u << 24) | (1u << 20) | Path->Soc->TdmoutClock);
    if (Path->Arbiter != NULL)
        Write(Path->Arbiter, Path->Soc->ArbiterEnable);
    return STATUS_SUCCESS;
}

UCHAR
MesonAudioGain(_In_ ULONG StepsBelowFull)
{
    if (StepsBelowFull >= OUTPUT_SILENT_STEPS)
        return 0;
    return (UCHAR)max(256u >> (StepsBelowFull + OUTPUT_HEADROOM_STEPS), 1u);
}

VOID
MesonAudioSetGain(_In_ const MESON_AUDIO_PATH *Path, _In_reads_(MESON_AUDIO_CHANNELS) const UCHAR *Gain)
{
    Write(Path->Tdmout + TDMOUT_GAIN0, Gain[0] | (Gain[1] << 8));
    if (Path->GainEnable != NULL)
        Update(Path->GainEnable, 0xff, 0xff);
    else
        Update(Path->Tdmout + TDMOUT_CTRL1, TDMOUT_GAIN_ENABLE, TDMOUT_GAIN_ENABLE);
}

VOID
MesonAudioStart(_In_ const MESON_AUDIO_PATH *Path, _In_ ULONG Buffer, _In_ ULONG Size, _In_ ULONG Period,
                _In_reads_(MESON_AUDIO_CHANNELS) const UCHAR *Gain)
{
    ULONG FifoBytes, Control, Output, TdmControl, FrddrControl0, ToHdmi, Index;

    if (Path->Soc->ResetBits != 0)
    {
        Update(Path->Clock + Path->Soc->ResetOffset, Path->Soc->ResetBits, Path->Soc->ResetBits);
        Update(Path->Clock + Path->Soc->ResetOffset, Path->Soc->ResetBits, 0);
    }

    /* Configure FRDDR_A for its single-buffer mode and TDMOUT_B input 0. */
    FrddrControl0 = Read(Path->Frddr + FRDDR_CTRL0) &
                    ~(FRDDR_DMA_ENABLE | FRDDR_PP_MODE | FRDDR_CTRL0_INT_MASK);
    FrddrControl0 |= Path->Soc->FrddrUrgent;
    Write(Path->Frddr + FRDDR_CTRL0, FrddrControl0);
    Control = Read(Path->Frddr + FRDDR_CTRL2) & ~FRDDR_OUT1_SELECT_MASK;
    Control = (Control & ~Path->Soc->FrddrChannels) | 1u | FRDDR_OUT1_ENABLE;
    if (Path->Soc->FrddrChannels != 0)
        Control |= (MESON_AUDIO_CHANNELS - 1) << FRDDR_CHANNELS_SHIFT;
    Output = Control;
    /* The vendor aml_frddr_enable connects the output only after the DMA runs */
    if (Path->Soc->ResetBits != 0)
        Control &= ~FRDDR_OUT1_ENABLE;
    Write(Path->Frddr + FRDDR_CTRL2, Control);

    FifoBytes = max(min(Period, Path->Soc->FrddrFifoBytes), 2 * FRDDR_BURST_BYTES);
    Control = Read(Path->Frddr + FRDDR_CTRL1) &
              ~(FRDDR_STATUS2_SEL_MASK | FRDDR_DEPTH_MASK | FRDDR_FORCE_FINISH | Path->Soc->FrddrThresholdMask);
    if (Path->Soc->FrddrThresholdMask != 0)
    {
        Control |= (FifoBytes / 2 / FRDDR_BURST_BYTES - 1) << FRDDR_THRESHOLD_SHIFT;
        FifoBytes = Path->Soc->FrddrFifoBytes;
    }
    Control |= (FifoBytes / FRDDR_BURST_BYTES - 1) << 24;
    Write(Path->Frddr + FRDDR_CTRL1, Control);
    Write(Path->Frddr + FRDDR_START_ADDR, Buffer);
    Write(Path->Frddr + FRDDR_FINISH_ADDR, Buffer + Size - 8);
    Write(Path->Frddr + FRDDR_INT_ADDR, Buffer + Period - 8);
    Write(Path->Frddr + FRDDR_INIT_ADDR, Buffer);
    Write(Path->Frddr + FRDDR_CTRL1, Control | FRDDR_FORCE_FINISH);
    Write(Path->Frddr + FRDDR_CTRL1, Control);

    /* TDMOUT_B formats signed 16-bit samples in two 32-bit I2S slots. */
    TdmControl = Read(Path->Tdmout + TDMOUT_CTRL0);
    TdmControl &= ~(TDMOUT_ENABLE | TDMOUT_RESET_OUT | TDMOUT_RESET_IN);
    TdmControl = (TdmControl & ~TDMOUT_CTRL0_FORMAT_MASK) |
                 (31u) | (1u << 5) | (2u << 15);
    Write(Path->Tdmout + TDMOUT_CTRL0, TdmControl);
    Write(Path->Tdmout + TDMOUT_CTRL1, (2u << 4) | (15u << 8) | TDMOUT_WS_INVERT);
    Write(Path->Tdmout + TDMOUT_SWAP, 0x76543210u);
    Write(Path->Tdmout + TDMOUT_MASK0, 0x3u);
    Write(Path->Tdmout + TDMOUT_MASK1, 0);
    Write(Path->Tdmout + TDMOUT_MASK2, 0);
    Write(Path->Tdmout + TDMOUT_MASK3, 0);

    /* The Linux SM1 path releases output reset before input reset. */
    Write(Path->Tdmout + TDMOUT_CTRL0, TdmControl | TDMOUT_RESET_OUT);
    Write(Path->Tdmout + TDMOUT_CTRL0, TdmControl | TDMOUT_RESET_OUT | TDMOUT_RESET_IN);

    /* The board routes TOHDMITX I2S input B to the DesignWare HDMI block. */
    ToHdmi = Path->Soc->ToHdmiClock | TOHDMITX_I2S_BLOCK_INV | TOHDMITX_INPUT_B;
    Write(Path->ToHdmiTx, ToHdmi);

    /* Configure 48 kHz LPCM and let the HDMI block derive CTS from TMDS. */
    WriteHdmi(Path, HDMI_AUD_CONF0, 0);
    WriteHdmi(Path, HDMI_AUD_CONF1, Path->Soc->HdmiSampleBits);
    WriteHdmi(Path, HDMI_AUD_INPUTCLKFS, HDMI_AUD_INPUTCLKFS_64);
    WriteHdmi(Path, HDMI_AUD_CTS3, 0);
    WriteHdmi(Path, HDMI_AUD_CTS2, 0);
    WriteHdmi(Path, HDMI_AUD_CTS1, 0);
    WriteHdmi(Path, HDMI_AUD_N3, ((HDMI_AUDIO_N_48KHZ >> 16) & 0x0f) | (Path->Soc->HdmiStartsMuted ? HDMI_AUD_N_ATOMIC : 0));
    WriteHdmi(Path, HDMI_AUD_N2, (UCHAR)((HDMI_AUDIO_N_48KHZ >> 8) & 0xff));
    WriteHdmi(Path, HDMI_AUD_N1, (UCHAR)(HDMI_AUDIO_N_48KHZ & 0xff));

    WriteHdmi(Path, HDMI_FC_AUDICONF0, 0x10); /* two channels */
    WriteHdmi(Path, HDMI_FC_AUDICONF1, Path->Soc->HdmiInfoRate);
    WriteHdmi(Path, HDMI_FC_AUDICONF2, 0);    /* stereo channel allocation */
    WriteHdmi(Path, HDMI_FC_AUDICONF3, 0);
    if (Path->Soc->HdmiStartsMuted)
    {
        WriteHdmi(Path, HDMI_FC_AUDSCONF, ReadHdmi(Path, HDMI_FC_AUDSCONF) & ~HDMI_FC_AUDSCONF_8CH);
        /* The vendor setup of the transmitter writes 0x11, which marks both channels as invalid */
        WriteHdmi(Path, HDMI_FC_AUDSV, 0);
    }
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS0, 0x01);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS2, 0x02);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS3, 0x22);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS4, 0x22);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS5, 0x11);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS6, 0x11);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS7, Path->Soc->HdmiStatusRate);
    WriteHdmi(Path, HDMI_FC_AUDSCHNLS8, 0xdb);
    WriteHdmi(Path, HDMI_FC_DATAUTO3, ReadHdmi(Path, HDMI_FC_DATAUTO3) & ~HDMI_FC_AUDIO_AUTO_MASK);
    WriteHdmi(Path, HDMI_MC_CLKDIS, ReadHdmi(Path, HDMI_MC_CLKDIS) | HDMI_MC_AUDCLK_DISABLE);

    MesonAudioSetGain(Path, Gain);
    Write(Path->Tdmout + TDMOUT_CTRL0, TdmControl | TDMOUT_RESET_OUT | TDMOUT_RESET_IN | TDMOUT_ENABLE);
    for (Index = 0; Index < RTL_NUMBER_OF(Path->Soc->ToHdmiEnable); ++Index)
    {
        if (Path->Soc->ToHdmiEnable[Index] == 0)
            continue;
        ToHdmi |= Path->Soc->ToHdmiEnable[Index];
        Write(Path->ToHdmiTx, ToHdmi);
    }

    /* Start DMA last so the HDMI sampler sees valid PCM data from its first frame. */
    Write(Path->Frddr + FRDDR_CTRL0, FrddrControl0 | FRDDR_DMA_ENABLE);
    if (Path->Soc->ResetBits != 0)
        Write(Path->Frddr + FRDDR_CTRL2, Output);
    WriteHdmi(Path, HDMI_MC_CLKDIS, ReadHdmi(Path, HDMI_MC_CLKDIS) & ~HDMI_MC_AUDCLK_DISABLE);
    WriteHdmi(Path, HDMI_FC_DATAUTO3, ReadHdmi(Path, HDMI_FC_DATAUTO3) | HDMI_FC_AUDIO_AUTO_MASK);
    if (Path->Soc->HdmiStartsMuted)
        UnmuteHdmi(Path);
    else
        WriteHdmi(Path, HDMI_AUD_CONF0, HDMI_AUD_I2S_ENABLE0);
}

VOID
MesonAudioStop(_In_ const MESON_AUDIO_PATH *Path)
{
    ULONG Index;

    WriteHdmi(Path, HDMI_AUD_CONF0, 0);
    if (Path->Soc->HdmiStartsMuted)
        MuteHdmi(Path);
    WriteHdmi(Path, HDMI_FC_DATAUTO3, ReadHdmi(Path, HDMI_FC_DATAUTO3) & ~HDMI_FC_AUDIO_AUTO_MASK);
    WriteHdmi(Path, HDMI_MC_CLKDIS, ReadHdmi(Path, HDMI_MC_CLKDIS) | HDMI_MC_AUDCLK_DISABLE);
    Update(Path->Frddr + FRDDR_CTRL0, FRDDR_DMA_ENABLE, 0);
    Update(Path->Tdmout + TDMOUT_CTRL0, TDMOUT_ENABLE, 0);
    for (Index = RTL_NUMBER_OF(Path->Soc->ToHdmiEnable); Index-- > 0;)
    {
        if (Path->Soc->ToHdmiEnable[Index] != 0)
            Update(Path->ToHdmiTx, Path->Soc->ToHdmiEnable[Index], 0);
    }
    Update(Path->Clock + AUDIO_TDMOUT_B_CTRL, AUDIO_TDM_SCLK_ENABLE | AUDIO_TDM_LRCLK_ENABLE, 0);
    Update(Path->Clock + AUDIO_MST_B_SCLK_CTRL0, AUDIO_SCLK_PRE_ENABLE | AUDIO_SCLK_POST_ENABLE, 0);
    Update(Path->Clock + AUDIO_MCLK_B_CTRL, AUDIO_MCLK_ENABLE, 0);
}

/* The memory manager hands out contiguous pieces whose size is a power of two */
PMDL
MesonAudioAllocatePages(_In_ ULONG Size)
{
    PHYSICAL_ADDRESS Low, High, Piece;

    if (Size == 0 || Size > MAXLONG)
        return NULL;
    Low.QuadPart = 0;
    High.QuadPart = MAXULONG;
    for (Piece.QuadPart = PAGE_SIZE; Piece.QuadPart < Size; Piece.QuadPart <<= 1)
        ;
    return MmAllocatePagesForMdlEx(Low, High, Piece, (SIZE_T)Piece.QuadPart, MmNonCached,
                                   MM_ALLOCATE_FULLY_REQUIRED | MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS);
}

ULONG
MesonAudioPosition(_In_ const MESON_AUDIO_PATH *Path)
{
    return Read(Path->Frddr + FRDDR_STATUS2);
}

BOOLEAN
MesonAudioSinkConnected(_In_ const MESON_AUDIO_PATH *Path)
{
    if (Path->Soc->HotPlugStatus != 0)
        return Read(Path->HdmiTx + Path->Soc->HotPlugStatus) != 0;
    return (ReadHdmi(Path, HDMI_PHY_STAT0) & HDMI_PHY_HPD) != 0;
}

/* 48 kHz with two 16-bit channels is 192 bytes in a millisecond */
ULONG
MesonAudioPollMs(_In_ ULONG PeriodBytes)
{
    ULONG Interval = PeriodBytes / (4 * 192);

    if (PeriodBytes == 0)
        return MESON_AUDIO_IDLE_POLL_MS;
    return min(max(Interval, 1), MESON_AUDIO_IDLE_POLL_MS);
}
