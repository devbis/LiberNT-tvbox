/*
 * PROJECT:         LiberNT Rockchip RK3328 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         RK3328 I2S0, PL330 DMA and DesignWare HDMI audio path
 * COPYRIGHT:       Copyright 2026 LiberNT contributors
 *
 * Audio path: WaveRT ring buffer -> PL330 DMAC channel 0 (cyclic microcode,
 * no interrupts) -> I2S0 TX FIFO -> DesignWare HDMI I2S input -> HDMI link.
 *
 * Register layouts follow the Linux rockchip_i2s, pl330, clk-rk3328 and
 * dw-hdmi drivers. Nothing here has been run on hardware yet, so the driver
 * prints its state to the debug serial port (UART) at the key steps.
 */

#include "private.h"

/* Plain DbgPrint is filtered out here (INFO level); LiberNT traces use DPFLTR_DEFAULT_ID at ERROR level. */
#define LOG(...) DbgPrintEx(101, 0, "RK3328HDMI: " __VA_ARGS__)

/* ---- CRU (RK3328) ----------------------------------------------------- */
#define CRU_CPLL_CON0           0x40
#define CRU_GPLL_CON0           0x60
#define CRU_MODE_CON            0x80
#define CRU_CLKSEL(n)           (0x100 + 4 * (n))
#define CRU_CLKGATE(n)          (0x200 + 4 * (n))
#define CRU_XTAL_HZ             24000000ULL
#define CRU_HIWORD(mask, val)   (((ULONG)(mask) << 16) | ((ULONG)(val) & (mask)))

/* ---- I2S0 (rockchip,rk3066-i2s) ------------------------------------- */
#define I2S_TXCR                0x00
#define I2S_RXCR                0x04
#define I2S_CKR                 0x08
#define I2S_FIFOLR              0x0c
#define I2S_DMACR               0x10
#define I2S_INTCR               0x14
#define I2S_INTSR               0x18
#define I2S_XFER                0x1c
#define I2S_CLR                 0x20
#define I2S_TXDR                0x24
#define I2S_TXCR_VDW16          (15u << 0)
#define I2S_DMACR_TDE           (1u << 8)
#define I2S_DMACR_TDL16         (16u << 0)
#define I2S_XFER_TXS            (1u << 0)
#define I2S_XFER_RXS            (1u << 1)
#define I2S_CLR_TXC             (1u << 0)
#define I2S_CLR_RXC             (1u << 1)

/* ---- PL330 DMAC ------------------------------------------------------- */
#define DMAC_DS                 0x000
#define DMAC_CS0                0x100
#define DMAC_SA0                0x400
#define DMAC_FSRC               0x034
#define DMAC_DA0                0x404
#define DMAC_DBGSTATUS          0xd00
#define DMAC_DBGCMD             0xd04
#define DMAC_DBGINST0           0xd08
#define DMAC_DBGINST1           0xd0c
#define DMAC_CR0                0xe00
#define DMAC_CR0_BOOT_MAN_NS    (1u << 2)
#define DMAC_DBG_BUSY           (1u << 0)
#define DMAC_CHANNEL            0

#define PL330_CCR_SRCINC        (1u << 0)
#define PL330_CCR_SRCNS         (1u << 9)
#define PL330_CCR_DSTNS         (1u << 23)
#define PL330_BURST_BEATS       8
#define PL330_BEAT_SIZE_LOG2    2          /* four bytes: one stereo S16 frame */
#define PL330_BURST_BYTES       (PL330_BURST_BEATS * 4)

/* ---- DesignWare HDMI TX (registers are 32-bit wide at reg * 4) ------ */
#define HDMI_FC_INVIDCONF       0x1000
#define HDMI_FC_INVIDCONF_HDMI  0x08
#define HDMI_FC_AUDICONF0       0x1025
#define HDMI_FC_AUDICONF1       0x1026
#define HDMI_FC_AUDICONF2       0x1027
#define HDMI_FC_AUDICONF3       0x1028
#define HDMI_FC_AUDSCONF        0x1063
#define HDMI_FC_AUDSCHNLS0      0x1067
#define HDMI_FC_AUDSCHNLS2      0x1069
#define HDMI_FC_AUDSCHNLS3      0x106a
#define HDMI_FC_AUDSCHNLS4      0x106b
#define HDMI_FC_AUDSCHNLS5      0x106c
#define HDMI_FC_AUDSCHNLS6      0x106d
#define HDMI_FC_AUDSCHNLS7      0x106e
#define HDMI_FC_AUDSCHNLS8      0x106f
#define HDMI_FC_DATAUTO3        0x10b7
#define HDMI_PHY_STAT0          0x3004
#define HDMI_PHY_HPD            0x02
#define HDMI_AUD_CONF0          0x3100
#define HDMI_AUD_CONF1          0x3101
#define HDMI_AUD_N1             0x3200
#define HDMI_AUD_N2             0x3201
#define HDMI_AUD_N3             0x3202
#define HDMI_AUD_CTS1           0x3203
#define HDMI_AUD_CTS2           0x3204
#define HDMI_AUD_CTS3           0x3205
#define HDMI_AUD_INPUTCLKFS     0x3206
#define HDMI_MC_CLKDIS          0x4001
#define HDMI_MC_SWRSTZ          0x4002
#define HDMI_AUD_CONF0_SW_RESET 0x80
#define HDMI_AUD_CONF0_I2S_SEL  0x20
#define HDMI_AUD_CONF0_I2S_EN0  0x01
#define HDMI_AUD_CONF1_W16      0x10
#define HDMI_AUD_INPUTCLKFS_64  0x04
#define HDMI_MC_AUDCLK_DISABLE  0x08
#define HDMI_MC_I2SSWRST_REQ    0x08
#define HDMI_FC_AUDIO_AUTO_MASK 0x03
#define HDMI_AUDIO_N_48KHZ      6144u

#define RK3328_HDMI_PERIOD_MS   10
#define RK3328_MCLK_HZ          6144000u   /* 128 * 48 kHz, as in the DT card */

static BOOLEAN
NodeHasCompatible(PFDT_DRIVER_TREE Tree, ULONG Node, PCSTR Compatible)
{
    ULONG Length;
    const VOID *List;

    if (Node == FDT_NO_NODE)
        return FALSE;

    List = FdtGetProperty(&Tree->Fdt, Node, "compatible", &Length);
    return FdtStringListContains(List, Length, Compatible);
}

static ULONG
ReadPhandleNode(PFDT_DRIVER_TREE Tree, const VOID *Property, ULONG Length)
{
    ULONGLONG Phandle;

    if (!Property || !FdtReadCells(Property, Length, 0, 1, &Phandle))
        return FDT_NO_NODE;
    return FdtDriverFindPhandle(Tree, (ULONG)Phandle);
}

static ULONG
Gcd(ULONG A, ULONG B)
{
    while (B)
    {
        ULONG T = A % B;
        A = B;
        B = T;
    }
    return A;
}


CRk3328HdmiAdapter::CRk3328HdmiAdapter()
    : m_TreeOpen(FALSE),
      m_I2s(NULL),
      m_I2sSize(0),
      m_I2sPhysical(0),
      m_Dmac(NULL),
      m_DmacSize(0),
      m_Cru(NULL),
      m_CruSize(0),
      m_HdmiTx(NULL),
      m_HdmiTxSize(0),
      m_DmaRequest(0),
      m_Microcode(NULL),
      m_DmaRunning(FALSE),
      m_DitherState(0),
      m_DmaRing(NULL),
      m_AudioBufferMdl(NULL),
      m_AudioBuffer(NULL),
      m_AudioBufferSize(0),
      m_NotificationCount(0),
      m_PeriodBytes(0),
      m_LastNotifiedPeriod(MAXULONG),
      m_NotificationEvent(NULL),
      m_StreamOpen(0),
      m_Running(0),
      m_Mute(0),
      m_JackPortEvents(NULL),
      m_SinkConnected(0),
      m_Shutdown(0)
{
    RtlZeroMemory(&m_Tree, sizeof(m_Tree));
    m_AudioBufferPhysical.QuadPart = 0;
    m_DmaRingPhysical.QuadPart = 0;
    m_MicrocodePhysical.QuadPart = 0;
    KeInitializeSpinLock(&m_EventLock);
    KeInitializeTimer(&m_PeriodTimer);
    KeInitializeDpc(&m_PeriodTimerDpc, PeriodDpc, this);
    for (ULONG Channel = 0; Channel < RK3328_HDMI_CHANNELS; ++Channel)
        m_VolumeLevel[Channel] = RK3328_HDMI_VOLUME_DEFAULT;
}

CRk3328HdmiAdapter::~CRk3328HdmiAdapter()
{
    Shutdown();
}

NTSTATUS
NTAPI
CRk3328HdmiAdapter::QueryInterface(REFIID InterfaceId, PVOID *Interface)
{
    if (!Interface)
        return STATUS_INVALID_PARAMETER;

    if (IsEqualGUIDAligned(InterfaceId, IID_IUnknown))
    {
        *Interface = static_cast<PUNKNOWN>(this);
        AddRef();
        return STATUS_SUCCESS;
    }

    *Interface = NULL;
    return STATUS_NOINTERFACE;
}

NTSTATUS
CRk3328HdmiAdapter::Initialize(PDEVICE_OBJECT DeviceObject, PDEVICE_OBJECT PhysicalDeviceObject)
{
    LARGE_INTEGER DueTime;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);
    if (!PhysicalDeviceObject)
        return STATUS_INVALID_PARAMETER;

    Status = OpenHardware(PhysicalDeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    m_SinkConnected = IsSinkConnected();
    LOG("initialized, HPD=%ld\n", m_SinkConnected);
    DumpState("init");
    DueTime.QuadPart = -static_cast<LONGLONG>(RK3328_HDMI_PERIOD_MS) * 10000;
    KeSetTimerEx(&m_PeriodTimer, DueTime, RK3328_HDMI_PERIOD_MS, &m_PeriodTimerDpc);
    return STATUS_SUCCESS;
}

ULONG
CRk3328HdmiAdapter::FindChildNamed(PFDT_DRIVER_TREE Tree, ULONG Parent, PCSTR Name)
{
    ULONG Child, NameLength;
    SIZE_T WantedLength = strlen(Name);

    if (Parent == FDT_NO_NODE)
        return FDT_NO_NODE;
    for (Child = FdtFirstChild(&Tree->Fdt, Parent); Child != FDT_NO_NODE;
         Child = FdtNextSibling(&Tree->Fdt, Child))
    {
        const CHAR *ChildName = FdtNodeName(&Tree->Fdt, Child, &NameLength);
        if (ChildName && NameLength == WantedLength && !memcmp(ChildName, Name, NameLength))
            return Child;
    }
    return FDT_NO_NODE;
}

ULONG
CRk3328HdmiAdapter::ReadSoundDai(PFDT_DRIVER_TREE Tree, ULONG Node, PCSTR Property)
{
    ULONG Length;
    const VOID *Value;

    if (Node == FDT_NO_NODE)
        return FDT_NO_NODE;
    Value = FdtGetProperty(&Tree->Fdt, Node, Property, &Length);
    return ReadPhandleNode(Tree, Value, Length);
}

NTSTATUS
CRk3328HdmiAdapter::OpenHardware(PDEVICE_OBJECT PhysicalDeviceObject)
{
    ULONG CpuLink, CodecLink, I2sNode, HdmiNode, DmacNode, CruNode;
    ULONG Length, RegSize;
    ULONGLONG Phandle, Request, Address;
    const VOID *Property;
    PHYSICAL_ADDRESS Low, High, Boundary;
    NTSTATUS Status;

    Status = FdtDriverOpen(PhysicalDeviceObject, &m_Tree);
    if (!NT_SUCCESS(Status))
    {
        LOG("FdtDriverOpen failed 0x%08lx\n", Status);
        return Status;
    }
    m_TreeOpen = TRUE;
    {
        ULONG NameLength;
        const CHAR *Name = FdtNodeName(&m_Tree.Fdt, m_Tree.Node, &NameLength);
        LOG("binding to node %.*s\n", Name ? (int)NameLength : 0, Name ? Name : "");
    }

    /* This driver binds to every simple-audio-card node; only the HDMI card is ours. */
    CpuLink = FindChildNamed(&m_Tree, m_Tree.Node, "simple-audio-card,cpu");
    CodecLink = FindChildNamed(&m_Tree, m_Tree.Node, "simple-audio-card,codec");
    I2sNode = ReadSoundDai(&m_Tree, CpuLink, "sound-dai");
    HdmiNode = ReadSoundDai(&m_Tree, CodecLink, "sound-dai");
    if (!NodeHasCompatible(&m_Tree, I2sNode, "rockchip,rk3328-i2s") ||
        !NodeHasCompatible(&m_Tree, HdmiNode, "rockchip,rk3328-dw-hdmi"))
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    /* dmas = <&dmac TX &dmac RX>: first request id is the playback line. */
    Property = FdtGetProperty(&m_Tree.Fdt, I2sNode, "dmas", &Length);
    if (!Property || !FdtReadCells(Property, Length, 0, 1, &Phandle) ||
        !FdtReadCells(Property, Length, 1, 1, &Request))
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    DmacNode = FdtDriverFindPhandle(&m_Tree, (ULONG)Phandle);
    m_DmaRequest = (ULONG)Request;
    if (!NodeHasCompatible(&m_Tree, DmacNode, "arm,pl330") || m_DmaRequest > 31)
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    /* The first clock of the I2S node comes from the CRU. */
    Property = FdtGetProperty(&m_Tree.Fdt, I2sNode, "clocks", &Length);
    CruNode = ReadPhandleNode(&m_Tree, Property, Length);
    if (!NodeHasCompatible(&m_Tree, CruNode, "rockchip,rk3328-cru"))
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_I2s = FdtDriverMapReg(&m_Tree, I2sNode, 0, &Address, &RegSize);
    m_I2sSize = RegSize;
    m_I2sPhysical = Address;
    if (!m_I2s || m_I2sSize < I2S_TXDR + sizeof(ULONG))
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    m_Dmac = FdtDriverMapReg(&m_Tree, DmacNode, 0, NULL, &RegSize);
    m_DmacSize = RegSize;
    if (!m_Dmac || m_DmacSize < 0x1000)
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    m_Cru = FdtDriverMapReg(&m_Tree, CruNode, 0, NULL, &RegSize);
    m_CruSize = RegSize;
    if (!m_Cru || m_CruSize < CRU_CLKGATE(16))
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    m_HdmiTx = FdtDriverMapReg(&m_Tree, HdmiNode, 0, NULL, &RegSize);
    m_HdmiTxSize = RegSize;
    if (!m_HdmiTx || m_HdmiTxSize <= (HDMI_MC_SWRSTZ + 1) * sizeof(ULONG))
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_DEVICE_CONFIGURATION_ERROR);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    /* DMAC microcode must be physically contiguous, below 4 GiB, and uncached. */
    Low.QuadPart = 0;
    High.QuadPart = 0xffffffffULL;
    Boundary.QuadPart = 0;
    m_Microcode = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, Low, High, Boundary, MmNonCached);
    if (!m_Microcode)
    {
        LOG("OpenHardware failed at line %d: 0x%08lx\n", __LINE__, (ULONG)STATUS_INSUFFICIENT_RESOURCES);
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Failure;
    }
    RtlZeroMemory(m_Microcode, PAGE_SIZE);
    m_MicrocodePhysical = MmGetPhysicalAddress(m_Microcode);

    LOG("i2s %p (phys 0x%I64x) dmac %p cru %p hdmi %p dma-req %lu\n",
        m_I2s, m_I2sPhysical, m_Dmac, m_Cru, m_HdmiTx, m_DmaRequest);
    return STATUS_SUCCESS;

Failure:
    CloseHardware();
    return Status;
}

VOID
CRk3328HdmiAdapter::CloseHardware()
{
    if (m_Microcode)
    {
        MmFreeContiguousMemory(m_Microcode);
        m_Microcode = NULL;
    }
    if (m_Tree.Io)
    {
        if (m_HdmiTx)
            m_Tree.Io->Unmap(m_HdmiTx, m_HdmiTxSize);
        if (m_Cru)
            m_Tree.Io->Unmap(m_Cru, m_CruSize);
        if (m_Dmac)
            m_Tree.Io->Unmap(m_Dmac, m_DmacSize);
        if (m_I2s)
            m_Tree.Io->Unmap(m_I2s, m_I2sSize);
    }
    m_HdmiTx = NULL;
    m_HdmiTxSize = 0;
    m_Cru = NULL;
    m_CruSize = 0;
    m_Dmac = NULL;
    m_DmacSize = 0;
    m_I2s = NULL;
    m_I2sSize = 0;
    if (m_TreeOpen)
    {
        FdtDriverClose(&m_Tree);
        m_TreeOpen = FALSE;
    }
}

/* ---- register helpers ------------------------------------------------- */

ULONG
CRk3328HdmiAdapter::ReadI2s(ULONG Offset) const
{
    if (!m_I2s || Offset + sizeof(ULONG) > m_I2sSize)
        return 0;
    return READ_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_I2s) + Offset));
}

VOID
CRk3328HdmiAdapter::WriteI2s(ULONG Offset, ULONG Value) const
{
    if (m_I2s && Offset + sizeof(ULONG) <= m_I2sSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_I2s) + Offset), Value);
}

ULONG
CRk3328HdmiAdapter::ReadDmac(ULONG Offset) const
{
    if (!m_Dmac || Offset + sizeof(ULONG) > m_DmacSize)
        return 0;
    return READ_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Dmac) + Offset));
}

VOID
CRk3328HdmiAdapter::WriteDmac(ULONG Offset, ULONG Value) const
{
    if (m_Dmac && Offset + sizeof(ULONG) <= m_DmacSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Dmac) + Offset), Value);
}

ULONG
CRk3328HdmiAdapter::ReadCru(ULONG Offset) const
{
    if (!m_Cru || Offset + sizeof(ULONG) > m_CruSize)
        return 0;
    return READ_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Cru) + Offset));
}

VOID
CRk3328HdmiAdapter::WriteCru(ULONG Offset, ULONG Value) const
{
    if (m_Cru && Offset + sizeof(ULONG) <= m_CruSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Cru) + Offset), Value);
}

UCHAR
CRk3328HdmiAdapter::ReadHdmi(ULONG Reg) const
{
    ULONG Offset = Reg * sizeof(ULONG);

    if (!m_HdmiTx || Offset + sizeof(ULONG) > m_HdmiTxSize)
        return 0;
    return (UCHAR)READ_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_HdmiTx) + Offset));
}

VOID
CRk3328HdmiAdapter::WriteHdmi(UCHAR Value, ULONG Reg) const
{
    ULONG Offset = Reg * sizeof(ULONG);

    if (m_HdmiTx && Offset + sizeof(ULONG) <= m_HdmiTxSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_HdmiTx) + Offset), Value);
}

/* Output rate of an integer-mode RK3328 PLL; 0 if the PLL is not usable. */
ULONG
CRk3328HdmiAdapter::PllRate(ULONG ConOffset) const
{
    ULONG Con0 = ReadCru(ConOffset);
    ULONG Con1 = ReadCru(ConOffset + 4);
    ULONG FbDiv = Con0 & 0xfff;
    ULONG PostDiv1 = (Con0 >> 12) & 0x7;
    ULONG PostDiv2 = (Con1 >> 6) & 0x7;
    ULONG RefDiv = Con1 & 0x3f;

    if (!FbDiv || !PostDiv1 || !PostDiv2 || !RefDiv)
        return 0;
    return (ULONG)((CRU_XTAL_HZ * FbDiv) / RefDiv / PostDiv1 / PostDiv2);
}

/* ---- clocks ----------------------------------------------------------- */

VOID
CRk3328HdmiAdapter::ProgramClocks()
{
    ULONG PllHz = PllRate(CRU_GPLL_CON0);
    ULONG Div, Fin, G, Num, Den;

    /* Ungate ACLK_DMAC, HCLK_I2S0_8CH (CON15 bits 1, 3) and the I2S0 clock chain (CON1 bits 1..3). */
    WriteCru(CRU_CLKGATE(15), CRU_HIWORD((1u << 1) | (1u << 3), 0));
    WriteCru(CRU_CLKGATE(1), CRU_HIWORD((1u << 1) | (1u << 2) | (1u << 3), 0));

    if (!PllHz)
    {
        LOG("GPLL is not running, I2S0 MCLK not programmed\n");
        return;
    }

    /*
     * MCLK = 6.144 MHz from the fractional divider. The fractional divider
     * needs its input at least 20x the output, so pre-divide GPLL first.
     */
    Div = PllHz / (RK3328_MCLK_HZ * 20u);
    if (Div < 1)
        Div = 1;
    if (Div > 128)
        Div = 128;
    Fin = PllHz / Div;
    G = Gcd(RK3328_MCLK_HZ, Fin);
    Num = RK3328_MCLK_HZ / G;
    Den = Fin / G;
    while (Num > 0xffff || Den > 0xffff)
    {
        Num >>= 1;
        Den >>= 1;
    }
    if (!Num || Num >= Den)
    {
        LOG("cannot derive 6.144 MHz from GPLL %lu Hz\n", PllHz);
        return;
    }

    /* CLKSEL6: bit 15 GPLL, [6:0] div-1, [9:8] i2s0_pre = fractional. CLKSEL7: frac num/den. */
    WriteCru(CRU_CLKSEL(7), (Num << 16) | Den);
    WriteCru(CRU_CLKSEL(6), CRU_HIWORD(0x8000 | 0x7f | 0x300, 0x8000 | (Div - 1) | (1u << 8)));
    KeStallExecutionProcessor(100);
    LOG("MCLK 6.144 MHz: GPLL %lu Hz, div %lu, frac %lu/%lu\n", PllHz, Div, Num, Den);
}

/* ---- PL330 microcode -------------------------------------------------- */

/*
 * Cyclic memory-to-I2S transfer:
 *   DMAMOV CCR/DAR; DMAFLUSHP
 *   RK3328_HDMI_RING_PASSES times {
 *     DMAMOV SAR, buffer
 *     for (lc0 = size / 8192) for (lc1 = 256) { DMAWFP B; DMALDB; DMASTPB }
 *   }
 * No interrupt is used; the position is read back from the channel SAR.
 */
ULONG
CRk3328HdmiAdapter::BuildMicrocode(PUCHAR Code) const
{
    BOOLEAN NonSecure = (ReadDmac(DMAC_CR0) & DMAC_CR0_BOOT_MAN_NS) != 0;
    ULONG Ccr, Off = 0, Jump, Lp0Start, Lp1Start, Pass;
    ULONG Outer = m_AudioBufferSize / RK3328_HDMI_BUFFER_GRANULE;
    ULONG SrcAddr = (ULONG)DmaSourcePhysical();
    ULONG DstAddr = (ULONG)(m_I2sPhysical + I2S_TXDR);

    Ccr = PL330_CCR_SRCINC |
          (PL330_BEAT_SIZE_LOG2 << 1) | ((PL330_BURST_BEATS - 1) << 4) |
          (PL330_BEAT_SIZE_LOG2 << 15) | ((PL330_BURST_BEATS - 1) << 18);
    if (NonSecure)
        Ccr |= PL330_CCR_SRCNS | PL330_CCR_DSTNS;

#define EMIT_MOV(Reg, Val) \
    do { Code[Off++] = 0xbc; Code[Off++] = (Reg); \
         Code[Off++] = (UCHAR)(Val); Code[Off++] = (UCHAR)((Val) >> 8); \
         Code[Off++] = (UCHAR)((Val) >> 16); Code[Off++] = (UCHAR)((Val) >> 24); } while (0)

    EMIT_MOV(0x01, Ccr);                                  /* CCR */
    EMIT_MOV(0x02, DstAddr);                              /* DAR */
    Code[Off++] = 0x35;                                   /* DMAFLUSHP */
    Code[Off++] = (UCHAR)(m_DmaRequest << 3);

    /*
     * The DMAC faulted (undefined instruction, FSRC=1) on the DMALPEND-forever
     * that closed the ring loop once the first pass finished (seen on hardware:
     * CPC at the DMALPFE, LC0=LC1=0, SAR at the ring end). So the ring is
     * unrolled: every copy reloads SAR and plays one full ring pass. The page
     * holds ~200 copies (about a minute); the DPC restarts the channel after that.
     */
    for (Pass = 0; Pass < RK3328_HDMI_RING_PASSES; ++Pass)
    {
        Lp0Start = 0;
        EMIT_MOV(0x00, SrcAddr);                          /* SAR */
        Code[Off++] = 0x20;                               /* DMALP lc0 */
        Code[Off++] = (UCHAR)(Outer - 1);
        Lp0Start = Off;
        Code[Off++] = 0x22;                               /* DMALP lc1 */
        Code[Off++] = 255;
        Lp1Start = Off;
        Code[Off++] = 0x32;                               /* DMAWFP B, periph */
        Code[Off++] = (UCHAR)(m_DmaRequest << 3);
        Code[Off++] = 0x07;                               /* DMALDB */
        Code[Off++] = 0x2b;                               /* DMASTPB */
        Code[Off++] = (UCHAR)(m_DmaRequest << 3);
        Jump = Off;
        Code[Off++] = 0x3c;                               /* DMALPEND lc1 (counted) */
        Code[Off++] = (UCHAR)(Jump - Lp1Start);
        Jump = Off;
        Code[Off++] = 0x38;                               /* DMALPEND lc0 (counted) */
        Code[Off++] = (UCHAR)(Jump - Lp0Start);
    }
    Code[Off++] = 0x00;                                   /* DMAEND */
#undef EMIT_MOV
    return Off;
}

BOOLEAN
CRk3328HdmiAdapter::StartDma()
{
    BOOLEAN NonSecure = (ReadDmac(DMAC_CR0) & DMAC_CR0_BOOT_MAN_NS) != 0;
    ULONG Length = BuildMicrocode(reinterpret_cast<PUCHAR>(m_Microcode));
    ULONG Spin;

    if (m_DmaRing)
        CopyToDmaRing(0, m_AudioBufferSize);
    KeMemoryBarrier();
    LOG("DMAC start: %s manager, %lu microcode bytes @ 0x%I64x, buffer 0x%I64x size %lu\n",
        NonSecure ? "non-secure" : "secure", Length, m_MicrocodePhysical.QuadPart,
        DmaSourcePhysical(), m_AudioBufferSize);

    for (Spin = 0; Spin < 1000 && (ReadDmac(DMAC_DBGSTATUS) & DMAC_DBG_BUSY); ++Spin)
        KeStallExecutionProcessor(10);
    if (ReadDmac(DMAC_DBGSTATUS) & DMAC_DBG_BUSY)
    {
        LOG("DMAC debug interface stuck busy\n");
        return FALSE;
    }

    /* DMAGO channel 0, executed through the debug interface as manager. */
    WriteDmac(DMAC_DBGINST0, ((0xa0u | (NonSecure ? 2u : 0u)) << 16) | (DMAC_CHANNEL << 24));
    WriteDmac(DMAC_DBGINST1, (ULONG)m_MicrocodePhysical.QuadPart);
    WriteDmac(DMAC_DBGCMD, 0);
    m_DmaRunning = TRUE;
    KeStallExecutionProcessor(200);
    LOG("DMAC after GO: DS=0x%08lx CS0=0x%08lx SA0=0x%08lx\n",
        ReadDmac(DMAC_DS), ReadDmac(DMAC_CS0), ReadDmac(DMAC_SA0));
    return TRUE;
}

VOID
CRk3328HdmiAdapter::StopDma()
{
    ULONG Spin;

    if (!m_Dmac || !m_DmaRunning)
        return;

    /* DMAKILL channel 0 through the debug interface. */
    for (Spin = 0; Spin < 1000 && (ReadDmac(DMAC_DBGSTATUS) & DMAC_DBG_BUSY); ++Spin)
        KeStallExecutionProcessor(10);
    WriteDmac(DMAC_DBGINST0, (0x01u << 16) | (DMAC_CHANNEL << 8) | 1u);
    WriteDmac(DMAC_DBGINST1, 0);
    WriteDmac(DMAC_DBGCMD, 0);
    for (Spin = 0; Spin < 1000 && (ReadDmac(DMAC_CS0) & 0xf) != 0; ++Spin)
        KeStallExecutionProcessor(10);
    m_DmaRunning = FALSE;
}

ULONGLONG
CRk3328HdmiAdapter::DmaSourcePhysical() const
{
    return static_cast<ULONGLONG>(m_DmaRing ? m_DmaRingPhysical.QuadPart : m_AudioBufferPhysical.QuadPart);
}

/*
 * The I2S/HDMI path has no gain stage, and PortCls writes the cached client ring from
 * another CPU while the DMAC reads DRAM. So the DMAC reads a private uncached ring instead:
 * every DPC the window just ahead of the DMA read pointer is copied from the client ring
 * (with the volume applied, 6 dB per step), so the DMAC always fetches data that reached DRAM
 * and the client's ring is never written. The window is re-copied every DPC on purpose:
 * anything the client writes more than one DPC before the DMAC needs it still gets through.
 */
VOID
CRk3328HdmiAdapter::CopyToDmaRing(ULONG Start, ULONG Length)
{
    ULONG Size = m_AudioBufferSize, Left, Right;
    PUCHAR Src = static_cast<PUCHAR>(m_AudioBuffer), Dst = static_cast<PUCHAR>(m_DmaRing);

    if (!Src || !Dst || !Size)
        return;
    Left = (ULONG)(-InterlockedCompareExchange(&m_VolumeLevel[0], 0, 0)) / RK3328_HDMI_VOLUME_STEP;
    Right = (ULONG)(-InterlockedCompareExchange(&m_VolumeLevel[RK3328_HDMI_CHANNELS > 1 ? 1 : 0], 0, 0)) / RK3328_HDMI_VOLUME_STEP;
    Left += RK3328_HDMI_OUTPUT_HEADROOM_STEPS;
    Right += RK3328_HDMI_OUTPUT_HEADROOM_STEPS;
    if (InterlockedCompareExchange(&m_Mute, 0, 0))
        Left = Right = 31;
    Start = (Start & ~3u) % Size;
    if (Length > Size)
        Length = Size;
    while (Length)
    {
        ULONG Span = (Start + Length <= Size) ? Length : Size - Start;

        if (!Left && !Right)
        {
            RtlCopyMemory(Dst + Start, Src + Start, Span);
        }
        else
        {
            const LONG *In = reinterpret_cast<const LONG *>(Src + Start);
            LONG *Out = reinterpret_cast<LONG *>(Dst + Start);
            ULONG Words = Span / 4;
            BOOLEAN ZeroL = Left >= 15, ZeroR = Right >= 15;
            ULONG ShL = ZeroL ? 15 : Left, ShR = ZeroR ? 15 : Right;
            ULONG Rng = m_DitherState ? m_DitherState : 0x2545f491u;

            /*
             * Attenuate with rounding and TPDF dither (zero stays zero): plain truncation turns
             * the quiet tail of a fade-out into correlated stair-step noise that sounds like bubbling.
             */
            for (ULONG i = 0; i < Words; ++i)
            {
                LONG W = In[i];
                LONG Lo = (LONG)(SHORT)W, Hi = (LONG)(SHORT)(W >> 16);
                LONG OutLo = 0, OutHi = 0;

                if (Lo && !ZeroL)
                {
                    LONG D;

                    Rng ^= Rng << 13; Rng ^= Rng >> 17; Rng ^= Rng << 5;
                    D = (LONG)((Rng & ((1u << ShL) - 1)) + ((Rng >> 16) & ((1u << ShL) - 1))) - (LONG)((1u << ShL) - 1);
                    OutLo = (Lo + D + (LONG)(1u << (ShL - 1))) >> ShL;
                }
                if (Hi && !ZeroR)
                {
                    LONG D;

                    Rng ^= Rng << 13; Rng ^= Rng >> 17; Rng ^= Rng << 5;
                    D = (LONG)((Rng & ((1u << ShR) - 1)) + ((Rng >> 16) & ((1u << ShR) - 1))) - (LONG)((1u << ShR) - 1);
                    OutHi = (Hi + D + (LONG)(1u << (ShR - 1))) >> ShR;
                }
                Out[i] = (LONG)(((ULONG)OutHi << 16) | ((ULONG)OutLo & 0xffff));
            }
            m_DitherState = Rng;
        }
        Start = 0;
        Length -= Span;
    }
    KeMemoryBarrier();
}

VOID
CRk3328HdmiAdapter::ApplyGain()
{
    ULONG Size = m_AudioBufferSize, Pos;

    if (!m_DmaRunning || !m_AudioBuffer || !Size || !m_DmaRing)
        return;
    Pos = ReadDmac(DMAC_SA0) - (ULONG)DmaSourcePhysical();
    if (Pos >= Size)
        Pos = 0;
    Pos &= ~3u;
    CopyToDmaRing(Pos, RK3328_HDMI_GAIN_LOOKAHEAD);
}

/* The microcode ends after RK3328_HDMI_RING_PASSES ring passes (or faults): start it again. */
VOID
CRk3328HdmiAdapter::RestartDmaIfStopped()
{
    ULONG State;

    if (!m_Dmac || !m_DmaRunning)
        return;
    State = ReadDmac(DMAC_CS0) & 0xf;
    if (State != 0 && State != 0xf)
        return;
    LOG("DMAC channel stopped (CS0=0x%08lx, FSRC=0x%08lx): restarting\n", ReadDmac(DMAC_CS0), ReadDmac(DMAC_FSRC));
    StopDma();
    StartDma();
}

/* ---- audio path ------------------------------------------------------- */

NTSTATUS
CRk3328HdmiAdapter::ProgramAudioPath()
{
    if (!m_AudioBuffer || !m_AudioBufferSize || !m_PeriodBytes ||
        (m_AudioBufferSize % RK3328_HDMI_BUFFER_GRANULE))
        return STATUS_INVALID_DEVICE_STATE;

    ProgramClocks();

    /* HDMI side first: the sink must see valid N/CTS and infoframes before samples. */
    if (!(ReadHdmi(HDMI_FC_INVIDCONF) & HDMI_FC_INVIDCONF_HDMI))
    {
        LOG("HDMI TX was in DVI mode (FC_INVIDCONF=0x%02x); switching to HDMI mode\n",
            ReadHdmi(HDMI_FC_INVIDCONF));
        WriteHdmi(ReadHdmi(HDMI_FC_INVIDCONF) | HDMI_FC_INVIDCONF_HDMI, HDMI_FC_INVIDCONF);
    }
    WriteHdmi(ReadHdmi(HDMI_MC_CLKDIS) | HDMI_MC_AUDCLK_DISABLE, HDMI_MC_CLKDIS);
    WriteHdmi(HDMI_AUD_CONF0_SW_RESET, HDMI_AUD_CONF0);
    WriteHdmi((UCHAR)~HDMI_MC_I2SSWRST_REQ, HDMI_MC_SWRSTZ);
    WriteHdmi(HDMI_AUD_INPUTCLKFS_64, HDMI_AUD_INPUTCLKFS);
    WriteHdmi(HDMI_AUD_CONF0_I2S_SEL | HDMI_AUD_CONF0_I2S_EN0, HDMI_AUD_CONF0);
    WriteHdmi(HDMI_AUD_CONF1_W16, HDMI_AUD_CONF1);

    /* 48 kHz LPCM; CTS is generated by the HDMI block from the TMDS clock. */
    WriteHdmi(0, HDMI_AUD_CTS3);
    WriteHdmi(0, HDMI_AUD_CTS2);
    WriteHdmi(0, HDMI_AUD_CTS1);
    WriteHdmi((UCHAR)((HDMI_AUDIO_N_48KHZ >> 16) & 0x0f), HDMI_AUD_N3);
    WriteHdmi((UCHAR)((HDMI_AUDIO_N_48KHZ >> 8) & 0xff), HDMI_AUD_N2);
    WriteHdmi((UCHAR)(HDMI_AUDIO_N_48KHZ & 0xff), HDMI_AUD_N1);

    WriteHdmi(ReadHdmi(HDMI_FC_AUDSCONF) & ~0x01, HDMI_FC_AUDSCONF); /* packet layout 0 */
    WriteHdmi(0x10, HDMI_FC_AUDICONF0); /* two channels, refer to stream header */
    WriteHdmi(0, HDMI_FC_AUDICONF1);
    WriteHdmi(0, HDMI_FC_AUDICONF2);    /* stereo channel allocation */
    WriteHdmi(0, HDMI_FC_AUDICONF3);
    WriteHdmi(0x01, HDMI_FC_AUDSCHNLS0);
    WriteHdmi(0x02, HDMI_FC_AUDSCHNLS2);
    WriteHdmi(0x22, HDMI_FC_AUDSCHNLS3);
    WriteHdmi(0x22, HDMI_FC_AUDSCHNLS4);
    WriteHdmi(0x11, HDMI_FC_AUDSCHNLS5);
    WriteHdmi(0x11, HDMI_FC_AUDSCHNLS6);
    WriteHdmi(0x32, HDMI_FC_AUDSCHNLS7);
    WriteHdmi(0xdb, HDMI_FC_AUDSCHNLS8);
    WriteHdmi(ReadHdmi(HDMI_FC_DATAUTO3) | HDMI_FC_AUDIO_AUTO_MASK, HDMI_FC_DATAUTO3);

    /* I2S0 master, 6.144 MHz MCLK / 2 = 3.072 MHz BCLK, 64 BCLK per LRCK, 16-bit I2S. */
    WriteI2s(I2S_XFER, 0);
    WriteI2s(I2S_CLR, I2S_CLR_TXC | I2S_CLR_RXC);
    for (ULONG Spin = 0; Spin < 100 && ReadI2s(I2S_CLR); ++Spin)
        KeStallExecutionProcessor(10);
    WriteI2s(I2S_CKR, ((2u - 1) << 16) | ((64u - 1) << 8) | (64u - 1));
    WriteI2s(I2S_TXCR, I2S_TXCR_VDW16);
    WriteI2s(I2S_RXCR, I2S_TXCR_VDW16);
    WriteI2s(I2S_INTCR, 0);
    WriteI2s(I2S_DMACR, I2S_DMACR_TDL16);

    if (!StartDma())
        return STATUS_DEVICE_NOT_READY;

    WriteI2s(I2S_DMACR, I2S_DMACR_TDL16 | I2S_DMACR_TDE);
    WriteI2s(I2S_XFER, I2S_XFER_TXS | I2S_XFER_RXS);

    if (!InterlockedCompareExchange(&m_Mute, 0, 0))
        WriteHdmi(ReadHdmi(HDMI_MC_CLKDIS) & ~HDMI_MC_AUDCLK_DISABLE, HDMI_MC_CLKDIS);
    m_LastNotifiedPeriod = MAXULONG;
    KeStallExecutionProcessor(2000);
    DumpState("stream started");
    return STATUS_SUCCESS;
}

VOID
CRk3328HdmiAdapter::DisableAudioPath()
{
    /*
     * Stop gracefully: let a few milliseconds of digital silence reach the sink first, so it does
     * not see the sample packets and the audio clock vanish in the middle of a signal (a pop).
     */
    if (m_DmaRunning && m_DmaRing && m_AudioBufferSize)
    {
        RtlZeroMemory(m_DmaRing, m_AudioBufferSize);
        KeMemoryBarrier();
        KeStallExecutionProcessor(20000);
    }
    if (m_HdmiTx)
    {
        WriteHdmi(ReadHdmi(HDMI_MC_CLKDIS) | HDMI_MC_AUDCLK_DISABLE, HDMI_MC_CLKDIS);
        WriteHdmi(0, HDMI_AUD_CONF0);
    }
    if (m_I2s)
    {
        WriteI2s(I2S_DMACR, I2S_DMACR_TDL16);
        WriteI2s(I2S_XFER, 0);
        KeStallExecutionProcessor(150);
        WriteI2s(I2S_CLR, I2S_CLR_TXC | I2S_CLR_RXC);
    }
    StopDma();
    InterlockedExchange(&m_Running, 0);
}

VOID
CRk3328HdmiAdapter::DumpState(PCSTR Reason) const
{
    LOG("--- %s ---\n", Reason);
    LOG("HDMI: INVIDCONF=%02x PHY_STAT0=%02x CLKDIS=%02x AUD_CONF0=%02x CONF1=%02x N=%02x%02x%02x "
        "CTS=%02x%02x%02x CLKFS=%02x DATAUTO3=%02x AUDICONF0=%02x\n",
        ReadHdmi(HDMI_FC_INVIDCONF), ReadHdmi(HDMI_PHY_STAT0), ReadHdmi(HDMI_MC_CLKDIS),
        ReadHdmi(HDMI_AUD_CONF0), ReadHdmi(HDMI_AUD_CONF1),
        ReadHdmi(HDMI_AUD_N3), ReadHdmi(HDMI_AUD_N2), ReadHdmi(HDMI_AUD_N1),
        ReadHdmi(HDMI_AUD_CTS3), ReadHdmi(HDMI_AUD_CTS2), ReadHdmi(HDMI_AUD_CTS1),
        ReadHdmi(HDMI_AUD_INPUTCLKFS), ReadHdmi(HDMI_FC_DATAUTO3), ReadHdmi(HDMI_FC_AUDICONF0));
    LOG("I2S: TXCR=%08lx CKR=%08lx FIFOLR=%08lx DMACR=%08lx XFER=%08lx INTSR=%08lx\n",
        ReadI2s(I2S_TXCR), ReadI2s(I2S_CKR), ReadI2s(I2S_FIFOLR), ReadI2s(I2S_DMACR),
        ReadI2s(I2S_XFER), ReadI2s(I2S_INTSR));
    LOG("DMAC: DS=%08lx CS0=%08lx SA0=%08lx DA0=%08lx CR0=%08lx\n",
        ReadDmac(DMAC_DS), ReadDmac(DMAC_CS0), ReadDmac(DMAC_SA0), ReadDmac(DMAC_DA0),
        ReadDmac(DMAC_CR0));
    LOG("CRU: GPLL=%lu CPLL=%lu MODE=%08lx SEL6=%08lx SEL7=%08lx GATE1=%08lx GATE15=%08lx\n",
        PllRate(CRU_GPLL_CON0), PllRate(CRU_CPLL_CON0), ReadCru(CRU_MODE_CON),
        ReadCru(CRU_CLKSEL(6)), ReadCru(CRU_CLKSEL(7)), ReadCru(CRU_CLKGATE(1)),
        ReadCru(CRU_CLKGATE(15)));
}

/* ---- stream and port plumbing ----------------------------------------- */

NTSTATUS
CRk3328HdmiAdapter::RegisterJackEventPort(PPORTEVENTS PortEvents)
{
    PVOID Previous;

    if (!PortEvents || InterlockedCompareExchange(&m_Shutdown, 0, 0))
        return STATUS_INVALID_DEVICE_STATE;
    PortEvents->AddRef();
    Previous = InterlockedCompareExchangePointer(
        reinterpret_cast<PVOID volatile *>(&m_JackPortEvents), PortEvents, NULL);
    if (Previous)
    {
        PortEvents->Release();
        return Previous == PortEvents ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

BOOLEAN
CRk3328HdmiAdapter::ClaimStream()
{
    return !InterlockedCompareExchange(&m_Shutdown, 0, 0) &&
           InterlockedCompareExchange(&m_StreamOpen, 1, 0) == 0;
}

VOID
CRk3328HdmiAdapter::ReleaseStream()
{
    SetStreamState(KSSTATE_STOP);
    InterlockedExchange(&m_StreamOpen, 0);
}

NTSTATUS
CRk3328HdmiAdapter::AllocateBuffer(
    PPORTWAVERTSTREAM PortStream,
    ULONG NotificationCount,
    ULONG RequestedSize,
    PMDL *AudioBufferMdl,
    ULONG *ActualSize,
    ULONG *OffsetFromFirstPage,
    MEMORY_CACHING_TYPE *CacheType)
{
    PHYSICAL_ADDRESS LowAddress, HighAddress;
    PMDL Mdl;
    PVOID Buffer;
    PHYSICAL_ADDRESS Physical;
    ULONG Size;

    if (!PortStream || !AudioBufferMdl || !ActualSize || !OffsetFromFirstPage || !CacheType)
        return STATUS_INVALID_PARAMETER;
    if (InterlockedCompareExchange(&m_Shutdown, 0, 0))
        return STATUS_DEVICE_REMOVED;
    if (m_AudioBufferMdl)
        return STATUS_DEVICE_BUSY;
    if (NotificationCount < 2 || NotificationCount > 64 ||
        RequestedSize < NotificationCount * RK3328_HDMI_BLOCK_ALIGN ||
        RequestedSize > RK3328_HDMI_MAX_BUFFER_SIZE)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* The DMAC microcode moves whole 8 KiB passes, so round the ring up to that. */
    Size = (RequestedSize + RK3328_HDMI_BUFFER_GRANULE - 1) & ~(RK3328_HDMI_BUFFER_GRANULE - 1);
    if (Size > RK3328_HDMI_MAX_BUFFER_SIZE)
        return STATUS_INVALID_PARAMETER;

    LowAddress.QuadPart = 0;
    HighAddress.QuadPart = 0xffffffffULL;
    Mdl = PortStream->AllocateContiguousPagesForMdl(LowAddress, HighAddress, Size);
    if (!Mdl)
        return STATUS_INSUFFICIENT_RESOURCES;
    Buffer = PortStream->MapAllocatedPages(Mdl, MmNonCached);
    if (!Buffer)
    {
        PortStream->FreePagesFromMdl(Mdl);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Physical = PortStream->GetPhysicalPageAddress(Mdl, 0);
    if (Physical.QuadPart + Size - 1 > HighAddress.QuadPart)
    {
        PortStream->UnmapAllocatedPages(Buffer, Mdl);
        PortStream->FreePagesFromMdl(Mdl);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(Buffer, Size);
    m_AudioBufferMdl = Mdl;
    m_AudioBuffer = Buffer;
    m_AudioBufferPhysical = Physical;
    m_AudioBufferSize = Size;
    m_NotificationCount = NotificationCount;
    m_PeriodBytes = (Size / NotificationCount) & ~(RK3328_HDMI_BLOCK_ALIGN - 1);
    m_LastNotifiedPeriod = MAXULONG;

    LOG("buffer %lu bytes (requested %lu), %lu notifications, period %lu bytes\n",
        Size, RequestedSize, NotificationCount, m_PeriodBytes);

    *AudioBufferMdl = Mdl;
    *ActualSize = Size;
    *OffsetFromFirstPage = 0;
    *CacheType = MmNonCached;
    return STATUS_SUCCESS;
}

NTSTATUS
CRk3328HdmiAdapter::AttachCyclicBuffer(PVOID System, PHYSICAL_ADDRESS Physical, ULONG Size)
{
    if (!System || !Size || (Size % RK3328_HDMI_BUFFER_GRANULE) || Physical.QuadPart + Size - 1 > 0xffffffffULL)
        return STATUS_INVALID_PARAMETER;
    if (m_AudioBuffer)
        return STATUS_DEVICE_BUSY;
    {
        PHYSICAL_ADDRESS Low, High, Boundary;

        Low.QuadPart = 0;
        High.QuadPart = 0xffffffffULL;
        Boundary.QuadPart = 0;
        m_DmaRing = MmAllocateContiguousMemorySpecifyCache(Size, Low, High, Boundary, MmNonCached);
        if (!m_DmaRing)
            return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(m_DmaRing, Size);
        m_DmaRingPhysical = MmGetPhysicalAddress(m_DmaRing);
    }
    m_AudioBuffer = System;
    m_AudioBufferPhysical = Physical;
    m_AudioBufferSize = Size;
    m_NotificationCount = 0;
    m_PeriodBytes = Size / 2;
    m_LastNotifiedPeriod = MAXULONG;
    LOG("cyclic buffer %lu bytes at 0x%I64x\n", Size, Physical.QuadPart);
    return STATUS_SUCCESS;
}

VOID
CRk3328HdmiAdapter::DetachCyclicBuffer()
{
    SetStreamState(KSSTATE_STOP);
    m_AudioBuffer = NULL;
    m_AudioBufferPhysical.QuadPart = 0;
    if (m_DmaRing)
    {
        MmFreeContiguousMemory(m_DmaRing);
        m_DmaRing = NULL;
        m_DmaRingPhysical.QuadPart = 0;
    }
    m_AudioBufferSize = 0;
    m_PeriodBytes = 0;
}

VOID
CRk3328HdmiAdapter::FreeBuffer(PPORTWAVERTSTREAM PortStream, PMDL AudioBufferMdl)
{
    if (!PortStream || !AudioBufferMdl || AudioBufferMdl != m_AudioBufferMdl)
        return;

    SetStreamState(KSSTATE_STOP);
    PortStream->UnmapAllocatedPages(m_AudioBuffer, m_AudioBufferMdl);
    PortStream->FreePagesFromMdl(m_AudioBufferMdl);
    m_AudioBufferMdl = NULL;
    m_AudioBuffer = NULL;
    m_AudioBufferPhysical.QuadPart = 0;
    m_AudioBufferSize = 0;
    m_NotificationCount = 0;
    m_PeriodBytes = 0;
    m_LastNotifiedPeriod = MAXULONG;
}


NTSTATUS
CRk3328HdmiAdapter::SetStreamState(KSSTATE State)
{
    NTSTATUS Status;

    if (State < KSSTATE_STOP || State > KSSTATE_RUN)
        return STATUS_INVALID_PARAMETER;
    if (InterlockedCompareExchange(&m_Shutdown, 0, 0))
        return STATUS_DEVICE_REMOVED;

    if (State != KSSTATE_RUN)
    {
        if (InterlockedCompareExchange(&m_Running, 0, 0))
            LOG("stream stop\n");
        DisableAudioPath();
        return STATUS_SUCCESS;
    }
    if (!m_StreamOpen || !m_AudioBuffer || !m_AudioBufferSize)
        return STATUS_INVALID_DEVICE_STATE;
    if (!IsSinkConnected())
    {
        LOG("stream run refused: no HDMI sink (PHY_STAT0=%02x)\n", ReadHdmi(HDMI_PHY_STAT0));
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (InterlockedCompareExchange(&m_Running, 0, 0))
        return STATUS_SUCCESS;

    Status = ProgramAudioPath();
    if (!NT_SUCCESS(Status))
    {
        LOG("ProgramAudioPath failed 0x%08lx\n", Status);
        DisableAudioPath();
        return Status;
    }
    InterlockedExchange(&m_Running, 1);
    return STATUS_SUCCESS;
}

NTSTATUS
CRk3328HdmiAdapter::GetPosition(PKSAUDIO_POSITION Position)
{
    ULONGLONG Base, Current, Offset;

    if (!Position)
        return STATUS_INVALID_PARAMETER;
    if (!m_AudioBufferSize || !m_Dmac || !InterlockedCompareExchange(&m_Running, 0, 0))
    {
        Position->PlayOffset = 0;
        Position->WriteOffset = 0;
        return STATUS_SUCCESS;
    }

    Base = DmaSourcePhysical();
    Current = ReadDmac(DMAC_SA0);
    if (Current < Base || Current >= Base + m_AudioBufferSize)
        Offset = 0;
    else
        Offset = (Current - Base) % m_AudioBufferSize;
    Position->PlayOffset = Offset;
    Position->WriteOffset = Offset;
    return STATUS_SUCCESS;
}

NTSTATUS
CRk3328HdmiAdapter::RegisterNotificationEvent(PKEVENT NotificationEvent)
{
    KIRQL OldIrql;

    if (!NotificationEvent)
        return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&m_EventLock, &OldIrql);
    if (m_NotificationEvent && m_NotificationEvent != NotificationEvent)
    {
        KeReleaseSpinLock(&m_EventLock, OldIrql);
        return STATUS_DEVICE_BUSY;
    }
    m_NotificationEvent = NotificationEvent;
    KeClearEvent(NotificationEvent);
    KeReleaseSpinLock(&m_EventLock, OldIrql);
    return STATUS_SUCCESS;
}

NTSTATUS
CRk3328HdmiAdapter::UnregisterNotificationEvent(PKEVENT NotificationEvent)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&m_EventLock, &OldIrql);
    if (m_NotificationEvent != NotificationEvent)
    {
        KeReleaseSpinLock(&m_EventLock, OldIrql);
        return STATUS_NOT_FOUND;
    }
    m_NotificationEvent = NULL;
    KeReleaseSpinLock(&m_EventLock, OldIrql);
    return STATUS_SUCCESS;
}

NTSTATUS
CRk3328HdmiAdapter::GetVolume(ULONG Channel, PLONG Level)
{
    if (Channel >= RK3328_HDMI_CHANNELS || !Level)
        return STATUS_INVALID_PARAMETER;
    *Level = InterlockedCompareExchange(&m_VolumeLevel[Channel], 0, 0);
    return STATUS_SUCCESS;
}

/* The I2S/HDMI path has no hardware gain; the level is stored but not applied. */
NTSTATUS
CRk3328HdmiAdapter::SetVolume(ULONG Channel, LONG Level)
{
    if (Channel >= RK3328_HDMI_CHANNELS ||
        Level < RK3328_HDMI_VOLUME_MINIMUM || Level > RK3328_HDMI_VOLUME_MAXIMUM)
        return STATUS_INVALID_PARAMETER;
    InterlockedExchange(&m_VolumeLevel[Channel], Level);
    return STATUS_SUCCESS;
}

BOOLEAN
CRk3328HdmiAdapter::GetMute()
{
    return InterlockedCompareExchange(&m_Mute, 0, 0) != 0;
}

/* Mute stops the HDMI audio clock, which stops audio sample packets. */
VOID
CRk3328HdmiAdapter::SetMute(BOOLEAN Mute)
{
    InterlockedExchange(&m_Mute, Mute ? 1 : 0);
    if (InterlockedCompareExchange(&m_Running, 0, 0))
    {
        UCHAR ClockDisable = ReadHdmi(HDMI_MC_CLKDIS);

        if (Mute)
            ClockDisable |= HDMI_MC_AUDCLK_DISABLE;
        else
            ClockDisable &= ~HDMI_MC_AUDCLK_DISABLE;
        WriteHdmi(ClockDisable, HDMI_MC_CLKDIS);
    }
}

BOOLEAN
CRk3328HdmiAdapter::IsSinkConnected()
{
    return m_HdmiTx && ((ReadHdmi(HDMI_PHY_STAT0) & HDMI_PHY_HPD) != 0);
}

VOID
NTAPI
CRk3328HdmiAdapter::PeriodDpc(PRKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    CRk3328HdmiAdapter *Adapter = static_cast<CRk3328HdmiAdapter *>(DeferredContext);
    LONG Connected;
    LONG Previous;
    PPORTEVENTS PortEvents;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (InterlockedCompareExchange(&Adapter->m_Shutdown, 0, 0))
        return;

    Connected = Adapter->IsSinkConnected();
    Previous = InterlockedExchange(&Adapter->m_SinkConnected, Connected);
    if (Previous != Connected)
    {
        LOG("HDMI sink %s\n", Connected ? "connected" : "disconnected");
        PortEvents = static_cast<PPORTEVENTS>(
            InterlockedCompareExchangePointer(
                reinterpret_cast<PVOID volatile *>(&Adapter->m_JackPortEvents), NULL, NULL));
        if (PortEvents)
        {
            PortEvents->GenerateEventList(
                const_cast<GUID *>(&KSEVENTSETID_PinCapsChange),
                KSEVENT_PINCAPS_JACKINFOCHANGE,
                TRUE,
                1,
                FALSE,
                MAXULONG);
        }
    }

    if (InterlockedCompareExchange(&Adapter->m_Running, 0, 0) && Adapter->m_PeriodBytes &&
        Adapter->m_NotificationCount)
    {
        KSAUDIO_POSITION Position;
        if (NT_SUCCESS(Adapter->GetPosition(&Position)))
        {
            ULONG Period = static_cast<ULONG>(Position.PlayOffset / Adapter->m_PeriodBytes);
            Period %= Adapter->m_NotificationCount;
            if (Period != Adapter->m_LastNotifiedPeriod)
            {
                KIRQL OldIrql;
                KeAcquireSpinLock(&Adapter->m_EventLock, &OldIrql);
                if (Adapter->m_NotificationEvent)
                    KeSetEvent(Adapter->m_NotificationEvent, IO_NO_INCREMENT, FALSE);
                KeReleaseSpinLock(&Adapter->m_EventLock, OldIrql);
                Adapter->m_LastNotifiedPeriod = Period;
            }
        }
    }
}

VOID
CRk3328HdmiAdapter::Shutdown()
{
    PVOID PortEvents;
    KIRQL OldIrql;

    if (InterlockedExchange(&m_Shutdown, 1))
        return;

    KeCancelTimer(&m_PeriodTimer);
    KeFlushQueuedDpcs();
    DisableAudioPath();
    KeAcquireSpinLock(&m_EventLock, &OldIrql);
    m_NotificationEvent = NULL;
    KeReleaseSpinLock(&m_EventLock, OldIrql);

    PortEvents = InterlockedExchangePointer(
        reinterpret_cast<PVOID volatile *>(&m_JackPortEvents), NULL);
    if (PortEvents)
        static_cast<PPORTEVENTS>(PortEvents)->Release();
    CloseHardware();
}
