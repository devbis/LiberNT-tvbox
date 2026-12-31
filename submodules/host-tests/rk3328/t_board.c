/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The device tree of the RK3318 box fits the video decoder driver and lets U-Boot store the Ethernet address
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <stdio.h>
#include <hostrt.h>
#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "rkvdec_registers.h"

static ULONG64 Tree[32768];

int main(void)
{
    FDT Fdt;
    ULONG Node, Parent, Length;
    ULONG64 Address, Size;
    const CHAR *Text;
    FILE *File = fopen(RK3318_DTB, "rb");
    size_t Bytes;

    HOST_CHECK(File != NULL);
    if (File == NULL)
        return HOST_CHECK_DONE();
    Bytes = fread(Tree, 1, sizeof(Tree), File);
    fclose(File);
    HOST_CHECK(Bytes < sizeof(Tree) && FdtOpen(Tree, (ULONG)Bytes, &Fdt));

    HOST_CHECK(FdtFindNode(&Fdt, "/video-codec@ff360000", &Node, &Parent));
    HOST_CHECK(FdtReadReg(&Fdt, Node, Parent, 0, &Address, &Size));
    HOST_CHECK_MSG(Size >= VDEC_SIZE, "the decoder has 0x%llx bytes of registers", (unsigned long long)Size);
    HOST_CHECK(REG_PREF_LUMA + sizeof(ULONG) <= VDEC_SIZE && REG_PREF_CHR + sizeof(ULONG) <= VDEC_SIZE);

    HOST_CHECK(FdtFindNode(&Fdt, "/aliases", &Node, NULL));
    Text = FdtGetProperty(&Fdt, Node, "ethernet0", &Length);
    HOST_CHECK_MSG(Text != NULL, "U-Boot finds the Ethernet node by its alias");
    if (Text != NULL)
    {
        HOST_CHECK(strcmp(Text, "/ethernet@ff550000") == 0);
        HOST_CHECK(FdtFindNode(&Fdt, Text, &Node, NULL));
        Text = FdtGetProperty(&Fdt, Node, "status", &Length);
        HOST_CHECK(Text != NULL && FdtStringListContains(Text, Length, "okay"));
    }
    return HOST_CHECK_DONE();
}
