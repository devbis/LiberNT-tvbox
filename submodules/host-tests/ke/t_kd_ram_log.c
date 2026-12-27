/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The log kept in memory reads back in order after a restart, and never leaves its area
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntoskrnl.h>
#include <hostrt.h>

#define LOG_SIZE PAGE_SIZE
#define GUARD    64

static UCHAR Memory[GUARD + LOG_SIZE + GUARD] __attribute__((aligned(64)));
static BOOLEAN Mapped;
static UCHAR Flushed[LOG_SIZE];

static PVOID KdpRamLogMap(VOID) { return Mapped ? Memory + GUARD : NULL; }

static VOID KdpRamLogFlush(volatile const VOID *Address, ULONG Length)
{
    ULONG Offset = (ULONG)((const UCHAR *)Address - (Memory + GUARD));

    HOST_CHECK(Offset + Length <= LOG_SIZE);
    RtlCopyMemory(Flushed + Offset, Memory + GUARD + Offset, Length);
}

#include "ntos/kd/kdram.c"
#include "ntos/kd/kdproviders.c"

NTSTATUS NTAPI KdpScreenInit(PKD_DISPATCH_TABLE Table, ULONG Phase) { return STATUS_PORT_DISCONNECTED; }
NTSTATUS NTAPI KdpSerialInit(PKD_DISPATCH_TABLE Table, ULONG Phase) { return STATUS_PORT_DISCONNECTED; }
NTSTATUS NTAPI KdpNetInit(PKD_DISPATCH_TABLE Table, ULONG Phase) { return STATUS_PORT_DISCONNECTED; }
#ifdef KDBG
NTSTATUS NTAPI KdpKdbgInit(PKD_DISPATCH_TABLE Table, ULONG Phase) { return STATUS_PORT_DISCONNECTED; }
#endif

/* What a reader finds after the restart: the oldest byte is at Start once the area is full */
static ULONG ReadBack(PUCHAR Text)
{
    const ULONG *Header = (const ULONG *)Flushed;
    const UCHAR *Data = Flushed + 12;
    ULONG Capacity = LOG_SIZE - 12, Start = Header[1], Size = Header[2];

    HOST_CHECK(Header[0] == 0x43474244 && Size <= Capacity && Start <= Size);
    RtlCopyMemory(Text, Data + Start, Size - Start);
    RtlCopyMemory(Text + Size - Start, Data, Start);
    return Size;
}

static NTSTATUS Start(PSTR Options)
{
    LOADER_PARAMETER_BLOCK Block;

    RtlZeroMemory(&Block, sizeof(Block));
    Block.LoadOptions = Options;
    InitializeListHead(&KdProviders);
    RtlFillMemory(Memory, sizeof(Memory), 0xA5);
    RtlFillMemory(Flushed, sizeof(Flushed), 0xA5);
    KdpRamLogAddress = KdpRamLogSize = 0;
    KdpSelectDebugMode(&Block);
    return KdpRamInit(&DispatchTable[0], 0);
}

int main(void)
{
    static UCHAR Expected[3 * LOG_SIZE], Text[LOG_SIZE];
    ULONG Capacity = LOG_SIZE - 12, Total = 0, Length, Size, i, Step;

    HOST_CHECK(!NT_SUCCESS(Start("KDWATCHDOG=0 DEBUG DEBUGPORT=SCREEN")) && !KdpDebugMode.Ram && KdpDebugMode.Screen);
    HOST_CHECK(KdpRebootSeconds == 0);

    /* Nothing mapped there: the port stays out and nothing is written */
    HOST_CHECK(!NT_SUCCESS(Start("DEBUG DEBUGPORT=RAM:0x8420000:0x1000")) && IsListEmpty(&KdProviders));
    HOST_CHECK(Memory[GUARD] == 0xA5);

    Mapped = TRUE;
    HOST_CHECK(!NT_SUCCESS(Start("DEBUG DEBUGPORT=RAM:0x8420000")));
    HOST_CHECK(!NT_SUCCESS(Start("DEBUG DEBUGPORT=RAM:0x8420010:0x1000")));
    HOST_CHECK(!NT_SUCCESS(Start("DEBUG DEBUGPORT=RAM:0xFFFFF000:0x2000")));
    HOST_CHECK(IsListEmpty(&KdProviders) && Memory[GUARD] == 0xA5);

    HOST_CHECK(NT_SUCCESS(Start("DEBUG DEBUGPORT=RAM:0x8420000:0x1000 DEBUGPORT=SCREEN SYNCLOG KDREBOOT=60")));
    HOST_CHECK(KdpRamLogAddress == 0x8420000 && KdpRamLogSize == 0x1000 && KdpDebugMode.Screen && KdpRebootSeconds == 60);
    HOST_CHECK(!IsListEmpty(&KdProviders));
    HOST_CHECK(ReadBack(Text) == 0);

    /* Every length and every place of the wrap, read back after each print */
    for (Step = 0; Total < 2 * LOG_SIZE; Step++)
    {
        Length = 1 + Step % 97;
        for (i = 0; i < Length; i++)
            Expected[Total + i] = (UCHAR)(' ' + (Total + i) % 89);
        KdpProvidersPrint((PCCH)Expected + Total, Length);
        Total += Length;
        Size = ReadBack(Text);
        HOST_CHECK(Size == min(Total, Capacity));
        HOST_CHECK(!memcmp(Text, Expected + Total - Size, Size));
    }

    /* One print larger than the area leaves its end */
    for (i = 0; i < sizeof(Expected); i++)
        Expected[i] = (UCHAR)(i * 7);
    KdpProvidersPrint((PCCH)Expected, sizeof(Expected));
    HOST_CHECK(ReadBack(Text) == Capacity);
    HOST_CHECK(!memcmp(Text, Expected + sizeof(Expected) - Capacity, Capacity));

    for (i = 0; i < GUARD; i++)
        HOST_CHECK(Memory[i] == 0xA5 && Memory[GUARD + LOG_SIZE + i] == 0xA5);
    return HOST_CHECK_DONE();
}
