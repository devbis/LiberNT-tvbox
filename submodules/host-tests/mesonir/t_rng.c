/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The random number generator of the SC2 is asked for each word and never waited for without a limit
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <hostrt.h>

static ULONG Registers[3], StartReads, BusyReads, Requests, Stalled;

static ULONG HostRead(PULONG Register)
{
    if (Register == &Registers[2])
        HOST_CHECK_MSG(StartReads == 0 && BusyReads == 0, "reads a word that is not ready");
    if (Register != &Registers[0] || Requests == 0)
        return *Register;
    if (StartReads != 0)
        return StartReads-- , 0x80000001;
    if (BusyReads != 0)
        return BusyReads--, 1;
    return 0;
}

static VOID HostWrite(PULONG Register, ULONG Value)
{
    HOST_CHECK(Register == &Registers[0] && Value == 0x80000000);
    Requests++;
}

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#undef KeStallExecutionProcessor
#define READ_REGISTER_ULONG(Register) HostRead(Register)
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)
#define KeStallExecutionProcessor(Time) (Stalled += (Time))

#include "drivers/crypto/mesonrng/mesonrng.c"

int
main(void)
{
    MESONRNG_EXTENSION Extension = { 0 };
    ULONG Word;

    Extension.Register = Registers;
    Registers[0] = 0x12345678;
    HOST_CHECK(MesonRngReadWord(&Extension, &Word) && Word == 0x12345678 && Requests == 0);

    Extension.S4 = TRUE;
    Registers[0] = 0;
    Registers[2] = 0xcafef00d;
    StartReads = 3;
    BusyReads = 5;
    HOST_CHECK(MesonRngReadWord(&Extension, &Word) && Word == 0xcafef00d && Requests == 1);

    Requests = 0;
    StartReads = MAXULONG;
    HOST_CHECK_MSG(!MesonRngReadWord(&Extension, &Word) && Stalled < 1000, "gives up on a generator that hangs");
    return HOST_CHECK_DONE();
}
