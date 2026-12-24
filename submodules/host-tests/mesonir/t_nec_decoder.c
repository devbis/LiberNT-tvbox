/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The remote control receiver decodes NEC frames and repeats, rejects damaged ones and finds the keys
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include "nec.h"
#include "keymap.h"
#include <hostrt.h>

static NEC_DECODER Decoder;
static ULONG Frames, Repeats;

static VOID Edge(ULONG Duration)
{
    NEC_EVENT Event = NecDecodeEdge(&Decoder, Duration);

    Frames += Event == NecEventFrame;
    Repeats += Event == NecEventRepeat;
}

static VOID SendFrame(ULONG Frame, ULONG Percent, ULONG DamagedBit)
{
    ULONG Bit;

    Edge(81910);
    Edge(9000 * Percent / 100);
    Edge(4500 * Percent / 100);
    for (Bit = 0; Bit < 32; Bit++)
    {
        Edge(560 * Percent / 100);
        Edge(Bit == DamagedBit ? 3000 : ((Frame >> Bit) & 1 ? 1690 : 560) * Percent / 100);
    }
    Edge(560 * Percent / 100);
}

static VOID SendRepeat(VOID)
{
    Edge(40000);
    Edge(9000);
    Edge(2250);
    Edge(560);
}

static ULONG FrameOf(ULONG Address, ULONG Command)
{
    return Address | (Command << 16) | ((~Command & 0xFF) << 24);
}

int main(void)
{
    static const ULONG Speeds[] = { 100, 88, 112 };
    ULONG i, Map, Key;

    for (i = 0; i < RTL_NUMBER_OF(Speeds); i++)
    {
        Frames = Repeats = 0;
        SendFrame(FrameOf(0xFE01, 0x16), Speeds[i], MAXULONG);
        HOST_CHECK_MSG(Frames == 1 && Decoder.Frame == 0xE916FE01, "%u%%: %u frames, 0x%08x", (unsigned)Speeds[i],
                       (unsigned)Frames, (unsigned)Decoder.Frame);
        SendRepeat();
        SendRepeat();
        HOST_CHECK_MSG(Repeats == 2 && Frames == 1, "%u%%: %u repeats", (unsigned)Speeds[i], (unsigned)Repeats);
    }

    Frames = Repeats = 0;
    SendFrame(FrameOf(0xFE01, 0x16), 100, 20);
    HOST_CHECK_MSG(!Frames && !Repeats, "a frame with a damaged bit was accepted");
    SendFrame(FrameOf(0xFE01, 0x16) ^ (1UL << 17), 100, MAXULONG);
    HOST_CHECK_MSG(!Frames, "a command that does not match its inverse was accepted");
    for (i = 0; i < 1000; i++)
        Edge((i * 7919) % 8192 * 10 % 7400);
    HOST_CHECK_MSG(!Frames && !Repeats, "noise gave %u frames and %u repeats", (unsigned)Frames, (unsigned)Repeats);
    SendFrame(FrameOf(0xDD22, 0xCE), 100, MAXULONG);
    HOST_CHECK_MSG(Frames == 1, "no frame after noise");

    HOST_CHECK(MesonIrFindScanCode(FrameOf(0xFE01, 0x16)) == (MESONIR_E0 | 0x48));
    HOST_CHECK(MesonIrFindScanCode(FrameOf(0xDD22, 0xCE)) == 0x1C);
    HOST_CHECK_MSG(MesonIrFindScanCode(FrameOf(0xFE01, 0x19)) == 0x01, "the Back key is not Esc");
    HOST_CHECK(MesonIrFindScanCode(FrameOf(0xFE01, 0xFF)) == 0);
    HOST_CHECK(MesonIrFindScanCode(FrameOf(0x1234, 0x16)) == 0);
    for (Map = 0; Map < RTL_NUMBER_OF(MesonIrKeymaps); Map++)
    {
        for (Key = 0; Key < MesonIrKeymaps[Map].Count; Key++)
        {
            const MESONIR_KEY *Entry = &MesonIrKeymaps[Map].Keys[Key];

            HOST_CHECK_MSG(MesonIrFindScanCode(FrameOf(MesonIrKeymaps[Map].Address, Entry->Command)) == Entry->ScanCode &&
                           (Entry->ScanCode & 0xFF) != 0 && (Entry->ScanCode & 0x80) == 0,
                           "map %04x command %02x", MesonIrKeymaps[Map].Address, Entry->Command);
        }
    }
    return HOST_CHECK_DONE();
}
