/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The canvas entry of the boot loader is saved from the read registers
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <hostrt.h>

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) (*(Register))
#define WRITE_REGISTER_ULONG(Register, Value) (*(Register) = (Value))

typedef struct _MSM1_CONTEXT
{
    PUCHAR Canvas;
    ULONG CanvasId;
    ULONG SavedCanvasLow;
    ULONG SavedCanvasHigh;
} MSM1_CONTEXT, *PMSM1_CONTEXT;

#include "canvas_registers.h"
#include "canvas_read.h"

int main(void)
{
    ULONG Registers[5] = { 0x11111111, 0x22222222, 0, 0x33333333, 0x44444444 };
    MSM1_CONTEXT Context = { (PUCHAR)Registers, 0x40 };

    Msm1ReadCanvas(&Context);
    HOST_CHECK_MSG(Registers[2] == 0x140, "asked for %08x", Registers[2]);
    HOST_CHECK_MSG(Context.SavedCanvasLow == 0x33333333 && Context.SavedCanvasHigh == 0x44444444,
                   "saved %08x %08x, the last values written", Context.SavedCanvasLow, Context.SavedCanvasHigh);
    return HOST_CHECK_DONE();
}
