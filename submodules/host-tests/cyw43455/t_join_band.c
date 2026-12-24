/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A dual-band network is joined at 5 GHz unless its 5 GHz signal is too weak to use
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "cyw43455.h"
#undef DPRINT1
#define DPRINT1(...) ((void)0)
#include "join_select.h"
#include <hostrt.h>

static CYW_ADAPTER Adapter;
static const UCHAR Ssid[] = "net";

static VOID AddBss(ULONG Channel, LONG Rssi, UCHAR LastByte)
{
    PCYW_BSS Bss = &Adapter.Bss[Adapter.BssCount++];

    RtlZeroMemory(Bss, sizeof(*Bss));
    RtlCopyMemory(Bss->Ssid, Ssid, sizeof(Ssid) - 1);
    Bss->SsidLength = sizeof(Ssid) - 1;
    Bss->ChannelNumber = Channel;
    Bss->Rssi = Rssi;
    Bss->Bssid[5] = LastByte;
}

static ULONG Join(LONG Rssi2G, LONG Rssi5G, BOOLEAN FiveFirst, PUCHAR Bssid)
{
    USHORT Chanspec;

    Adapter.BssCount = 0;
    if (FiveFirst)
        AddBss(36, Rssi5G, 2);
    AddBss(3, Rssi2G, 1);
    if (!FiveFirst)
        AddBss(36, Rssi5G, 2);
    Chanspec = CywSelectJoinChanspecLocked(&Adapter, Ssid, sizeof(Ssid) - 1, Bssid, Bssid != NULL);
    HOST_CHECK_MSG(Chanspec == 0xD024 || Chanspec == 0x1003, "chanspec %04x", Chanspec);
    return Chanspec & 0xFF;
}

int main(void)
{
    UCHAR Bssid[CYW_ADDRESS_LENGTH] = { 0, 0, 0, 0, 0, 1 };
    ULONG Order;

    Adapter.ChipId = 0x4339;
    for (Order = 0; Order < 2; Order++)
    {
        HOST_CHECK_MSG(Join(-40, -60, (BOOLEAN)Order, NULL) == 36, "a strong 5 GHz signal lost to a stronger 2.4 GHz one");
        HOST_CHECK_MSG(Join(-75, -76, (BOOLEAN)Order, NULL) == 36, "-76 dBm at 5 GHz lost to -75 dBm at 2.4 GHz");
        HOST_CHECK_MSG(Join(-75, -80, (BOOLEAN)Order, NULL) == 36, "-80 dBm at 5 GHz lost to -75 dBm at 2.4 GHz");
        HOST_CHECK_MSG(Join(-75, -81, (BOOLEAN)Order, NULL) == 3, "-81 dBm at 5 GHz won over -75 dBm at 2.4 GHz");
        HOST_CHECK_MSG(Join(-90, -85, (BOOLEAN)Order, NULL) == 36, "both weak: the stronger 5 GHz signal lost");
        HOST_CHECK_MSG(Join(-75, -60, (BOOLEAN)Order, Bssid) == 3, "the requested access point was not used");
    }
    return HOST_CHECK_DONE();
}
