/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Decoder power, firmware, stream input and H.264 firmware mailbox
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "mesonvdec.h"

#define H264_FIRMWARE_PATH L"\\SystemRoot\\System32\\drivers\\meson\\vdec\\g12a_h264.bin"

static const UCHAR EndPicture[] =
{
    0x00, 0x00, 0x00, 0x01, 0x67, 0x4d, 0x40, 0x0a, 0xdd, 0xec, 0x04, 0x40, 0x00, 0x00, 0x03, 0x00,
    0x40, 0x00, 0x00, 0x0c, 0x83, 0xc4, 0x89, 0xe0, 0x00, 0x00, 0x00, 0x01, 0x68, 0xee, 0x0f, 0x2c,
    0x80, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x04, 0xbf, 0xfe, 0xf7, 0xad, 0xdf, 0x81, 0x4d, 0xc3,
    0x2b, 0x3d
};

static ULONGLONG
MvdecNowMs(VOID)
{
    LARGE_INTEGER Counter, Frequency;

    Counter = KeQueryPerformanceCounter(&Frequency);
    return (ULONGLONG)Counter.QuadPart / ((ULONGLONG)Frequency.QuadPart / 1000);
}

static VOID
MvdecSleepMs(
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * (LONGLONG)Milliseconds;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static VOID
MvdecCleanInvalidate(
    _In_ PVOID Address,
    _In_ SIZE_T Length)
{
    ULONG_PTR Line = (ULONG_PTR)Address & ~(ULONG_PTR)63;
    ULONG_PTR End = (ULONG_PTR)Address + Length;

    for (; Line < End; Line += 64)
        __asm__ __volatile__("dc civac, %0" : : "r"(Line) : "memory");
    __asm__ __volatile__("dsb sy" : : : "memory");
}

static VOID
MvdecFreeMemory(
    _Inout_ PMVDEC_MEMORY Memory)
{
    if (Memory->Allocation != NULL)
        MmFreeContiguousMemory(Memory->Allocation);
    RtlZeroMemory(Memory, sizeof(*Memory));
}

static NTSTATUS
MvdecAllocateMemory(
    _Inout_ PMVDEC_MEMORY Memory,
    _In_ ULONG Length)
{
    PHYSICAL_ADDRESS Low, High, Boundary, Physical;
    ULONG Skip;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Length != 0);

    Length = (ULONG)ROUND_TO_PAGES(Length);
    if (Memory->Allocation != NULL && Memory->Length == Length)
        return STATUS_SUCCESS;
    MvdecFreeMemory(Memory);

    Low.QuadPart = 0;
    High.QuadPart = MAXULONG;
    Boundary.QuadPart = 0;
    Memory->Allocation = MmAllocateContiguousMemorySpecifyCache(Length + MVDEC_DMA_ALIGNMENT - PAGE_SIZE, Low, High,
                                                               Boundary, MmCached);
    if (Memory->Allocation == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Physical = MmGetPhysicalAddress(Memory->Allocation);
    ASSERT(Physical.HighPart == 0);
    Skip = (0 - Physical.LowPart) & (MVDEC_DMA_ALIGNMENT - 1);
    ASSERT(Skip <= MVDEC_DMA_ALIGNMENT - PAGE_SIZE);
    Memory->Address = (PUCHAR)Memory->Allocation + Skip;
    Memory->Physical = Physical.LowPart + Skip;
    Memory->Length = Length;
    RtlZeroMemory(Memory->Address, Length);
    MvdecCleanInvalidate(Memory->Address, Length);
    return STATUS_SUCCESS;
}

static NTSTATUS
MvdecReadFirmware(
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    UNICODE_STRING Path = RTL_CONSTANT_STRING(H264_FIRMWARE_PATH);
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    HANDLE Handle;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&Handle, GENERIC_READ | SYNCHRONIZE, &Attributes, &IoStatus, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(Status))
        return Status;
    Offset.QuadPart = 0;
    Status = ZwReadFile(Handle, NULL, NULL, NULL, &IoStatus, Buffer, Length, &Offset, NULL);
    ZwClose(Handle);
    if (NT_SUCCESS(Status) && IoStatus.Information != Length)
        Status = STATUS_FILE_INVALID;
    return Status;
}

static NTSTATUS
MvdecPrepareFirmware(
    _Inout_ PMVDEC_SESSION Session)
{
    PUCHAR Image;
    NTSTATUS Status;

    Image = ExAllocatePoolZero(PagedPool, MVDEC_MICROCODE_BYTES + MVDEC_EXTENSION_BYTES, MVDEC_TAG);
    if (Image == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = MvdecReadFirmware(Image, MVDEC_MICROCODE_BYTES + MVDEC_EXTENSION_BYTES);
    if (NT_SUCCESS(Status))
    {
        RtlCopyMemory(Session->Microcode.Address, Image, MVDEC_MICROCODE_BYTES);
        RtlCopyMemory(Session->Extension.Address, Image + MVDEC_MICROCODE_BYTES, MVDEC_EXTENSION_BYTES);
        MvdecCleanInvalidate(Session->Microcode.Address, MVDEC_MICROCODE_BYTES);
        MvdecCleanInvalidate(Session->Extension.Address, MVDEC_EXTENSION_BYTES);
    }
    ExFreePoolWithTag(Image, MVDEC_TAG);
    return Status;
}

static VOID
MvdecSetPowered(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ BOOLEAN Powered)
{
    KIRQL OldIrql;

    OldIrql = KeAcquireInterruptSpinLock(Device->VdecInterrupt);
    ASSERT(Device->Powered != Powered);
    Device->Powered = Powered;
    KeReleaseInterruptSpinLock(Device->VdecInterrupt, OldIrql);
}

static VOID
MvdecPowerOn(
    _Inout_ PMVDEC_DEVICE Device)
{
    MvdecUpdate(&Device->Hhi, HHI_GCLK_MPEG0, 0, HHI_GCLK_DOS);
    MvdecUpdate(&Device->Hhi, HHI_GCLK_MPEG1, 0, HHI_GCLK_PARSER);
    MvdecUpdate(&Device->Hhi, HHI_VDEC_CLOCK, HHI_VDEC_CLOCK_MASK, HHI_VDEC_CLOCK_FCLK_DIV3);
    MvdecUpdate(&Device->Hhi, HHI_VDEC_CLOCK, 0, HHI_VDEC_CLOCK_ENABLE);

    MvdecUpdate(&Device->Ao, AO_POWER_SLEEP0, AO_POWER_VDEC, 0);
    KeStallExecutionProcessor(20);

    MvdecWrite(&Device->Dos, DOS_SW_RESET0, 0xfffffffc);
    MvdecWrite(&Device->Dos, DOS_SW_RESET0, 0);
    MvdecWrite(&Device->Dos, DOS_GCLK_EN0, 0x3ff);
    MvdecWrite(&Device->Dos, DOS_MEM_PD_VDEC, 0);
    MvdecUpdate(&Device->Ao, AO_POWER_ISO0, AO_POWER_VDEC, 0);
    MvdecWrite(&Device->Dos, DOS_MCRCC_STALL_CTRL, 0);
    MvdecWrite(&Device->Dos, DOS_VDEC_GCLK_EN, 0x3ff);
    MvdecUpdate(&Device->Dos, DOS_PIC_DC_CTRL, PIC_DC_CTRL_RESET, 0);
    MvdecSetPowered(Device, TRUE);
}

static VOID
MvdecPowerOff(
    _Inout_ PMVDEC_DEVICE Device)
{
    MvdecSetPowered(Device, FALSE);

    MvdecWrite(&Device->Parser, PARSER_INT_ENABLE, 0);
    MvdecWrite(&Device->Parser, PARSER_FETCH_COMMAND, 0);
    MvdecWrite(&Device->Parser, PARSER_CONTROL, 0);
    MvdecWrite(&Device->Dos, DOS_MPSR, 0);
    MvdecWrite(&Device->Dos, DOS_CPSR, 0);
    MvdecWrite(&Device->Dos, DOS_MBOX1_MASK, 0);
    MvdecSleepMs(1);
    MvdecWrite(&Device->Dos, DOS_SW_RESET0, SW_RESET0_CPU);
    MvdecWrite(&Device->Dos, DOS_SW_RESET0, 0);
    (VOID)MvdecRead(&Device->Dos, DOS_SW_RESET0);

    MvdecUpdate(&Device->Ao, AO_POWER_ISO0, 0, AO_POWER_VDEC);
    MvdecWrite(&Device->Dos, DOS_MEM_PD_VDEC, 0xffffffff);
    MvdecUpdate(&Device->Ao, AO_POWER_SLEEP0, 0, AO_POWER_VDEC);
    MvdecUpdate(&Device->Hhi, HHI_VDEC_CLOCK, HHI_VDEC_CLOCK_ENABLE, 0);
    MvdecUpdate(&Device->Hhi, HHI_GCLK_MPEG0, HHI_GCLK_DOS, 0);
    MvdecUpdate(&Device->Hhi, HHI_GCLK_MPEG1, HHI_GCLK_PARSER, 0);
}

static NTSTATUS
MvdecLoadMicrocode(
    _In_ PMVDEC_DEVICE Device)
{
    ULONG Attempt;

    MvdecWrite(&Device->Dos, DOS_MPSR, 0);
    MvdecWrite(&Device->Dos, DOS_CPSR, 0);
    MvdecWrite(&Device->Dos, DOS_IMEM_DMA_ADDRESS, Device->Session.Microcode.Physical);
    MvdecWrite(&Device->Dos, DOS_IMEM_DMA_COUNT, MVDEC_MICROCODE_BYTES / sizeof(ULONG));
    MvdecWrite(&Device->Dos, DOS_IMEM_DMA_CTRL, DMA_CTRL_LOAD_MICROCODE);
    for (Attempt = 0; Attempt < 1000; Attempt++)
    {
        if (!(MvdecRead(&Device->Dos, DOS_IMEM_DMA_CTRL) & DMA_CTRL_BUSY))
            return STATUS_SUCCESS;
        KeStallExecutionProcessor(10);
    }
    return STATUS_IO_TIMEOUT;
}

static VOID
MvdecStartFifo(
    _In_ PMVDEC_DEVICE Device)
{
    const MVDEC_REGION *Dos = &Device->Dos;
    ULONG Start = Device->Session.Fifo.Physical;

    MvdecWrite(Dos, DOS_FIFO_CONTROL, 0);
    MvdecWrite(Dos, DOS_FIFO_WRAP_COUNT, 0);
    MvdecWrite(Dos, DOS_POWER_CTL_VLD, 1UL << 4);
    MvdecWrite(Dos, DOS_FIFO_START, Start);
    MvdecWrite(Dos, DOS_FIFO_CURRENT, Start);
    MvdecWrite(Dos, DOS_FIFO_END, Start + MVDEC_FIFO_BYTES - 8);
    MvdecUpdate(Dos, DOS_FIFO_CONTROL, 0, 1);
    MvdecUpdate(Dos, DOS_FIFO_CONTROL, 1, 0);
    MvdecWrite(Dos, DOS_FIFO_BUFFER_CONTROL, FIFO_BUFFER_MANUAL);
    MvdecWrite(Dos, DOS_FIFO_WRITE, Start);
    MvdecUpdate(Dos, DOS_FIFO_BUFFER_CONTROL, 0, 1);
    MvdecUpdate(Dos, DOS_FIFO_BUFFER_CONTROL, 1, 0);
    MvdecUpdate(Dos, DOS_FIFO_CONTROL, 0, FIFO_CONTROL_RUN);
}

static VOID
MvdecStartCodec(
    _In_ PMVDEC_DEVICE Device)
{
    const MVDEC_REGION *Dos = &Device->Dos;
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Workspace = Session->Workspace.Physical - H264_WORKSPACE_BIAS;

    MvdecWrite(Dos, DOS_SW_RESET0, SW_RESET0_VLD);
    MvdecWrite(Dos, DOS_SW_RESET0, 0);
    (VOID)MvdecRead(Dos, DOS_SW_RESET0);
    MvdecUpdate(Dos, DOS_POWER_CTL_VLD, 0, (1UL << 9) | (1UL << 6));
    MvdecWrite(Dos, DOS_SCRATCH(Scratch0), 0);
    MvdecWrite(Dos, DOS_SCRATCH(Scratch7), 0);
    MvdecWrite(Dos, DOS_SCRATCH(Scratch8), 0);
    MvdecWrite(Dos, DOS_SCRATCH(ScratchD), 0);
    MvdecWrite(Dos, DOS_SCRATCH(Scratch1), Workspace);
    MvdecWrite(Dos, DOS_SCRATCH(ScratchG), Session->Extension.Physical);
    MvdecWrite(Dos, DOS_SCRATCH(ScratchI), Session->Sei.Physical - Workspace);
    MvdecWrite(Dos, DOS_SCRATCH(ScratchJ), 0);
    MvdecUpdate(Dos, DOS_SCRATCH(ScratchF), 0x3c, (1UL << 7) | (1UL << 4));
    MvdecWrite(Dos, DOS_PIC_DC_THRESH, H264_PIC_DC_THRESHOLD);

    MvdecWrite(Dos, DOS_MBOX1_CLEAR, 1);
    MvdecWrite(Dos, DOS_MBOX1_MASK, 1);
    MvdecUpdate(Dos, DOS_PIC_DC_CTRL, 0, PIC_DC_CTRL_NV12);
    MvdecWrite(Dos, DOS_MPSR, 1);
    KeStallExecutionProcessor(20);
}

static VOID
MvdecStartParser(
    _In_ PMVDEC_DEVICE Device)
{
    const MVDEC_REGION *Parser = &Device->Parser;
    ULONG Start = Device->Session.Fifo.Physical;

    MvdecWrite(&Device->Reset, Device->ParserResetOffset, Device->ParserResetBit);
    KeStallExecutionProcessor(10);
    MvdecWrite(Parser, PARSER_CONFIG, PARSER_CONFIG_BASE);
    MvdecWrite(Parser, PARSER_FIFO_READ, 0);
    MvdecWrite(Parser, PARSER_FIFO_WRITE, 0);
    MvdecWrite(Parser, PARSER_SEARCH_PATTERN, 0x00000100);
    MvdecWrite(Parser, PARSER_SEARCH_MASK, 0xffffff00);
    MvdecWrite(Parser, PARSER_CONFIG, PARSER_CONFIG_BASE | PARSER_CONFIG_WIDTH24);
    MvdecWrite(Parser, PARSER_CONTROL, PARSER_CONTROL_SEARCH | PARSER_CONTROL_START);
    MvdecWrite(Parser, PARSER_VIDEO_START, Start);
    MvdecWrite(Parser, PARSER_VIDEO_END, Start + MVDEC_FIFO_BYTES - 8);
    MvdecUpdate(Parser, PARSER_ES_CONTROL, 1, 0);

    MvdecWrite(&Device->Dos, DOS_GEN_CTRL0, 0);
    MvdecWrite(&Device->Dos, DOS_FIFO_BUFFER_CONTROL, 1);
    MvdecUpdate(&Device->Dos, DOS_FIFO_BUFFER_CONTROL, 1, 0);

    MvdecWrite(Parser, PARSER_INT_STATUS, 0xffff);
    MvdecWrite(Parser, PARSER_INT_ENABLE, PARSER_INT_HOST_ENABLE);
}

static NTSTATUS
MvdecRun(
    _Inout_ PMVDEC_DEVICE Device)
{
    PMVDEC_SESSION Session = &Device->Session;
    NTSTATUS Status;

    ASSERT(!Session->Running);
    Session->Failed = FALSE;
    Session->Draining = FALSE;
    Session->Ended = FALSE;
    Session->Width = 0;
    Session->Height = 0;
    Session->LastWriteOffset = 0;
    Session->WrapCount = 0;
    Session->ReadyHead = 0;
    Session->ReadyCount = 0;
    Session->ReadyMask = 0;
    Session->RecycleMask = 0;
    Session->LastProgress = MvdecNowMs();
    KeClearEvent(&Device->Event);

    MvdecPowerOn(Device);
    MvdecStartFifo(Device);
    Status = MvdecLoadMicrocode(Device);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MESONVDEC: firmware load timed out\n");
        MvdecPowerOff(Device);
        return Status;
    }
    MvdecStartCodec(Device);
    MvdecStartParser(Device);
    Session->Running = TRUE;
    return STATUS_SUCCESS;
}

static VOID
MvdecFreeFrames(
    _Inout_ PMVDEC_SESSION Session)
{
    ULONG Index;

    for (Index = 0; Index < MVDEC_MAX_BUFFERS; Index++)
        MvdecFreeMemory(&Session->Frames[Index]);
    MvdecFreeMemory(&Session->MotionVectors);
    Session->BufferCount = 0;
}

VOID
MvdecSessionStop(
    _Inout_ PMVDEC_DEVICE Device)
{
    PMVDEC_SESSION Session = &Device->Session;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Session->Running)
    {
        MvdecPowerOff(Device);
        Session->Running = FALSE;
    }
    MvdecFreeFrames(Session);
    MvdecFreeMemory(&Session->Fifo);
    MvdecFreeMemory(&Session->Staging);
    MvdecFreeMemory(&Session->Microcode);
    MvdecFreeMemory(&Session->Extension);
    MvdecFreeMemory(&Session->Workspace);
    MvdecFreeMemory(&Session->Sei);
    RtlZeroMemory(Session, sizeof(*Session));
}

NTSTATUS
MvdecSessionStart(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ PFILE_OBJECT Owner)
{
    PMVDEC_SESSION Session = &Device->Session;
    NTSTATUS Status;

    ASSERT(Session->Owner == NULL);
    ASSERT(Owner != NULL);
    Session->Owner = Owner;
    Status = MvdecAllocateMemory(&Session->Fifo, MVDEC_FIFO_BYTES);
    if (NT_SUCCESS(Status))
        Status = MvdecAllocateMemory(&Session->Staging, MVDEC_CHUNK_BYTES + MVDEC_MIN_PACKET + MVDEC_SEARCH_BYTES);
    if (NT_SUCCESS(Status))
        Status = MvdecAllocateMemory(&Session->Microcode, MVDEC_MICROCODE_BYTES);
    if (NT_SUCCESS(Status))
        Status = MvdecAllocateMemory(&Session->Extension, MVDEC_EXTENSION_BYTES);
    if (NT_SUCCESS(Status))
        Status = MvdecAllocateMemory(&Session->Workspace, MVDEC_WORKSPACE_BYTES);
    if (NT_SUCCESS(Status))
        Status = MvdecAllocateMemory(&Session->Sei, MVDEC_SEI_BYTES);
    if (NT_SUCCESS(Status))
        Status = MvdecPrepareFirmware(Session);
    if (NT_SUCCESS(Status))
        Status = MvdecRun(Device);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MESONVDEC: start failed 0x%08lx\n", Status);
        MvdecSessionStop(Device);
    }
    return Status;
}

NTSTATUS
MvdecSessionRestart(
    _Inout_ PMVDEC_DEVICE Device)
{
    if (Device->Session.Running)
    {
        MvdecPowerOff(Device);
        Device->Session.Running = FALSE;
    }
    return MvdecRun(Device);
}

/* TODO: serialize with mesonsm1vpu, which programs its own canvas entry through the same three registers. */
static VOID
MvdecSetCanvas(
    _In_ PMVDEC_DEVICE Device,
    _In_ ULONG Canvas,
    _In_ ULONG Physical,
    _In_ ULONG Stride,
    _In_ ULONG Height)
{
    ULONG Units = Stride / 8;

    ASSERT(Canvas <= 0xff);
    ASSERT((Physical & 7) == 0);
    ASSERT((Stride & 31) == 0);
    MvdecWrite(&Device->Canvas, CANVAS_DATA_LOW, (Physical >> 3) | (Units << 29));
    MvdecWrite(&Device->Canvas, CANVAS_DATA_HIGH, (Units >> 3) | (Height << 9) | CANVAS_ENDIAN_SWAP64);
    MvdecWrite(&Device->Canvas, CANVAS_ADDRESS, CANVAS_WRITE_ENABLE | Canvas);
    (VOID)MvdecRead(&Device->Canvas, CANVAS_DATA_HIGH);
}

static NTSTATUS
MvdecNewSequence(
    _Inout_ PMVDEC_DEVICE Device)
{
    const MVDEC_REGION *Dos = &Device->Dos;
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Info, Crop, Blocks, BlockWidth, BlockHeight, References, Count, Index, LumaBytes;
    NTSTATUS Status;

    ASSERT(Session->ReadyCount == 0);
    Info = MvdecRead(Dos, DOS_SCRATCH(Scratch1));
    Crop = MvdecRead(Dos, DOS_SCRATCH(Scratch6));
    BlockWidth = Info & 0xff;
    Blocks = (Info >> 8) & 0xffff;
    References = ((Info >> 24) & 0x7f) + 1;
    if (BlockWidth == 0 || Blocks < BlockWidth)
        return STATUS_INVALID_PARAMETER;
    BlockHeight = Blocks / BlockWidth;

    if (BlockWidth * 16 > MVDEC_MAX_WIDTH || BlockHeight * 16 > MVDEC_MAX_HEIGHT ||
        References + H264_EXTRA_BUFFERS > MVDEC_MAX_BUFFERS)
    {
        return STATUS_NOT_SUPPORTED;
    }

    Count = References + H264_EXTRA_BUFFERS;
    Session->AlignedWidth = ALIGN_UP_BY(BlockWidth * 16, 32);
    Session->AlignedHeight = ALIGN_UP_BY(BlockHeight * 16, 32);
    Session->Width = BlockWidth * 16 - ((Crop >> 16) & 0xff);
    Session->Height = BlockHeight * 16 - (Crop & 0xff);
    if ((LONG)Session->Width <= 0 || (LONG)Session->Height <= 0)
        return STATUS_INVALID_PARAMETER;
    LumaBytes = Session->AlignedWidth * Session->AlignedHeight;

    for (Index = Count; Index < MVDEC_MAX_BUFFERS; Index++)
        MvdecFreeMemory(&Session->Frames[Index]);
    Session->BufferCount = 0;
    Session->ReadyMask = 0;
    Session->RecycleMask = 0;
    for (Index = 0; Index < Count; Index++)
    {
        PMVDEC_MEMORY Frame = &Session->Frames[Index];
        ULONG Canvas = MVDEC_FIRST_CANVAS + Index * 2;

        Status = MvdecAllocateMemory(Frame, LumaBytes + LumaBytes / 2);
        if (!NT_SUCCESS(Status))
            return Status;
        MvdecSetCanvas(Device, Canvas, Frame->Physical, Session->AlignedWidth, Session->AlignedHeight);
        MvdecSetCanvas(Device, Canvas + 1, Frame->Physical + LumaBytes, Session->AlignedWidth,
                       Session->AlignedHeight / 2);
        MvdecWrite(Dos, DOS_ANC0_CANVAS + Index * sizeof(ULONG),
                   ((Canvas + 1) << 16) | ((Canvas + 1) << 8) | Canvas);
    }
    Status = MvdecAllocateMemory(&Session->MotionVectors,
                                 ALIGN_UP_BY(BlockWidth, 4) * ALIGN_UP_BY(BlockHeight, 4) *
                                     H264_MV_BYTES_PER_MB * References);
    if (!NT_SUCCESS(Status))
        return Status;

    Session->BufferCount = Count;
    MvdecWrite(Dos, DOS_SCRATCH(Scratch1), Session->MotionVectors.Physical);
    MvdecWrite(Dos, DOS_SCRATCH(Scratch4), Session->MotionVectors.Physical + Session->MotionVectors.Length);
    MvdecWrite(Dos, DOS_SCRATCH(Scratch0), (References << 24) | (Count << 16) | ((References - 1) << 8));
    return STATUS_SUCCESS;
}

static VOID
MvdecCollectFrames(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ ULONG Command)
{
    const MVDEC_REGION *Dos = &Device->Dos;
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Count = min((Command >> 8) & 0xff, MVDEC_MAX_REPORTED);
    ULONG Index, Errors;

    Errors = MvdecRead(Dos, DOS_SCRATCH(ScratchD));
    if (Errors != 0)
    {
        Session->DecodeErrors += Errors;
        MvdecWrite(Dos, DOS_SCRATCH(ScratchD), 0);
    }
    for (Index = 0; Index < Count; Index++)
    {
        ULONG Frame = MvdecRead(Dos, DOS_SCRATCH(Scratch1 + Index));
        ULONG High = MvdecRead(Dos, DOS_SCRATCH(ScratchA + Index / 2));
        ULONG Buffer = Frame & 0x1f;
        PMVDEC_READY Ready;

        if (Buffer >= Session->BufferCount || (Session->ReadyMask & (1UL << Buffer)))
        {
            DPRINT1("MESONVDEC: bad frame report 0x%08lx\n", Frame);
            continue;
        }
        ASSERT(Session->ReadyCount < MVDEC_MAX_BUFFERS);
        Ready = &Session->Ready[(Session->ReadyHead + Session->ReadyCount) % MVDEC_MAX_BUFFERS];
        Ready->Buffer = Buffer;
        Ready->Damaged = (Frame & H264_FRAME_DAMAGED) != 0;
        Ready->StreamOffset = (Frame >> 16) | ((Index & 1) ? (High & 0xffff0000) : (High << 16));
        Session->ReadyMask |= 1UL << Buffer;
        Session->ReadyCount++;
        Session->FramesDecoded++;
    }
}

static VOID
MvdecRecycle(
    _Inout_ PMVDEC_DEVICE Device)
{
    static const ULONG Mailboxes[] = { Scratch7, Scratch8 };
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Index, Buffer;

    for (Index = 0; Index < RTL_NUMBER_OF(Mailboxes); Index++)
    {
        if (!_BitScanForward(&Buffer, Session->RecycleMask))
            return;
        if (MvdecRead(&Device->Dos, DOS_SCRATCH(Mailboxes[Index])) != 0)
            continue;
        MvdecWrite(&Device->Dos, DOS_SCRATCH(Mailboxes[Index]), Buffer + 1);
        Session->RecycleMask &= ~(1UL << Buffer);
    }
}

static VOID
MvdecFail(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ NTSTATUS Status)
{
    PMVDEC_SESSION Session = &Device->Session;

    Session->Failed = TRUE;
    Session->FailureStatus = Status;
    Session->FailureCommand = MvdecRead(&Device->Dos, DOS_SCRATCH(Scratch0));
    Session->FailureSequence = MvdecRead(&Device->Dos, DOS_SCRATCH(Scratch1));
    DPRINT1("MESONVDEC: stopped, status 0x%08lx command 0x%08lx info 0x%08lx\n", Status, Session->FailureCommand,
            Session->FailureSequence);
}

static VOID
MvdecPump(
    _Inout_ PMVDEC_DEVICE Device)
{
    const MVDEC_REGION *Dos = &Device->Dos;
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Command;
    NTSTATUS Status;

    ASSERT(Session->Running);
    if (Session->Failed || Session->Ended)
        return;

    MvdecRecycle(Device);
    Command = MvdecRead(Dos, DOS_SCRATCH(Scratch0));
    switch (Command & H264_COMMAND_MASK)
    {
        case 0:
            break;

        case H264_COMMAND_NEW_SEQUENCE:
            Session->LastProgress = MvdecNowMs();
            if (Session->ReadyCount != 0)
                break;
            Status = MvdecNewSequence(Device);
            if (!NT_SUCCESS(Status))
                MvdecFail(Device, Status);
            break;

        case H264_COMMAND_FRAMES:
            Session->LastProgress = MvdecNowMs();
            MvdecCollectFrames(Device, Command);
            MvdecWrite(Dos, DOS_SCRATCH(Scratch0), 0);
            break;

        case H264_COMMAND_FATAL:
        case H264_COMMAND_BAD_WIDTH:
        case H264_COMMAND_BAD_HEIGHT:
            MvdecFail(Device, STATUS_DEVICE_DATA_ERROR);
            break;

        default:
            MvdecWrite(Dos, DOS_SCRATCH(Scratch0), 0);
            break;
    }
    if (MvdecRead(Dos, DOS_SCRATCH(ScratchJ)) & H264_SEI_READY)
        MvdecWrite(Dos, DOS_SCRATCH(ScratchJ), 0);
}

static ULONG
MvdecFifoFree(
    _In_ PMVDEC_DEVICE Device)
{
    ULONG Used = MvdecRead(&Device->Dos, DOS_FIFO_LEVEL) + MvdecRead(&Device->Parser, PARSER_VIDEO_HOLE) +
                 MVDEC_FIFO_RESERVE;

    return Used >= MVDEC_FIFO_BYTES ? 0 : MVDEC_FIFO_BYTES - Used;
}

static ULONG
MvdecWriteOffset(
    _Inout_ PMVDEC_DEVICE Device)
{
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Offset = MvdecRead(&Device->Parser, PARSER_VIDEO_WRITE) - Session->Fifo.Physical;

    if (Offset < Session->LastWriteOffset)
        Session->WrapCount++;
    Session->LastWriteOffset = Offset;
    return Offset + Session->WrapCount * MVDEC_FIFO_BYTES;
}

static NTSTATUS
MvdecParseChunk(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ ULONG Length)
{
    PMVDEC_SESSION Session = &Device->Session;
    const MVDEC_REGION *Parser = &Device->Parser;
    PUCHAR Tail = Session->Staging.Address + Length;
    ULONGLONG Deadline;
    LARGE_INTEGER Interval;

    ASSERT(Length >= MVDEC_MIN_PACKET);
    ASSERT(Length + MVDEC_SEARCH_BYTES <= Session->Staging.Length);
    RtlZeroMemory(Tail, MVDEC_SEARCH_BYTES);
    Tail[2] = 0x01;
    Tail[3] = 0xff;
    MvdecCleanInvalidate(Session->Staging.Address, Length + MVDEC_SEARCH_BYTES);

    InterlockedExchange(&Device->ParserDone, 0);
    MvdecWrite(Parser, PARSER_FIFO_READ, 0);
    MvdecWrite(Parser, PARSER_FIFO_WRITE, 0);
    MvdecWrite(Parser, PARSER_CONTROL,
               PARSER_CONTROL_ES_WRITE | PARSER_CONTROL_START | PARSER_CONTROL_SEARCH |
                   (Length << PARSER_CONTROL_SIZE_SHIFT));
    MvdecWrite(Parser, PARSER_FETCH_ADDRESS, Session->Staging.Physical);
    MvdecWrite(Parser, PARSER_FETCH_COMMAND, PARSER_FETCH_ENDIAN | (Length + MVDEC_SEARCH_BYTES));

    Interval.QuadPart = -10000LL * MVDEC_POLL_MS;
    Deadline = MvdecNowMs() + MVDEC_PARSER_TIMEOUT_MS;
    while (!InterlockedCompareExchange(&Device->ParserDone, 0, 0))
    {
        if (MvdecNowMs() > Deadline)
        {
            Session->ParserTimeouts++;
            DPRINT1("MESONVDEC: parser timeout, %lu byte(s), status 0x%08lx\n", Length,
                    MvdecRead(Parser, PARSER_INT_STATUS));
            MvdecWrite(Parser, PARSER_FETCH_COMMAND, 0);
            return STATUS_IO_TIMEOUT;
        }
        KeWaitForSingleObject(&Device->Event, Executive, KernelMode, FALSE, &Interval);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
MvdecSessionQueue(
    _Inout_ PMVDEC_DEVICE Device,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _Out_ PULONG StreamOffset)
{
    PMVDEC_SESSION Session = &Device->Session;
    NTSTATUS Status = STATUS_SUCCESS;

    *StreamOffset = 0;
    if (Length == 0 || Length > MVDEC_MAX_UNIT)
        return STATUS_INVALID_PARAMETER;
    MvdecPump(Device);
    if (Session->Failed)
        return STATUS_DEVICE_DATA_ERROR;
    if (Session->Draining)
        return STATUS_INVALID_DEVICE_STATE;
    if (MvdecFifoFree(Device) < Length + MVDEC_MIN_PACKET + MVDEC_SEARCH_BYTES)
        return STATUS_DEVICE_BUSY;

    *StreamOffset = MvdecWriteOffset(Device);
    while (Length != 0 && NT_SUCCESS(Status))
    {
        ULONG Chunk = min(Length, MVDEC_CHUNK_BYTES);
        ULONG Padded = max(Chunk, MVDEC_MIN_PACKET);

        RtlCopyMemory(Session->Staging.Address, Data, Chunk);
        RtlZeroMemory(Session->Staging.Address + Chunk, Padded - Chunk);
        Status = MvdecParseChunk(Device, Padded);
        Data += Chunk;
        Length -= Chunk;
    }
    Session->LastProgress = MvdecNowMs();
    if (!NT_SUCCESS(Status))
        MvdecFail(Device, Status);
    return Status;
}

NTSTATUS
MvdecSessionDrain(
    _Inout_ PMVDEC_DEVICE Device)
{
    PMVDEC_SESSION Session = &Device->Session;
    ULONG Offset;
    NTSTATUS Status;

    if (Session->Draining)
        return STATUS_SUCCESS;
    Status = MvdecSessionQueue(Device, EndPicture, sizeof(EndPicture), &Offset);
    if (NT_SUCCESS(Status))
        Session->Draining = TRUE;
    return Status;
}

/* The firmware reports every earlier picture when it meets the end picture, then stops without a message. */
static BOOLEAN
MvdecDrainFinished(
    _In_ PMVDEC_DEVICE Device)
{
    const MVDEC_SESSION *Session = &Device->Session;
    ULONGLONG Idle = MvdecNowMs() - Session->LastProgress;

    ASSERT(Session->Draining);
    if (MvdecRead(&Device->Dos, DOS_FIFO_LEVEL) < MVDEC_MIN_PACKET)
        return Idle > MVDEC_DRAIN_IDLE_MS;
    return Idle > MVDEC_DRAIN_TIMEOUT_MS;
}

NTSTATUS
MvdecSessionWait(
    _Inout_ PMVDEC_DEVICE Device,
    _In_ ULONG TimeoutMs,
    _Out_ MVDEC_WAIT_OUT *Result)
{
    PMVDEC_SESSION Session = &Device->Session;
    ULONGLONG Deadline = MvdecNowMs() + min(TimeoutMs, MVDEC_MAX_WAIT_MS);
    LARGE_INTEGER Interval;

    RtlZeroMemory(Result, sizeof(*Result));
    Interval.QuadPart = -10000LL * MVDEC_POLL_MS;
    for (;;)
    {
        MvdecPump(Device);
        if (Session->ReadyCount != 0)
        {
            const MVDEC_READY *Ready = &Session->Ready[Session->ReadyHead];

            Result->Event = MvdecEventFrame;
            Result->Width = Session->Width;
            Result->Height = Session->Height;
            Result->StreamOffset = Ready->StreamOffset;
            Result->Damaged = Ready->Damaged;
            return STATUS_SUCCESS;
        }
        if (Session->Failed)
        {
            Result->Event = MvdecEventFailed;
            return STATUS_SUCCESS;
        }
        if (Session->Draining && !Session->Ended && MvdecDrainFinished(Device))
            Session->Ended = TRUE;
        if (Session->Ended)
        {
            Result->Event = MvdecEventEnd;
            return STATUS_SUCCESS;
        }
        if (MvdecNowMs() >= Deadline)
        {
            Result->Event = MvdecEventNone;
            return STATUS_SUCCESS;
        }
        KeWaitForSingleObject(&Device->Event, Executive, KernelMode, FALSE, &Interval);
    }
}

static PUCHAR
MvdecCopyPlane(
    _Out_ PUCHAR Target,
    _In_ const UCHAR *Source,
    _In_ ULONG Stride,
    _In_ ULONG Width,
    _In_ ULONG Rows)
{
    MvdecCleanInvalidate((PVOID)Source, (SIZE_T)Stride * Rows);
    for (; Rows != 0; Rows--, Source += Stride, Target += Width)
        RtlCopyMemory(Target, Source, Width);
    return Target;
}

NTSTATUS
MvdecSessionCopyFrame(
    _Inout_ PMVDEC_DEVICE Device,
    _Out_writes_bytes_(Length) PUCHAR Target,
    _In_ ULONG Length,
    _Out_ PULONG Copied)
{
    PMVDEC_SESSION Session = &Device->Session;
    ULONG ChromaWidth, ChromaRows, Needed, Buffer;
    const UCHAR *Source;

    *Copied = 0;
    if (Session->ReadyCount == 0)
        return STATUS_NO_MORE_ENTRIES;
    ChromaWidth = ALIGN_UP_BY(Session->Width, 2);
    ChromaRows = (Session->Height + 1) / 2;
    Needed = Session->Width * Session->Height + ChromaWidth * ChromaRows;
    if (Length < Needed)
        return STATUS_BUFFER_TOO_SMALL;

    Buffer = Session->Ready[Session->ReadyHead].Buffer;
    ASSERT(Buffer < Session->BufferCount);
    ASSERT(Session->ReadyMask & (1UL << Buffer));
    Source = Session->Frames[Buffer].Address;
    Target = MvdecCopyPlane(Target, Source, Session->AlignedWidth, Session->Width, Session->Height);
    MvdecCopyPlane(Target, Source + Session->AlignedWidth * Session->AlignedHeight, Session->AlignedWidth,
                   ChromaWidth, ChromaRows);

    Session->ReadyHead = (Session->ReadyHead + 1) % MVDEC_MAX_BUFFERS;
    Session->ReadyCount--;
    Session->ReadyMask &= ~(1UL << Buffer);
    Session->RecycleMask |= 1UL << Buffer;
    MvdecRecycle(Device);
    *Copied = Needed;
    return STATUS_SUCCESS;
}

VOID
MvdecSessionQuery(
    _In_ PMVDEC_DEVICE Device,
    _Out_ MVDEC_QUERY_OUT *Result)
{
    const MVDEC_SESSION *Session = &Device->Session;

    RtlZeroMemory(Result, sizeof(*Result));
    if (Session->Running)
    {
        Result->Firmware = MvdecRead(&Device->Dos, DOS_SCRATCH(Scratch0));
        Result->FifoLevel = MvdecRead(&Device->Dos, DOS_FIFO_LEVEL);
    }
    Result->BufferCount = Session->BufferCount;
    Result->FramesDecoded = Session->FramesDecoded;
    Result->DecodeErrors = Session->DecodeErrors;
    Result->VdecInterrupts = (ULONG)Device->VdecInterrupts;
    Result->ParserInterrupts = (ULONG)Device->ParserInterrupts;
    Result->ParserTimeouts = Session->ParserTimeouts;
    Result->FailureStatus = (ULONG)Session->FailureStatus;
    Result->FailureCommand = Session->FailureCommand;
    Result->FailureSequence = Session->FailureSequence;
}
