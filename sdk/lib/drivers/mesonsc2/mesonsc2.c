/*
 * PROJECT:     LiberNT Amlogic SC2 support library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Clocks, resets and power domains of the Amlogic SC2 (S905X4)
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#ifndef UNIT_TEST
#include <ntddk.h>
#endif
#include <libernt/drivers/mesonsc2.h>

#define SC2_CLOCK_GATES0        0x044
#define SC2_CLOCK_GATES1        0x048
#define SC2_CLOCK_GATES2        0x04C
#define SC2_CLOCK_SENSOR        0x158
#define SC2_SENSOR_DIVIDER      (24000000 / 500000 - 1)
#define SC2_DIVIDER_MASK        0xFFUL

#define SC2_RESET_LEVEL         0x040
#define SC2_RESET_COUNT         (6 * 32)

#define SC2_SMC_POWER_SET       0x82000093UL
#define SC2_SMC_POWER_IS_OFF    0x82000095UL
#define SC2_POWER_ON            1
#define SC2_POWER_DOMAIN_COUNT  11

typedef struct _SC2_CLOCK_GATE
{
    USHORT Clock;
    USHORT Offset;
    UCHAR Bit;
    UCHAR Divider;
} SC2_CLOCK_GATE;

static const SC2_CLOCK_GATE Sc2ClockGates[] =
{
    { 0x08C, SC2_CLOCK_SENSOR, 8, SC2_SENSOR_DIVIDER },
    { 0x10C, SC2_CLOCK_GATES0, 4 },
    { 0x111, SC2_CLOCK_GATES0, 24 },
    { 0x112, SC2_CLOCK_GATES0, 25 },
    { 0x113, SC2_CLOCK_GATES0, 26 },
    { 0x118, SC2_CLOCK_GATES0, 31 },
    { 0x119, SC2_CLOCK_GATES1, 0 },
    { 0x11A, SC2_CLOCK_GATES1, 3 },
    { 0x11F, SC2_CLOCK_GATES1, 9 },
    { 0x127, SC2_CLOCK_GATES1, 26 },
    { 0x12F, SC2_CLOCK_GATES2, 4 },
};

static
NTSTATUS
Sc2ReadSpecifier(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_z_ PCSTR Property,
    _In_z_ PCSTR Compatible,
    _In_ ULONG Index,
    _Out_ PULONG Provider,
    _Out_ PULONG Id)
{
    const UCHAR *Cells;
    const VOID *List;
    ULONG Length;

    Cells = FdtGetProperty(&Tree->Fdt, Node, Property, &Length);
    if (Cells == NULL || Index >= Length / (2 * sizeof(ULONG)))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Cells += Index * 2 * sizeof(ULONG);
    *Provider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Cells));
    *Id = FdtReadBigEndian32(Cells + sizeof(ULONG));
    if (*Provider == FDT_NO_NODE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    List = FdtGetProperty(&Tree->Fdt, *Provider, "compatible", &Length);
    if (List == NULL || !FdtStringListContains(List, Length, Compatible))
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

/* FIXME: drivers share these registers without a common lock, so two that start at once can undo each other */
static
NTSTATUS
Sc2WriteBit(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Provider,
    _In_ ULONG Offset,
    _In_ ULONG Bit,
    _In_ ULONG Divider,
    _In_ BOOLEAN KeepOthers)
{
    PUCHAR Registers;
    PULONG Register;
    ULONG Size, Value;

    ASSERT(Bit < 32);
    ASSERT(Divider <= SC2_DIVIDER_MASK);
    ASSERT((Offset & 3) == 0);

    Registers = FdtDriverMapReg(Tree, Provider, 0, NULL, &Size);
    if (Registers == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (Size < sizeof(ULONG) || Offset > Size - sizeof(ULONG))
    {
        Tree->Io->Unmap(Registers, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Register = (PULONG)(Registers + Offset);
    Value = KeepOthers ? READ_REGISTER_ULONG(Register) : 0;
    if (Divider != 0)
        Value = (Value & ~SC2_DIVIDER_MASK) | Divider;
    WRITE_REGISTER_ULONG(Register, Value | (1UL << Bit));
    Tree->Io->Unmap(Registers, Size);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MesonSc2EnableClock(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index)
{
    ULONG Provider, Clock, Gate;
    NTSTATUS Status;

    Status = Sc2ReadSpecifier(Tree, Node, "clocks", "amlogic,sc2-clkc", Index, &Provider, &Clock);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Gate = 0; Gate < RTL_NUMBER_OF(Sc2ClockGates); ++Gate)
    {
        if (Sc2ClockGates[Gate].Clock == Clock)
        {
            return Sc2WriteBit(Tree, Provider, Sc2ClockGates[Gate].Offset, Sc2ClockGates[Gate].Bit,
                               Sc2ClockGates[Gate].Divider, TRUE);
        }
    }
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
MesonSc2ReleaseReset(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index)
{
    ULONG Provider, Reset;
    NTSTATUS Status;

    Status = Sc2ReadSpecifier(Tree, Node, "resets", "amlogic,meson-sc2-reset", Index, &Provider, &Reset);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Reset >= SC2_RESET_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return Sc2WriteBit(Tree, Provider, SC2_RESET_LEVEL + Reset / 32 * sizeof(ULONG), Reset % 32, 0, TRUE);
}

NTSTATUS
NTAPI
MesonSc2PulseReset(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index)
{
    ULONG Provider, Reset;
    NTSTATUS Status;

    Status = Sc2ReadSpecifier(Tree, Node, "resets", "amlogic,meson-sc2-reset", Index, &Provider, &Reset);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Reset >= SC2_RESET_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return Sc2WriteBit(Tree, Provider, Reset / 32 * sizeof(ULONG), Reset % 32, 0, FALSE);
}

NTSTATUS
NTAPI
MesonSc2PowerOn(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG Index)
{
    ULONG Provider, Domain;
    NTSTATUS Status;

    Status = Sc2ReadSpecifier(Tree, Node, "power-domains", "amlogic,sc2-power-domain", Index, &Provider, &Domain);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Domain >= SC2_POWER_DOMAIN_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if ((LONG)MesonSc2SecureCall(SC2_SMC_POWER_IS_OFF, Domain, 0, 0, 0) == 0)
        return STATUS_SUCCESS;
    (VOID)MesonSc2SecureCall(SC2_SMC_POWER_SET, Domain, SC2_POWER_ON, 0, 0);
    if ((LONG)MesonSc2SecureCall(SC2_SMC_POWER_IS_OFF, Domain, 0, 0, 0) != 0)
    {
        FdtDriverPrint(Tree, "mesonsc2: power domain %lu stays off\n", Domain);
        return STATUS_DEVICE_POWER_FAILURE;
    }
    return STATUS_SUCCESS;
}
