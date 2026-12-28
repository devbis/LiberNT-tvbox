/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     HDMI sound of the Amlogic boards starts and stops its blocks in order, with the bits of each chip
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <string.h>
#include <hostrt.h>

typedef struct _HOST_WRITE { ULONG Offset, Value; } HOST_WRITE;

static UCHAR Bus[0x1000], Pll[0x400], Hdmi[0x10000];
static HOST_WRITE Log[256];
static ULONG Count;

static ULONG HostOffset(const UCHAR *Register)
{
    if (Register >= Bus && Register < Bus + sizeof(Bus))
        return (ULONG)(Register - Bus);
    if (Register >= Pll && Register < Pll + sizeof(Pll))
        return 0x10000 + (ULONG)(Register - Pll);
    HOST_CHECK_MSG(Register >= Hdmi && Register < Hdmi + sizeof(Hdmi), "access outside every block");
    return 0x20000 + (ULONG)(Register - Hdmi);
}

static VOID HostLog(PUCHAR Register, ULONG Value)
{
    HOST_CHECK(Count < RTL_NUMBER_OF(Log));
    Log[Count].Offset = HostOffset(Register);
    Log[Count++].Value = Value;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    HostLog((PUCHAR)Register, Value);
    *Register = Value;
}

static VOID HostWriteByte(PUCHAR Register, UCHAR Value)
{
    HostLog(Register, Value);
    *Register = Value;
}

static ULONG HostRead(PULONG Register) { HostOffset((PUCHAR)Register); return *Register; }

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#undef READ_REGISTER_UCHAR
#undef WRITE_REGISTER_UCHAR
#undef KeStallExecutionProcessor
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define READ_REGISTER_UCHAR(Register) (*(Register))
#define WRITE_REGISTER_UCHAR(Register, Value) HostWriteByte(Register, Value)
#define KeStallExecutionProcessor(Time) ((VOID)(Time))

#include "audiopath.c"

static const UCHAR Loud[2] = { 255, 128 };

static MESON_AUDIO_PATH Board(const MESON_AUDIO_SOC *Soc)
{
    MESON_AUDIO_PATH Path = { Soc, Bus, Bus + 0x1c0, Bus + 0x540, Bus + 0x744, NULL, NULL, Pll, Hdmi };

    if (Soc == &MesonAudioSc2)
    {
        Path.Arbiter = Bus + 0x280;
        Path.GainEnable = Bus + 0xaf0;
    }
    memset(Bus, 0, sizeof(Bus));
    memset(Pll, 0, sizeof(Pll));
    memset(Hdmi, 0, sizeof(Hdmi));
    *(PULONG)(Pll + Soc->FixPll) = 0x90000000;
    Count = 0;
    return Path;
}

static ULONG Value(ULONG Offset) { return *(PULONG)(Bus + Offset); }

static ULONG LastWrite(ULONG Offset, ULONG Bits)
{
    ULONG Index;

    for (Index = Count; Index-- > 0;)
        if (Log[Index].Offset == Offset && (Log[Index].Value & Bits) == Bits)
            return Index;
    HOST_CHECK_MSG(FALSE, "0x%x never gets 0x%x", (unsigned)Offset, (unsigned)Bits);
    return 0;
}

static VOID TestStart(const MESON_AUDIO_SOC *Soc, ULONG Bridge, ULONG BridgeEnable, ULONG Mpll)
{
    MESON_AUDIO_PATH Path = Board(Soc);
    ULONG Dma, Index, Other = Soc == &MesonAudioSc2 ? 0 : 1UL << 26;

    HOST_CHECK(MesonAudioStartClocks(&Path) == STATUS_SUCCESS);
    HOST_CHECK(*(PULONG)(Pll + Mpll) == 0xc0603207 && *(PULONG)(Pll + Mpll + 4) == 0x40000033);
    HOST_CHECK(Value(0x000) == 0x281 && Value(0x00c) == 0x82000017);
    HOST_CHECK(Value(0x048) == 0xc0307c3f && Value(0x04c) == 0x15 && Value(0x094) == 0xc1100000);
    Count = 0;
    HOST_CHECK(MesonAudioStartClocks(&Path) == STATUS_SUCCESS);
    for (Index = 0; Index < Count; ++Index)
        HOST_CHECK_MSG(Log[Index].Offset < 0x10000, "restarts a PLL that already has the rate");

    MesonAudioStart(&Path, 0x10000000, 0x4000, 0x1000, Loud);
    HOST_CHECK(Value(0x1c8) == 0x10000000 && Value(0x1cc) == 0x10003ff8);
    HOST_CHECK(Value(0x1d0) == 0x10000ff8 && Value(0x1e4) == 0x10000000);
    HOST_CHECK(Value(0x1c4) == 0x1f000000);
    HOST_CHECK(Value(0x540) == 0xb001003f && Value(0x54c) == 3 && Value(0x560) == 0x80ff);
    HOST_CHECK(Value(0x544) == (0x10000f20 | Other));
    HOST_CHECK_MSG(Value(0x744) == (Bridge | BridgeEnable), "bridge 0x%x", (unsigned)Value(0x744));
    HOST_CHECK(Hdmi[0x3100] == 1 && (Hdmi[0x4001] & 8) == 0 && (Hdmi[0x10b7] & 3) == 3);
    HOST_CHECK(Hdmi[0x3201] == 0x18 && Hdmi[0x3200] == 0);

    Dma = LastWrite(0x1c0, 1UL << 31);
    HOST_CHECK(LastWrite(0x540, 1UL << 31) < LastWrite(0x744, BridgeEnable) && LastWrite(0x744, BridgeEnable) < Dma);
    HOST_CHECK(Dma < LastWrite(0x20000 + 0x3100, 1));

    MesonAudioStop(&Path);
    HOST_CHECK(!(Value(0x1c0) >> 31) && !(Value(0x540) >> 31) && !(Value(0x744) & BridgeEnable));
    HOST_CHECK(!(Value(0x094) >> 30) && !(Value(0x048) >> 30) && !(Value(0x00c) >> 31));
    HOST_CHECK(Hdmi[0x3100] == 0 && (Hdmi[0x4001] & 8) != 0);
}

static VOID TestSc2(VOID)
{
    MESON_AUDIO_PATH Path = Board(&MesonAudioSc2);
    ULONG Index, Seen = 0;

    HOST_CHECK(MesonAudioStartClocks(&Path) == STATUS_SUCCESS);
    MesonAudioStart(&Path, 0x10000000, 0x4000, 0x1000, Loud);
    HOST_CHECK_MSG(Value(0x280) == 0x80000fff, "the memory arbiter runs");
    HOST_CHECK_MSG(Value(0x1e8) == 0x01000011, "the FIFO knows it carries two channels");
    HOST_CHECK_MSG(Value(0xaf0) == 0xff, "the volume has its own switch");
    for (Index = 0; Index < Count; ++Index)
    {
        if (Log[Index].Offset != 0x744)
            continue;
        HOST_CHECK_MSG(Log[Index].Value >> 28 == (Seen == 0 ? 0 : Seen == 1 ? 1 : 3), "clock first, then data");
        Seen++;
    }
    HOST_CHECK(Seen == 3);
}

static VOID TestSink(VOID)
{
    MESON_AUDIO_PATH Path = Board(&MesonAudioSm1);

    HOST_CHECK(!MesonAudioSinkConnected(&Path));
    Hdmi[0x3004] = 0x02;
    HOST_CHECK(MesonAudioSinkConnected(&Path));

    Path = Board(&MesonAudioSc2);
    HOST_CHECK(!MesonAudioSinkConnected(&Path));
    *(PULONG)(Hdmi + 0x8038) = 1;
    HOST_CHECK_MSG(MesonAudioSinkConnected(&Path), "the SC2 reports the cable outside the HDMI controller");
}

static VOID TestPolling(ULONG PeriodUs)
{
    const ULONG PeriodBytes = PeriodUs * 24 / 125;
    const ULONG TickUs = 1000;
    const ULONG IntervalUs = MesonAudioPollMs(PeriodBytes) * 1000 + TickUs;
    ULONG Time, Last = 0, Seen = 0;

    for (Time = IntervalUs; Time <= 1000000; Time += IntervalUs)
    {
        ULONG Playing = Time / PeriodUs % 2;

        if (Playing != Last)
            Seen++;
        Last = Playing;
    }
    HOST_CHECK_MSG(Seen + 1 >= 1000000 / PeriodUs, "sees %u of %u periods of %u us", (unsigned)Seen,
                   (unsigned)(1000000 / PeriodUs), (unsigned)PeriodUs);
}

int
main(void)
{
    TestPolling(10000);
    TestPolling(3000);
    TestPolling(20000);
    HOST_CHECK(MesonAudioPollMs(0) == MESON_AUDIO_IDLE_POLL_MS);
    TestSink();
    MESON_AUDIO_PATH Path = Board(&MesonAudioSc2);

    *(PULONG)(Pll + MesonAudioSc2.FixPll) = 0x10000000;
    HOST_CHECK(MesonAudioStartClocks(&Path) == STATUS_DEVICE_NOT_READY && Count == 0);
    TestStart(&MesonAudioSm1, 0x00001190, 0x80000000, 0x28c);
    TestStart(&MesonAudioSc2, 0x00191190, 0x30000000, 0x194);
    TestSc2();
    return HOST_CHECK_DONE();
}
