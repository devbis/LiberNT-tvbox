/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The infrared receiver of each Amlogic board gets its own pin and clock
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <ntifs.h>
#include <stdio.h>
#include <stdlib.h>
#include <hostrt.h>

static ULONG64 Base[4];
static PUCHAR Mapped[4];
static ULONG Size[4], Maps, Writes;
static ULONG64 WrittenAt[4];
static ULONG WrittenValue[4];

static VOID HostWrite(PULONG Register, ULONG Value)
{
    ULONG Index;

    for (Index = 0; Index < Maps; ++Index)
        if (Mapped[Index] != NULL && (PUCHAR)Register >= Mapped[Index] && (PUCHAR)Register < Mapped[Index] + Size[Index])
            break;
    HOST_CHECK(Index < Maps && Writes < RTL_NUMBER_OF(WrittenAt));
    WrittenAt[Writes] = Base[Index] + ((PUCHAR)Register - Mapped[Index]);
    WrittenValue[Writes++] = Value;
}

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG(Register) 0x00a00001
#define WRITE_REGISTER_ULONG(Register, Value) HostWrite(Register, Value)

#include "sdk/lib/drivers/fdtdrv/fdtnode.c"
#include "sdk/lib/drivers/mesonsc2/mesonsc2.c"
#include "drivers/input/mesonir/mesonir.c"

static UCHAR Blob[131072];
static PCSTR File, Path;

ULONG64 NTAPI MesonSc2SecureCall(ULONG Function, ULONG Argument0, ULONG Argument1, ULONG Argument2, ULONG Argument3)
{
    HOST_CHECK_MSG(FALSE, "the receiver needs no secure call");
    return 0;
}

static PVOID HostMap(ULONG64 Physical, ULONG Length)
{
    HOST_CHECK(Maps < RTL_NUMBER_OF(Base));
    Base[Maps] = Physical;
    Size[Maps] = Length;
    return Mapped[Maps++] = calloc(1, Length);
}

static VOID HostUnmap(PVOID Address, ULONG Length)
{
    ULONG Index;

    for (Index = 0; Index < Maps && Mapped[Index] != Address; ++Index)
        ;
    HOST_CHECK(Index < Maps && Size[Index] == Length);
    Mapped[Index] = NULL;
    free(Address);
}

static const FDT_DRIVER_IO HostIo = { .Map = HostMap, .Unmap = HostUnmap };

PCFDT_DRIVER_IO NTAPI FdtDriverGetSystemIo(VOID) { return &HostIo; }

NTSTATUS NTAPI FdtDriverOpen(PDEVICE_OBJECT Device, PFDT_DRIVER_TREE Tree)
{
    FILE *Stream = fopen(File, "rb");
    ULONG Length;

    HOST_CHECK_MSG(Stream != NULL, "cannot open %s", File);
    Length = (ULONG)fread(Blob, 1, sizeof(Blob), Stream);
    fclose(Stream);
    RtlZeroMemory(Tree, sizeof(*Tree));
    Tree->Blob = Blob;
    Tree->Io = &HostIo;
    HOST_CHECK(FdtOpen(Blob, Length, &Tree->Fdt));
    HOST_CHECK_MSG(FdtFindNode(&Tree->Fdt, Path, &Tree->Node, NULL), "no %s", Path);
    return STATUS_SUCCESS;
}

VOID NTAPI FdtDriverClose(PFDT_DRIVER_TREE Tree) { }

static VOID Select(PCSTR Tree, PCSTR Node)
{
    static MESONIR_EXTENSION Extension;

    File = Tree;
    Path = Node;
    Maps = Writes = 0;
    HOST_CHECK(MesonIrSelectPin(&Extension) == STATUS_SUCCESS);
}

int
main(void)
{
    Select(VONTAR_X3_DTB, "/soc/bus@ff800000/ir@8000");
    HOST_CHECK(Writes == 1 && WrittenAt[0] == 0xff800014 && WrittenValue[0] == 0x00100001);

    Select(VONTAR_X4_DTB, "/soc/ir@fe084040");
    HOST_CHECK(Writes == 2);
    HOST_CHECK_MSG(WrittenAt[0] == 0xfe000044 && WrittenValue[0] == 0x80a00001, "clock 0x%llx", (unsigned long long)WrittenAt[0]);
    HOST_CHECK_MSG(WrittenAt[1] == 0xfe004040 && WrittenValue[1] == 0x00100001, "pin 0x%llx", (unsigned long long)WrittenAt[1]);
    return HOST_CHECK_DONE();
}
