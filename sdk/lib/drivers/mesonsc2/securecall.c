/*
 * PROJECT:     LiberNT Amlogic SC2 support library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Calls into the secure monitor
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntddk.h>
#include <libernt/drivers/mesonsc2.h>

ULONG64
NTAPI
MesonSc2SecureCall(
    _In_ ULONG Function,
    _In_ ULONG Argument0,
    _In_ ULONG Argument1,
    _In_ ULONG Argument2,
    _In_ ULONG Argument3)
{
    register ULONG64 X0 __asm__("x0") = Function;
    register ULONG64 X1 __asm__("x1") = Argument0;
    register ULONG64 X2 __asm__("x2") = Argument1;
    register ULONG64 X3 __asm__("x3") = Argument2;
    register ULONG64 X4 __asm__("x4") = Argument3;
    register ULONG64 X5 __asm__("x5") = 0;

    __asm__ __volatile__(
        "smc #0"
        : "+r"(X0), "+r"(X1), "+r"(X2), "+r"(X3), "+r"(X4), "+r"(X5)
        :
        : "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return X0;
}
