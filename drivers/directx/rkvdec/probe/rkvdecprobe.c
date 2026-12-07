/*
 * PROJECT:     LiberNT RK3328 video codec hardware probe
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Staged bring-up check for RKVDEC (0xff360000) and the Hantro VPU (0xff350000):
 *              stage 0 reads CRU/GRF state only, stage 1 ungates clocks / clears bus-idle / deasserts
 *              resets, stage 2 reads the codec registers without changing anything, stage 3 = 1 + 2. Every line is flushed to C:\Windows\rkvdec.log
 *              before the next step, so a bus hang leaves the last attempted step in the log.
 *              DriverEntry returns failure so nothing stays loaded.
 *              sc create rkvdecprobe type= kernel binPath= ...; reg add ...\Services\rkvdecprobe /v Stage ...
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntddk.h>
#include <ntstrsafe.h>

NTSYSAPI NTSTATUS NTAPI ZwFlushBuffersFile(_In_ HANDLE FileHandle, _Out_ PIO_STATUS_BLOCK IoStatusBlock);

#define GRF_BASE        0xFF100000ULL
#define GRF_IDLE_REQ    0x414UL     /* RK3328 pm-domains req_offset */
#define GRF_IDLE_ST     0x484UL     /* ack/idle offset: ack = req bit, idle = req bit << 10 */
#define PD_VIDEO_BIT    (1UL << 5)
#define PD_HEVC_BIT     (1UL << 6)
#define PD_VPU_BIT      (1UL << 9)

#define CRU_BASE        0xFF440000ULL
#define CRU_SEL(n)      (0x100UL + (n) * 4)
#define CRU_GATE(n)     (0x200UL + (n) * 4)
#define CRU_RST(n)      (0x300UL + (n) * 4)

#define VPU_BASE        0xFF350000ULL
#define VPU_SIZE        0x900UL
#define VDEC_BASE       0xFF360000ULL
#define VDEC_SIZE       0x500UL

static ULONG
Rd(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Off));
}

/* Rockchip CRU/GRF registers: bits 31:16 are the write enables for 15:0. */
static VOID
WrMask(PUCHAR Base, ULONG Off, ULONG Mask, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Off), (Mask << 16) | (Value & Mask));
}

static VOID
Delay(ULONG Ms)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000LL * Ms;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static VOID
Log(_In_z_ const char *Format, ...)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\SystemRoot\\rkvdec.log");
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
    DbgPrint("RKVDEC: %s", Line);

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
ReadStage(_In_ PUNICODE_STRING RegistryPath)
{
    OBJECT_ATTRIBUTES Attr;
    UNICODE_STRING Value = RTL_CONSTANT_STRING(L"Stage");
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    HANDLE Key;
    ULONG Length, Stage = 0;

    InitializeObjectAttributes(&Attr, RegistryPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&Key, KEY_READ, &Attr)))
    {
        if (NT_SUCCESS(ZwQueryValueKey(Key, &Value, KeyValuePartialInformation, Info, sizeof(Buffer), &Length)) &&
            Info->Type == REG_DWORD && Info->DataLength == sizeof(ULONG))
            Stage = *(PULONG)Info->Data;
        ZwClose(Key);
    }
    return Stage;
}

static VOID
DumpCru(PUCHAR Cru, PUCHAR Grf)
{
    Log("GRF idle req %08lx status %08lx  (video bit5, hevc bit6, vpu bit9; idle = bit<<10)",
        Rd(Grf, GRF_IDLE_REQ), Rd(Grf, GRF_IDLE_ST));
    Log("CRU gate6 %08lx (b0 rkvdec_pre b1 cabac b2 core b3 rkvenc b4 venc_core b5 vpu_pre)", Rd(Cru, CRU_GATE(6)));
    Log("CRU gate11 %08lx (b0 hclk_rkvdec_pre b4 hclk_rkvenc b8 hclk_vpu_pre)", Rd(Cru, CRU_GATE(11)));
    Log("CRU gate23 %08lx (vpu b0 aclk b1 hclk b2 aclk_niu b3 hclk_niu)", Rd(Cru, CRU_GATE(23)));
    Log("CRU gate24 %08lx (rkvdec b0 aclk b1 hclk b2 aclk_niu b3 hclk_niu)", Rd(Cru, CRU_GATE(24)));
    Log("CRU gate25 %08lx (rkvenc b0-b6)", Rd(Cru, CRU_GATE(25)));
    Log("CRU sel48 %08lx sel49 %08lx sel50 %08lx sel51 %08lx", Rd(Cru, CRU_SEL(48)), Rd(Cru, CRU_SEL(49)),
        Rd(Cru, CRU_SEL(50)), Rd(Cru, CRU_SEL(51)));
    Log("CRU softrst10 %08lx (160..175: vcodec a,niu_a,h,niu_h b0-3; vdec a,niu_a,h,niu_h,core,cabac b4-9)",
        Rd(Cru, CRU_RST(10)));
    Log("CRU softrst11 %08lx (176..: rkvenc)", Rd(Cru, CRU_RST(11)));
}

static VOID
EnableBlocks(PUCHAR Cru, PUCHAR Grf)
{
    /* No bus-idle request on the video/vpu domains. */
    WrMask(Grf, GRF_IDLE_REQ, PD_VIDEO_BIT | PD_VPU_BIT, 0);
    Delay(5);
    Log("after idle clear: req %08lx status %08lx", Rd(Grf, GRF_IDLE_REQ), Rd(Grf, GRF_IDLE_ST));

    /*
     * Clock selects, parent GPLL (mux 1, 576 MHz on this board), divide by 2 = 288 MHz. Conservative; Linux assigns
     * 400/400/300 MHz from CPLL. [7:6]/[15:14] mux, [4:0]/[12:8] div-1.
     */
    WrMask(Cru, CRU_SEL(48), 0xDFDF, (1UL << 6) | 1 | (1UL << 14) | (1UL << 8));   /* rkvdec_pre, cabac */
    WrMask(Cru, CRU_SEL(49), 0x00DF, (1UL << 6) | 1);                              /* vdec core */
    WrMask(Cru, CRU_SEL(50), 0x00DF, (1UL << 6) | 1);                              /* vpu_pre */
    Log("after clock select: sel48 %08lx sel49 %08lx sel50 %08lx", Rd(Cru, CRU_SEL(48)), Rd(Cru, CRU_SEL(49)),
        Rd(Cru, CRU_SEL(50)));

    /* Ungate (0 = clock running). */
    WrMask(Cru, CRU_GATE(6), (1UL << 0) | (1UL << 1) | (1UL << 2) | (1UL << 5), 0);
    WrMask(Cru, CRU_GATE(11), (1UL << 0) | (1UL << 8), 0);
    WrMask(Cru, CRU_GATE(23), 0xF, 0);
    WrMask(Cru, CRU_GATE(24), 0xF, 0);
    /* Deassert the vcodec and vdec resets (160..169). */
    WrMask(Cru, CRU_RST(10), 0x3FF, 0);
    Delay(5);
    Log("after ungate: gate6 %08lx gate11 %08lx gate23 %08lx gate24 %08lx softrst10 %08lx", Rd(Cru, CRU_GATE(6)),
        Rd(Cru, CRU_GATE(11)), Rd(Cru, CRU_GATE(23)), Rd(Cru, CRU_GATE(24)), Rd(Cru, CRU_RST(10)));
}

VOID
NTAPI
DriverUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    PHYSICAL_ADDRESS Address;
    PUCHAR Grf, Cru, Vdec, Vpu;
    ULONG Stage;

    UNREFERENCED_PARAMETER(DriverObject);

    Stage = ReadStage(RegistryPath);
    Log("---- rkvdecprobe stage %lu", Stage);
    Address.QuadPart = GRF_BASE;
    Grf = MmMapIoSpace(Address, 0x1000, MmNonCached);
    Address.QuadPart = CRU_BASE;
    Cru = MmMapIoSpace(Address, 0x1000, MmNonCached);
    if (Grf == NULL || Cru == NULL)
    {
        Log("cannot map GRF/CRU");
        return STATUS_UNSUCCESSFUL;
    }

    Log("reading GRF/CRU (safe reads)");
    DumpCru(Cru, Grf);

    if (Stage == 1 || Stage >= 3)
    {
        Log("stage 1: enabling clocks, clearing bus idle, deasserting resets");
        EnableBlocks(Cru, Grf);
        DumpCru(Cru, Grf);
    }

    if (Stage >= 2)
    {
        Address.QuadPart = VDEC_BASE;
        Vdec = MmMapIoSpace(Address, VDEC_SIZE, MmNonCached);
        Address.QuadPart = VPU_BASE;
        Vpu = MmMapIoSpace(Address, VPU_SIZE, MmNonCached);
        if (Vdec == NULL || Vpu == NULL)
        {
            Log("cannot map vdec/vpu");
            return STATUS_UNSUCCESSFUL;
        }
        Log("stage 2: reading RKVDEC id register (0xff360000) next - a hang here means the block is not reachable");
        Log("RKVDEC reg00 (id) %08lx", Rd(Vdec, 0x000));
        Log("RKVDEC reg01 (interrupt) %08lx", Rd(Vdec, 0x004));
        Log("RKVDEC reg02 %08lx reg03 %08lx", Rd(Vdec, 0x008), Rd(Vdec, 0x00C));
        Log("RKVDEC iommu0 regs: dte %08lx status %08lx cmd %08lx", Rd(Vdec, 0x480), Rd(Vdec, 0x484), Rd(Vdec, 0x488));
        Log("VPU reading id (0xff350000+0x0) next");
        Log("VPU +0x000 %08lx +0x400 %08lx +0x404 %08lx", Rd(Vpu, 0x000), Rd(Vpu, 0x400), Rd(Vpu, 0x404));
        Log("VPU iommu: dte %08lx status %08lx", Rd(Vpu, 0x800), Rd(Vpu, 0x804));
        Log("probe done");
    }
    return STATUS_UNSUCCESSFUL;
}
