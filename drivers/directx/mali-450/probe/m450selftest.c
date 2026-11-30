/*
 * PROJECT:     LiberNT Mali-450 GPU self-test
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Runs one real GP + PP job (a 64x64 clear, command streams from Mesa's lima packers) through the
 *              miniport's own hardware layer (mali450_hw.c, mali450_pgt.c) and checks the framebuffer in memory.
 *              Logs only; DriverEntry returns failure so nothing stays loaded.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include "../mali450_hw.h"
#include "../mali450_pgt.h"

#define NDEBUG
#include <debug.h>

NTSYSAPI NTSTATUS NTAPI ZwFlushBuffersFile(_In_ HANDLE FileHandle, _Out_ PIO_STATUS_BLOCK IoStatusBlock);

#include "selftest_data.h"

#define GPU_PHYS_BASE   0xFF300000ULL
#define GPU_REG_LENGTH  0x30000UL

typedef struct _ST_BUF
{
    PVOID Va;
    PHYSICAL_ADDRESS Pa;
    SIZE_T Size;
} ST_BUF;

static BOOLEAN
StAlloc(ST_BUF *B, SIZE_T Size)
{
    PHYSICAL_ADDRESS Low, High, Skip;

    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFULL;
    Skip.QuadPart = 0;
    B->Size = Size;
    B->Va = MmAllocateContiguousMemorySpecifyCache(Size, Low, High, Skip, MmNonCached);
    if (B->Va == NULL)
        return FALSE;
    RtlZeroMemory(B->Va, Size);
    B->Pa = MmGetPhysicalAddress(B->Va);
    return TRUE;
}

static VOID
StFree(ST_BUF *B)
{
    if (B->Va != NULL)
        MmFreeContiguousMemorySpecifyCache(B->Va, B->Size, MmNonCached);
    B->Va = NULL;
}

static VOID
StDelayMs(ULONG Ms)
{
    LARGE_INTEGER T;

    T.QuadPart = -10000LL * Ms;
    KeDelayExecutionThread(KernelMode, FALSE, &T);
}


/* Progress log on disk, flushed after every line, so it survives a hang of the whole system. */
static VOID
StLog(_In_z_ const char *Format, ...)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\SystemRoot\\m450test.log");
    OBJECT_ATTRIBUTES Attr;
    IO_STATUS_BLOCK Iosb;
    HANDLE File;
    CHAR Line[240];
    va_list Args;
    NTSTATUS Status;
    size_t Length;

    va_start(Args, Format);
    Status = RtlStringCbVPrintfA(Line, sizeof(Line) - 2, Format, Args);
    va_end(Args);
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
        return;
    Length = strlen(Line);
    Line[Length++] = '\r';
    Line[Length++] = '\n';
    DbgPrint("M450TEST: %s", Line);

    InitializeObjectAttributes(&Attr, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&File, FILE_APPEND_DATA | SYNCHRONIZE, &Attr, &Iosb, NULL, FILE_ATTRIBUTE_NORMAL, 0,
                          FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(Status))
        return;
    ZwWriteFile(File, NULL, NULL, NULL, &Iosb, Line, (ULONG)Length, NULL, NULL);
    ZwFlushBuffersFile(File, &Iosb);
    ZwClose(File);
}

static ULONG
StReadStage(_In_ PUNICODE_STRING RegistryPath)
{
    OBJECT_ATTRIBUTES Attr;
    UNICODE_STRING Value = RTL_CONSTANT_STRING(L"Stage");
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PVOID)Buffer;
    ULONG Length, Result = 1;
    HANDLE Key;

    InitializeObjectAttributes(&Attr, RegistryPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&Key, KEY_READ, &Attr)))
    {
        if (NT_SUCCESS(ZwQueryValueKey(Key, &Value, KeyValuePartialInformation, Info, sizeof(Buffer), &Length)) &&
            Info->Type == REG_DWORD && Info->DataLength == sizeof(ULONG))
        {
            Result = *(PULONG)Info->Data;
        }
        ZwClose(Key);
    }
    return Result;
}

/* Poll until the job finishes or 2 s pass. Returns 0 ok, 1 failed, 2 timeout. */
static ULONG
StWaitJob(PM450_HW Hw, const char *Name)
{
    M450_EVENTS Acc, Taken;
    ULONG Tick, Index;
    BOOLEAN Failed;

    RtlZeroMemory(&Acc, sizeof(Acc));
    for (Tick = 0; Tick < 400; Tick++)
    {
        M450HwPollRaw(Hw);
        M450HwTakeEvents(Hw, &Taken);
        Acc.Gp |= Taken.Gp;
        Acc.GpMmu |= Taken.GpMmu;
        for (Index = 0; Index < M450_MAX_PP; Index++)
        {
            Acc.Pp[Index] |= Taken.Pp[Index];
            Acc.PpMmu[Index] |= Taken.PpMmu[Index];
        }
        if (M450HwJobFinished(Hw, &Acc, &Failed))
        {
            StLog("%s finished after %lu ms: gp %08lx gpmmu %08lx pp0 %08lx ppmmu0 %08lx %s\n",
                    Name, Tick * 5, Acc.Gp, Acc.GpMmu, Acc.Pp[0], Acc.PpMmu[0], Failed ? "FAILED" : "ok");
            return Failed ? 1 : 0;
        }
        StDelayMs(5);
    }
    StLog("%s TIMEOUT: gp %08lx gpmmu %08lx pp0 %08lx ppmmu0 %08lx\n",
            Name, Acc.Gp, Acc.GpMmu, Acc.Pp[0], Acc.PpMmu[0]);
    return 2;
}

NTSTATUS
NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    ST_BUF PlbStream = {0}, Plb = {0}, Heap = {0}, PlbuCmd = {0}, PpStream = {0}, Rsw = {0}, Fb = {0};
    M450_HW Hw;
    M450_PGT Pgt;
    M450_JOB Job;
    PHYSICAL_ADDRESS Base;
    NTSTATUS Status;
    BOOLEAN HwStarted = FALSE, PgtOk = FALSE;
    ULONG Index, X, Y, W, Match = 0, Pristine = 0, First;
    PULONG P;
    ULONG R;
    ULONG Stage;

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);

    Stage = StReadStage(RegistryPath);
    StLog("start, stage %lu", Stage);
    if (!StAlloc(&PlbStream, 0x1000) || !StAlloc(&Plb, 0x2000) || !StAlloc(&Heap, HEAP_SIZE) ||
        !StAlloc(&PlbuCmd, 0x1000) || !StAlloc(&PpStream, 0x1000) || !StAlloc(&Rsw, 0x1000) ||
        !StAlloc(&Fb, 0x4000))
    {
        StLog("out of contiguous memory\n");
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    StLog("buffers: plbstream %I64x plb %I64x heap %I64x cmd %I64x ppstream %I64x rsw %I64x fb %I64x\n",
            PlbStream.Pa.QuadPart, Plb.Pa.QuadPart, Heap.Pa.QuadPart, PlbuCmd.Pa.QuadPart, PpStream.Pa.QuadPart,
            Rsw.Pa.QuadPart, Fb.Pa.QuadPart);

    /* GPU page table: every buffer at its fixed virtual address */
    Status = M450PgtInitialize(&Pgt, M450_PGT_POOL_PAGES);
    if (!NT_SUCCESS(Status))
        goto Done;
    PgtOk = TRUE;
    Status = M450PgtMap(&Pgt, VA_PLB_STREAM, (ULONGLONG)PlbStream.Pa.QuadPart, 0x1000, M450_MAP_ALL);
    if (NT_SUCCESS(Status))
        Status = M450PgtMap(&Pgt, VA_PLB, (ULONGLONG)Plb.Pa.QuadPart, 0x2000, M450_MAP_ALL);
    if (NT_SUCCESS(Status))
        Status = M450PgtMap(&Pgt, VA_HEAP, (ULONGLONG)Heap.Pa.QuadPart, HEAP_SIZE, M450_MAP_ALL);
    if (NT_SUCCESS(Status))
        Status = M450PgtMap(&Pgt, VA_PLBU_CMD, (ULONGLONG)PlbuCmd.Pa.QuadPart, 0x1000, M450_MAP_ALL);
    if (NT_SUCCESS(Status))
        Status = M450PgtMap(&Pgt, VA_PP_STREAM, (ULONGLONG)PpStream.Pa.QuadPart, 0x1000, M450_MAP_ALL);
    if (NT_SUCCESS(Status))
        Status = M450PgtMap(&Pgt, VA_RSW, (ULONGLONG)Rsw.Pa.QuadPart, 0x1000, M450_MAP_ALL);
    if (NT_SUCCESS(Status))
        Status = M450PgtMap(&Pgt, VA_FB, (ULONGLONG)Fb.Pa.QuadPart, 0x4000, M450_MAP_ALL);
    if (!NT_SUCCESS(Status))
    {
        StLog("page table build failed 0x%08lx\n", Status);
        goto Done;
    }

    /* Memory contents */
    P = PlbStream.Va;
    for (Index = 0; Index < SELFTEST_TILED_W * SELFTEST_TILED_H; Index++)
        P[Index] = VA_PLB + Index * PLB_BLK_SIZE;
    RtlCopyMemory(PlbuCmd.Va, SelfTestPlbuCmd, sizeof(SelfTestPlbuCmd));
    P = PpStream.Va;
    Index = 0;
    for (Y = 0; Y < SELFTEST_TILED_H; Y++)
    {
        for (X = 0; X < SELFTEST_TILED_W; X++)
        {
            ULONG PlbVa = VA_PLB + (Y * SELFTEST_TILED_W + X) * PLB_BLK_SIZE;

            P[Index++] = 0;
            P[Index++] = 0xB8000000u | X | (Y << 8);
            P[Index++] = 0xE0000002u | ((PlbVa >> 3) & ~0xE0000003u);
            P[Index++] = 0xB0000000u;
        }
    }
    P[Index++] = 0;
    P[Index++] = 0xBC000000u;
    P[Index++] = 0;
    P[Index++] = 0;
    P = Fb.Va;
    for (Index = 0; Index < 0x4000 / 4; Index++)
        P[Index] = 0xDEADBEEFu;
    KeMemoryBarrier();

    Base.QuadPart = GPU_PHYS_BASE;
    StLog("calling M450HwStart");
    Status = M450HwStart(&Hw, Base, GPU_REG_LENGTH, 2);
    StLog("M450HwStart 0x%08lx (GP %08lx PP %08lx L2 %08lx x%lu)\n", Status, Hw.GpVersion, Hw.PpVersion,
            Hw.L2Size, Hw.PpCount);
    if (!NT_SUCCESS(Status))
        goto Done;
    HwStarted = TRUE;
    if (Stage < 2)
    {
        StLog("stage 1 only: stopping after start/reset");
        Status = STATUS_CANCELLED;
        goto Done;
    }

    /* GP job: PLBU only */
    RtlZeroMemory(&Job, sizeof(Job));
    Job.Kind = M450_KIND_GP;
    Job.Flags = M450_GP_FLAG_PLBU;
    RtlCopyMemory(Job.GpFrame, SelfTestGpFrame, sizeof(SelfTestGpFrame));
    StLog("starting GP job");
    Status = M450HwStartJob(&Hw, &Job, M450PgtRootPhysical(&Pgt));
    StLog("GP start 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        goto Done;
    R = StWaitJob(&Hw, "GP");
    M450HwFinishJob(&Hw);
    P = Plb.Va;
    StLog("plb block0 %08lx %08lx %08lx %08lx  block1 %08lx %08lx\n", P[0], P[1], P[2], P[3],
            P[PLB_BLK_SIZE / 4], P[PLB_BLK_SIZE / 4 + 1]);
    if (R != 0)
    {
        Status = STATUS_UNSUCCESSFUL;
        goto Done;
    }

    if (Stage < 3)
    {
        StLog("stage 2 only: stopping after the GP job");
        Status = STATUS_CANCELLED;
        goto Done;
    }

    /* PP job: one core renders the 4x4 tiles */
    RtlZeroMemory(&Job, sizeof(Job));
    Job.Kind = M450_KIND_PP;
    Job.PpCount = 1;
    RtlCopyMemory(Job.PpFrame, SelfTestPpFrame, sizeof(SelfTestPpFrame));
    RtlCopyMemory(Job.PpWb[0], SelfTestPpWb0, sizeof(SelfTestPpWb0));
    Job.PpPlbuArray[0] = VA_PP_STREAM;
    Job.PpStack[0] = 0;
    StLog("starting PP job");
    Status = M450HwStartJob(&Hw, &Job, M450PgtRootPhysical(&Pgt));
    StLog("PP start 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        goto Done;
    R = StWaitJob(&Hw, "PP");
    M450HwFinishJob(&Hw);

    /* Result: stride is align(W,16)*4 = 256 bytes = 64 pixels per row */
    P = Fb.Va;
    W = SELFTEST_W;
    First = P[0];
    for (Y = 0; Y < SELFTEST_H; Y++)
    {
        for (X = 0; X < W; X++)
        {
            ULONG V = P[Y * W + X];

            if (V == First)
                Match++;
            if (V == 0xDEADBEEFu)
                Pristine++;
        }
    }
    StLog("fb[0] %08lx fb[1] %08lx fb[63] %08lx fb[4095] %08lx; %lu of %u pixels equal fb[0], %lu untouched\n",
            P[0], P[1], P[63], P[4095], Match, SELFTEST_W * SELFTEST_H, Pristine);
    StLog("expected clear colour R=33 G=99 B=cc A=ff -> %s\n",
            (R == 0 && Match == SELFTEST_W * SELFTEST_H && (First == 0xFFCC9933u || First == 0xFF3399CCu)) ? "PASS"
                                                                                                          : "FAIL");
    Status = STATUS_CANCELLED;

Done:
    if (HwStarted)
        M450HwStop(&Hw);
    if (PgtOk)
        M450PgtDestroy(&Pgt);
    StFree(&PlbStream);
    StFree(&Plb);
    StFree(&Heap);
    StFree(&PlbuCmd);
    StFree(&PpStream);
    StFree(&Rsw);
    StFree(&Fb);
    StLog("done\n");
    return NT_SUCCESS(Status) ? STATUS_CANCELLED : Status;
}
