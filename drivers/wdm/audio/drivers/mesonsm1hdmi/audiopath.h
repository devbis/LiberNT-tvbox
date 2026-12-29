/*
 * PROJECT:     LiberNT Amlogic HDMI Audio Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Registers between the memory and the HDMI transmitter
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define MESON_AUDIO_CHANNELS 2
#define MESON_AUDIO_IDLE_POLL_MS 10

typedef struct _MESON_AUDIO_SOC
{
    ULONG FixPll;
    ULONG Mpll;
    ULONG ToHdmiClock;
    ULONG ToHdmiEnable[2];
    ULONG ClockPhaseMask;
    ULONG ClockPhase;
    ULONG TdmoutClockMask;
    ULONG TdmoutClock;
    ULONG FrddrChannels;
    ULONG FrddrThresholdMask;
    ULONG FrddrUrgent;
    ULONG FrddrFifoBytes;
    ULONG ArbiterEnable;
    ULONG ResetOffset;
    ULONG ResetBits;
    ULONG HotPlugStatus;
    BOOLEAN HdmiStartsMuted;
    UCHAR HdmiSampleBits;
    UCHAR HdmiInfoRate;
    UCHAR HdmiStatusRate;
} MESON_AUDIO_SOC;

typedef struct _MESON_AUDIO_PATH
{
    const MESON_AUDIO_SOC *Soc;
    PUCHAR Clock;
    PUCHAR Frddr;
    PUCHAR Tdmout;
    PUCHAR ToHdmiTx;
    PUCHAR Arbiter;
    PUCHAR GainEnable;
    PUCHAR Pll;
    PUCHAR HdmiTx;
} MESON_AUDIO_PATH, *PMESON_AUDIO_PATH;

extern const MESON_AUDIO_SOC MesonAudioSm1;
extern const MESON_AUDIO_SOC MesonAudioSc2;

NTSTATUS MesonAudioStartClocks(_In_ const MESON_AUDIO_PATH *Path);
VOID MesonAudioStart(_In_ const MESON_AUDIO_PATH *Path, _In_ ULONG Buffer, _In_ ULONG Size, _In_ ULONG Period,
                     _In_reads_(MESON_AUDIO_CHANNELS) const UCHAR *Gain);
PMDL MesonAudioAllocatePages(_In_ ULONG Size);
VOID MesonAudioStop(_In_ const MESON_AUDIO_PATH *Path);
VOID MesonAudioSetGain(_In_ const MESON_AUDIO_PATH *Path, _In_reads_(MESON_AUDIO_CHANNELS) const UCHAR *Gain);
UCHAR MesonAudioGain(_In_ ULONG StepsBelowFull);
ULONG MesonAudioPosition(_In_ const MESON_AUDIO_PATH *Path);
ULONG MesonAudioPollMs(_In_ ULONG PeriodBytes);
BOOLEAN MesonAudioSinkConnected(_In_ const MESON_AUDIO_PATH *Path);
