/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel driver for the RK3328 RKVDEC block (H.264 / HEVC / VP9 decode): buffer allocation, register
 *              image submission with address validation, completion wait, reset. Codec bitstream work (parameter
 *              sets, tables, reference lists) is done in user mode.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * Register layout and the start sequence follow the public Linux rkvdec driver (reg image written from offset 0,
 * luma/chroma prefetch cache commands, then the interrupt/enable register).
 */

#define RKVDEC_KERNEL
#include <ntddk.h>
#include <ntstrsafe.h>
#include <libernt/drivers/fdtdrv.h>
#include "rkvdec_abi.h"

#define NDEBUG
#include <debug.h>

#define VDEC_SIZE       0x500UL

#define REG_INTERRUPT   0x004UL
#define REG_PREF_LUMA   0x410UL
#define REG_PREF_CHR    0x450UL
#define REG_QOS_CTRL    0x18CUL

#define TAG_RKVDEC      'cDVR'
#define MAX_ALLOC_BYTES (64UL * 1024 * 1024)

typedef struct _RKVDEC_BUFFER
{
    LIST_ENTRY Link;
    ULONG Id;
    PVOID Kva;
    ULONG Size;
    PHYSICAL_ADDRESS Phys;
    PMDL Mdl;
    PVOID UserVa;
    PEPROCESS Owner;
    BOOLEAN Cached;
} RKVDEC_BUFFER, *PRKVDEC_BUFFER;

typedef struct _RKVDEC_FILE
{
    LIST_ENTRY Buffers;
    FAST_MUTEX Lock;
    ULONG NextId;
} RKVDEC_FILE, *PRKVDEC_FILE;

static PDEVICE_OBJECT g_Device;
static PDEVICE_OBJECT g_Lower;
static PDEVICE_OBJECT g_Pdo;
static PUCHAR g_Regs;
static ULONG g_RegsSize;
static PCFDT_DRIVER_IO g_Io;
static KMUTEX g_DecodeMutex;
static volatile LONG g_DecodeCount, g_ErrorCount;

static ULONG
Rd(ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(g_Regs + Off));
}

static VOID
Wr(ULONG Off, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(g_Regs + Off), Value);
}

/* Data cache maintenance by physical-tagged lines; any VA of the page works on this core. */
static VOID
CacheOp(PVOID Address, SIZE_T Length, BOOLEAN Invalidate)
{
#if defined(_M_ARM64)
    ULONG_PTR P = (ULONG_PTR)Address & ~(ULONG_PTR)63;
    ULONG_PTR End = (ULONG_PTR)Address + Length;

    if (Invalidate)
    {
        for (; P < End; P += 64)
            __asm__ volatile("dc civac, %0" : : "r"(P) : "memory");
    }
    else
    {
        for (; P < End; P += 64)
            __asm__ volatile("dc cvac, %0" : : "r"(P) : "memory");
    }
    __asm__ volatile("dsb sy" : : : "memory");
#else
    UNREFERENCED_PARAMETER(Address);
    UNREFERENCED_PARAMETER(Length);
    UNREFERENCED_PARAMETER(Invalidate);
#endif
}

static VOID
FreeBuffer(PRKVDEC_BUFFER Buf)
{
    if (Buf->UserVa != NULL && Buf->Owner == PsGetCurrentProcess())
        MmUnmapLockedPages(Buf->UserVa, Buf->Mdl);
    if (Buf->Mdl != NULL)
        IoFreeMdl(Buf->Mdl);
    if (Buf->Kva != NULL)
        MmFreeContiguousMemory(Buf->Kva);
    ExFreePoolWithTag(Buf, TAG_RKVDEC);
}

static PRKVDEC_BUFFER
FindBufferLocked(PRKVDEC_FILE File, ULONG Id)
{
    PLIST_ENTRY Entry;

    for (Entry = File->Buffers.Flink; Entry != &File->Buffers; Entry = Entry->Flink)
    {
        PRKVDEC_BUFFER Buf = CONTAINING_RECORD(Entry, RKVDEC_BUFFER, Link);

        if (Buf->Id == Id)
            return Buf;
    }
    return NULL;
}

/* An address is valid if [Addr, Addr+Extra] lies inside one buffer of this handle. */
static BOOLEAN
AddressOwned(PRKVDEC_FILE File, ULONGLONG Addr, ULONGLONG Extra)
{
    PLIST_ENTRY Entry;

    for (Entry = File->Buffers.Flink; Entry != &File->Buffers; Entry = Entry->Flink)
    {
        PRKVDEC_BUFFER Buf = CONTAINING_RECORD(Entry, RKVDEC_BUFFER, Link);

        if (Addr >= (ULONGLONG)Buf->Phys.QuadPart && Addr + Extra <= (ULONGLONG)Buf->Phys.QuadPart + Buf->Size)
            return TRUE;
    }
    return FALSE;
}

static BOOLEAN
ValidateRegs(PRKVDEC_FILE File, const ULONG *Regs, ULONG Num)
{
    static const struct { ULONG Off; BOOLEAN Optional; BOOLEAN Flags; } Addr[] = {
        { RKVDEC_R_STRM_RLC_BASE, FALSE, FALSE }, { RKVDEC_R_CABACTBL_BASE, FALSE, FALSE },
        { RKVDEC_R_DECOUT_BASE, FALSE, FALSE }, { RKVDEC_R_RLCWRITE_BASE, FALSE, FALSE },
        { RKVDEC_R_PPS_BASE, FALSE, FALSE }, { RKVDEC_R_RPS_BASE, FALSE, FALSE },
        { RKVDEC_R_ERRORINFO_BASE, TRUE, FALSE }, { RKVDEC_R_COLMV_CUR_BASE, TRUE, FALSE },
        { RKVDEC_R_SCANLIST_ADDR, TRUE, FALSE }, { RKVDEC_R_SD_DECOUT_BASE, TRUE, FALSE },
    };
    ULONG I;
    ULONG Mode;
    ULONGLONG Extra;

    if (Num * 4 <= RKVDEC_R_SD_DECOUT_BASE)
        return FALSE;
    Mode = (Regs[RKVDEC_R_SYSCTRL / 4] >> 20) & 3;
    if (Mode != RKVDEC_MODE_H264 && Mode != RKVDEC_MODE_HEVC)
        return FALSE;                       /* VP9 uses a different register map: not accepted yet */

    for (I = 0; I < RTL_NUMBER_OF(Addr); I++)
    {
        ULONG V = Regs[Addr[I].Off / 4];

        if (V == 0)
        {
            if (!Addr[I].Optional)
                return FALSE;
            continue;
        }
        Extra = 0;
        /* The output frame must fit: yuv_virstride (in 16-byte units) bytes. */
        if (Addr[I].Off == RKVDEC_R_DECOUT_BASE)
            Extra = (ULONGLONG)(Regs[RKVDEC_R_YUV_VIRSTRIDE / 4] & 0x1FFFFF) * 16;
        if (Addr[I].Off == RKVDEC_R_STRM_RLC_BASE)
            Extra = Regs[RKVDEC_R_STREAM_LEN / 4];
        if (!AddressOwned(File, V, Extra))
            return FALSE;
    }
    /* 15 reference bases (low nibble = flags) and ref15. */
    for (I = 0; I < 16; I++)
    {
        ULONG Off = I < 15 ? RKVDEC_R_REF0_14_BASE + I * 4 : RKVDEC_R_REF15_BASE;
        ULONG V = Regs[Off / 4] & ~0xFUL;

        if (V == 0 || !AddressOwned(File, V, 0))
            return FALSE;
    }
    for (I = 0; I < 16; I++)
    {
        ULONG V = Regs[(RKVDEC_R_COLMV_REF_BASE + I * 4) / 4];

        if (V != 0 && !AddressOwned(File, V, 0))
            return FALSE;
    }
    return TRUE;
}

/*
 * Error recovery. Do NOT pulse the CRU resets of the block: SRST_VDEC_NIU_A/H reset the bus interface while
 * transactions may be outstanding and that freezes the whole SoC. Like the Linux driver, only disable the
 * block's interrupt and clear its status; the next decode rewrites the full register image.
 */
static VOID
HwSoftReset(VOID)
{
    Wr(REG_INTERRUPT, RKVDEC_INT_IRQ_DIS);
    KeStallExecutionProcessor(50);
    Wr(REG_INTERRUPT, 0);
}

static NTSTATUS
DoDecode(PRKVDEC_FILE File, RKVDEC_DECODE_IN *In, RKVDEC_DECODE_OUT *Out)
{
    LARGE_INTEGER Start, Now, Freq, Interval;
    ULONG I, Status = 0, Timeout;
    NTSTATUS Result = STATUS_SUCCESS;

    RtlZeroMemory(Out, sizeof(*Out));
    if (In->NumRegs == 0 || In->NumRegs > RKVDEC_REG_DWORDS)
        return STATUS_INVALID_PARAMETER;
    Timeout = In->TimeoutMs != 0 ? In->TimeoutMs : 2000;

    ExAcquireFastMutex(&File->Lock);
    if (!ValidateRegs(File, In->Regs, In->NumRegs))
    {
        ExReleaseFastMutex(&File->Lock);
        InterlockedIncrement(&g_ErrorCount);
        return STATUS_INVALID_ADDRESS;
    }
    ExReleaseFastMutex(&File->Lock);

    KeWaitForSingleObject(&g_DecodeMutex, Executive, KernelMode, FALSE, NULL);

    /* Undocumented block-gating field, as the Linux rk3328 quirk does. */
    Wr(REG_QOS_CTRL, (Rd(REG_QOS_CTRL) & 0xFFFF0000UL) | 0xEFFF);
    /* Register 0 is the read-only ID; write the rest of the image. */
    for (I = 1; I < In->NumRegs; I++)
        Wr(I * 4, In->Regs[I]);
    KeMemoryBarrier();
    Wr(REG_PREF_LUMA, 1);
    Wr(REG_PREF_CHR, 1);

    Start = KeQueryPerformanceCounter(&Freq);
    Wr(REG_INTERRUPT, RKVDEC_INT_DEC_E | RKVDEC_INT_CLKGATE_E | RKVDEC_INT_TIMEOUT_E | RKVDEC_INT_BUF_EMPTY_E);

    for (;;)
    {
        Status = Rd(REG_INTERRUPT);
        if (Status & (RKVDEC_INT_RDY_STA | RKVDEC_INT_ERR_STA | RKVDEC_INT_TIMEOUT_STA | RKVDEC_INT_BUF_EMPTY_STA))
            break;
        Now = KeQueryPerformanceCounter(NULL);
        if ((ULONGLONG)(Now.QuadPart - Start.QuadPart) * 1000 / (ULONGLONG)Freq.QuadPart > Timeout)
        {
            Out->TimedOut = 1;
            break;
        }
        if ((ULONGLONG)(Now.QuadPart - Start.QuadPart) * 1000000 / (ULONGLONG)Freq.QuadPart < 2000)
        {
            KeStallExecutionProcessor(20);
        }
        else
        {
            Interval.QuadPart = -5000;     /* 0.5 ms */
            KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        }
    }
    Now = KeQueryPerformanceCounter(NULL);
    Out->ElapsedUs = (ULONG)((ULONGLONG)(Now.QuadPart - Start.QuadPart) * 1000000 / (ULONGLONG)Freq.QuadPart);
    Out->IntStatus = Status;
    Wr(REG_INTERRUPT, 0);               /* acknowledge, as the Linux irq handler does */

    if (Out->TimedOut || !(Status & RKVDEC_INT_RDY_STA))
    {
        InterlockedIncrement(&g_ErrorCount);
        HwSoftReset();
        Result = Out->TimedOut ? STATUS_IO_TIMEOUT : STATUS_UNSUCCESSFUL;
    }
    InterlockedIncrement(&g_DecodeCount);
    KeReleaseMutex(&g_DecodeMutex, FALSE);
    return Result;
}

static NTSTATUS
DoAlloc(PRKVDEC_FILE File, const RKVDEC_ALLOC_IN *In, RKVDEC_ALLOC_OUT *Out)
{
    PRKVDEC_BUFFER Buf;
    PHYSICAL_ADDRESS Low, High, Skip;
    ULONG Size;

    if (In->Size == 0 || In->Size > MAX_ALLOC_BYTES)
        return STATUS_INVALID_PARAMETER;
    Size = (In->Size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    Buf = ExAllocatePoolZero(NonPagedPool, sizeof(*Buf), TAG_RKVDEC);
    if (Buf == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFLL;       /* the block addresses 32 bits */
    Skip.QuadPart = 0;
    Buf->Cached = (In->Flags & RKVDEC_ALLOC_CACHED) != 0;
    Buf->Kva = MmAllocateContiguousMemorySpecifyCache(Size, Low, High, Skip, Buf->Cached ? MmCached : MmNonCached);
    if (Buf->Kva == NULL)
    {
        ExFreePoolWithTag(Buf, TAG_RKVDEC);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Buf->Kva, Size);
    if (Buf->Cached)
        CacheOp(Buf->Kva, Size, FALSE);
    Buf->Size = Size;
    Buf->Phys = MmGetPhysicalAddress(Buf->Kva);
    Buf->Mdl = IoAllocateMdl(Buf->Kva, Size, FALSE, FALSE, NULL);
    if (Buf->Mdl == NULL)
    {
        MmFreeContiguousMemory(Buf->Kva);
        ExFreePoolWithTag(Buf, TAG_RKVDEC);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(Buf->Mdl);
    Buf->UserVa = MmMapLockedPagesSpecifyCache(Buf->Mdl, UserMode, Buf->Cached ? MmCached : MmNonCached, NULL, FALSE,
                                               NormalPagePriority);
    if (Buf->UserVa == NULL)
    {
        IoFreeMdl(Buf->Mdl);
        MmFreeContiguousMemory(Buf->Kva);
        ExFreePoolWithTag(Buf, TAG_RKVDEC);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Buf->Owner = PsGetCurrentProcess();

    ExAcquireFastMutex(&File->Lock);
    Buf->Id = ++File->NextId;
    InsertTailList(&File->Buffers, &Buf->Link);
    ExReleaseFastMutex(&File->Lock);

    Out->Id = Buf->Id;
    Out->Size = Size;
    Out->PhysicalAddress = (ULONGLONG)Buf->Phys.QuadPart;
    Out->UserAddress = (ULONGLONG)(ULONG_PTR)Buf->UserVa;
    return STATUS_SUCCESS;
}

static NTSTATUS
DispatchCreate(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PRKVDEC_FILE File;

    UNREFERENCED_PARAMETER(Device);
    if (g_Regs == NULL)
    {
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_READY;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_READY;
    }
    File = ExAllocatePoolZero(NonPagedPool, sizeof(*File), TAG_RKVDEC);
    if (File == NULL)
    {
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    else
    {
        InitializeListHead(&File->Buffers);
        ExInitializeFastMutex(&File->Lock);
        Stack->FileObject->FsContext = File;
        Irp->IoStatus.Status = STATUS_SUCCESS;
    }
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Irp->IoStatus.Status;
}

static NTSTATUS
DispatchCleanup(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PRKVDEC_FILE File = Stack->FileObject->FsContext;

    UNREFERENCED_PARAMETER(Device);
    if (File != NULL)
    {
        /* The decoder may still be using the buffers: let any decode in flight finish first. */
        KeWaitForSingleObject(&g_DecodeMutex, Executive, KernelMode, FALSE, NULL);
        while (!IsListEmpty(&File->Buffers))
            FreeBuffer(CONTAINING_RECORD(RemoveHeadList(&File->Buffers), RKVDEC_BUFFER, Link));
        KeReleaseMutex(&g_DecodeMutex, FALSE);
        ExFreePoolWithTag(File, TAG_RKVDEC);
        Stack->FileObject->FsContext = NULL;
    }
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS
DispatchClose(PDEVICE_OBJECT Device, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Device);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS
DispatchIoctl(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PRKVDEC_FILE File = Stack->FileObject->FsContext;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    ULONG InLen = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutLen = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG Info = 0;

    UNREFERENCED_PARAMETER(Device);
    if (File == NULL)
    {
        Status = STATUS_INVALID_DEVICE_STATE;
        goto Done;
    }

    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_RKVDEC_GET_INFO:
        {
            RKVDEC_INFO *Out = Buffer;

            if (OutLen < sizeof(*Out))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            RtlZeroMemory(Out, sizeof(*Out));
            Out->HwId = Rd(0);
            Out->Interrupt = Rd(REG_INTERRUPT);
            Out->DecodeCount = (ULONG)g_DecodeCount;
            Out->ErrorCount = (ULONG)g_ErrorCount;
            Info = sizeof(*Out);
            Status = STATUS_SUCCESS;
            break;
        }
        case IOCTL_RKVDEC_ALLOC:
        {
            RKVDEC_ALLOC_IN In;

            if (InLen < sizeof(In) || OutLen < sizeof(RKVDEC_ALLOC_OUT))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            RtlCopyMemory(&In, Buffer, sizeof(In));
            Status = DoAlloc(File, &In, Buffer);
            if (NT_SUCCESS(Status))
                Info = sizeof(RKVDEC_ALLOC_OUT);
            break;
        }
        case IOCTL_RKVDEC_FREE:
        {
            PRKVDEC_BUFFER Buf;

            if (InLen < sizeof(RKVDEC_FREE_IN))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            KeWaitForSingleObject(&g_DecodeMutex, Executive, KernelMode, FALSE, NULL);
            ExAcquireFastMutex(&File->Lock);
            Buf = FindBufferLocked(File, ((RKVDEC_FREE_IN *)Buffer)->Id);
            if (Buf != NULL)
                RemoveEntryList(&Buf->Link);
            ExReleaseFastMutex(&File->Lock);
            if (Buf != NULL)
                FreeBuffer(Buf);
            KeReleaseMutex(&g_DecodeMutex, FALSE);
            Status = Buf != NULL ? STATUS_SUCCESS : STATUS_NOT_FOUND;
            break;
        }
        case IOCTL_RKVDEC_SYNC:
        {
            RKVDEC_SYNC_IN In;
            PRKVDEC_BUFFER Buf;

            if (InLen < sizeof(In))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            RtlCopyMemory(&In, Buffer, sizeof(In));
            ExAcquireFastMutex(&File->Lock);
            Buf = FindBufferLocked(File, In.Id);
            if (Buf == NULL || In.Offset > Buf->Size)
            {
                Status = STATUS_INVALID_PARAMETER;
            }
            else
            {
                ULONG Len = In.Length != 0 ? In.Length : Buf->Size - In.Offset;

                if (Len > Buf->Size - In.Offset)
                    Len = Buf->Size - In.Offset;
                if (Buf->Cached)
                    CacheOp((PUCHAR)Buf->Kva + In.Offset, Len, In.Direction == RKVDEC_SYNC_FROM_DEVICE);
                Status = STATUS_SUCCESS;
            }
            ExReleaseFastMutex(&File->Lock);
            break;
        }
        case IOCTL_RKVDEC_DECODE:
        {
            RKVDEC_DECODE_IN *In;
            RKVDEC_DECODE_OUT Out;

            if (InLen < FIELD_OFFSET(RKVDEC_DECODE_IN, Regs) || OutLen < sizeof(Out))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            In = Buffer;
            if (InLen < FIELD_OFFSET(RKVDEC_DECODE_IN, Regs) + In->NumRegs * sizeof(ULONG))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            Status = DoDecode(File, In, &Out);
            RtlCopyMemory(Buffer, &Out, sizeof(Out));
            Info = sizeof(Out);
            break;
        }
        case IOCTL_RKVDEC_RESET:
            KeWaitForSingleObject(&g_DecodeMutex, Executive, KernelMode, FALSE, NULL);
            HwSoftReset();
            KeReleaseMutex(&g_DecodeMutex, FALSE);
            Status = STATUS_SUCCESS;
            break;
    }

Done:
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

/*
 * PnP binding.  The device tree node "rockchip,rk3328-vdec" is enumerated by the FDT bus as
 * FDT\rockchip_rk3328-vdec; rkvdec.inf binds this driver to it.  On a SoC without that node
 * (for example Amlogic) the driver is never loaded and the RKVDEC register window is never touched.
 */

static VOID
ReleaseHardware(VOID)
{
    UNICODE_STRING Dos = RTL_CONSTANT_STRING(RKVDEC_DOS_NAME);

    IoDeleteSymbolicLink(&Dos);
    if (g_Regs != NULL)
    {
        g_Io->Unmap(g_Regs, g_RegsSize);
        g_Regs = NULL;
    }
}

static NTSTATUS
StartHardware(PDEVICE_OBJECT Pdo)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(RKVDEC_DEVICE_NAME);
    UNICODE_STRING Dos = RTL_CONSTANT_STRING(RKVDEC_DOS_NAME);
    FDT_DRIVER_TREE Tree;
    PUCHAR Regs;
    ULONG Size = 0, Id;
    NTSTATUS Status;

    Status = FdtDriverOpen(Pdo, &Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    Regs = FdtDriverMapReg(&Tree, Tree.Node, 0, NULL, &Size);
    g_Io = Tree.Io;
    FdtDriverClose(&Tree);
    if (Regs == NULL || Size < VDEC_SIZE)
    {
        if (Regs != NULL)
            g_Io->Unmap(Regs, Size);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    g_Regs = Regs;
    g_RegsSize = Size;

    /* Clocks, bus-idle and resets are left running by the firmware (verified with rkvdecprobe); check the ID. */
    Id = Rd(0);
    if ((Id >> 16) != 0x3410)
    {
        DbgPrint("RKVDEC: unexpected ID %08lx\n", Id);
        ReleaseHardware();
        return STATUS_DEVICE_NOT_READY;
    }

    Status = IoCreateSymbolicLink(&Dos, &Name);
    if (!NT_SUCCESS(Status))
    {
        ReleaseHardware();
        return Status;
    }
    DbgPrint("RKVDEC: ready, id %08lx\n", Id);
    return STATUS_SUCCESS;
}

static NTSTATUS
NTAPI
RkvdecStartCompletion(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
NTAPI
RkvdecPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);
    if (Stack->MinorFunction == IRP_MN_START_DEVICE)
    {
        KEVENT Event;

        KeInitializeEvent(&Event, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, RkvdecStartCompletion, &Event, TRUE, TRUE, TRUE);
        Status = IoCallDriver(g_Lower, Irp);
        if (Status == STATUS_PENDING)
        {
            KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
            Status = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(Status))
            Status = StartHardware(g_Pdo);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }
    if (Stack->MinorFunction == IRP_MN_STOP_DEVICE)
        ReleaseHardware();
    if (Stack->MinorFunction == IRP_MN_REMOVE_DEVICE)
    {
        PDEVICE_OBJECT Lower = g_Lower;
        PDEVICE_OBJECT Self = g_Device;

        ReleaseHardware();
        IoSkipCurrentIrpStackLocation(Irp);
        Status = IoCallDriver(Lower, Irp);
        g_Lower = NULL;
        g_Device = NULL;
        IoDetachDevice(Lower);
        IoDeleteDevice(Self);
        return Status;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(g_Lower, Irp);
}

static NTSTATUS
NTAPI
RkvdecPower(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(g_Lower, Irp);
}

static NTSTATUS
NTAPI
RkvdecPass(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(g_Lower, Irp);
}

static NTSTATUS
NTAPI
RkvdecAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT PhysicalDeviceObject)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(RKVDEC_DEVICE_NAME);
    NTSTATUS Status;

    if (g_Device != NULL)
        return STATUS_DEVICE_ALREADY_ATTACHED;

    Status = IoCreateDevice(DriverObject, 0, &Name, FILE_DEVICE_RKVDEC, FILE_DEVICE_SECURE_OPEN, FALSE, &g_Device);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = IoAttachDeviceToDeviceStackSafe(g_Device, PhysicalDeviceObject, &g_Lower);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(g_Device);
        g_Device = NULL;
        return Status;
    }
    g_Pdo = PhysicalDeviceObject;
    KeInitializeMutex(&g_DecodeMutex, 0);
    g_Device->Flags |= DO_BUFFERED_IO;
    g_Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    ULONG Index;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (Index = 0; Index <= IRP_MJ_MAXIMUM_FUNCTION; ++Index)
        DriverObject->MajorFunction[Index] = RkvdecPass;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = DispatchCreate;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = DispatchCleanup;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = DispatchClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchIoctl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = RkvdecPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = RkvdecPower;
    DriverObject->DriverExtension->AddDevice = RkvdecAddDevice;
    return STATUS_SUCCESS;
}
