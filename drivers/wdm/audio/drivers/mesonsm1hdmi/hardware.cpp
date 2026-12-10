/*
 * PROJECT:         LiberNT Amlogic SM1 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         Amlogic FRDDR, TDMOUT and DesignWare HDMI audio path
 * COPYRIGHT:       Copyright 2026 LiberNT contributors
 */

#include "private.h"

#define FRDDR_CTRL0             0x00
#define FRDDR_CTRL1             0x04
#define FRDDR_START_ADDR        0x08
#define FRDDR_FINISH_ADDR       0x0c
#define FRDDR_INT_ADDR          0x10
#define FRDDR_STATUS2           0x18
#define FRDDR_INIT_ADDR         0x24
#define FRDDR_CTRL2             0x28
#define FRDDR_DMA_ENABLE        (1u << 31)
#define FRDDR_PP_MODE           (1u << 30)
#define FRDDR_CTRL0_INT_MASK    (0xffu << 16)
#define FRDDR_STATUS2_SEL_MASK  (0xfu << 8)
#define FRDDR_FORCE_FINISH      (1u << 12)
#define FRDDR_DEPTH_MASK        (0xffu << 24)
#define FRDDR_OUT1_SELECT_MASK  0x1fu
#define FRDDR_OUT1_ENABLE       (1u << 4)

#define TDMOUT_CTRL0            0x00
#define TDMOUT_CTRL1            0x04
#define TDMOUT_SWAP             0x08
#define TDMOUT_MASK0            0x0c
#define TDMOUT_MASK1            0x10
#define TDMOUT_MASK2            0x14
#define TDMOUT_MASK3            0x18
#define TDMOUT_GAIN0            0x20
#define TDMOUT_ENABLE           (1u << 31)
#define TDMOUT_RESET_OUT        (1u << 29)
#define TDMOUT_RESET_IN         (1u << 28)
#define TDMOUT_WS_INVERT         (1u << 28)
#define TDMOUT_GAIN_ENABLE      (1u << 26)
#define TDMOUT_CTRL0_FORMAT_MASK 0x000fffffu

#define TOHDMITX_CTRL0          0x00
#define TOHDMITX_ENABLE         (1u << 31)
#define TOHDMITX_I2S_DATA_SEL   (3u << 12)
#define TOHDMITX_I2S_LRCLK_SEL  (3u << 8)
#define TOHDMITX_I2S_BLOCK_INV  (1u << 7)
#define TOHDMITX_I2S_BCLK_SEL   (3u << 4)

#define HHI_MPLL_CNTL5          0x28c
#define HHI_MPLL_CNTL6          0x290
#define HHI_FIX_PLL_CNTL0       0x2a0
#define HHI_FIX_PLL_ENABLE      (1u << 28)
#define HHI_FIX_PLL_LOCKED      (1u << 31)
#define MPLL_CNTL6_INIT         0x40000033u
#define MPLL_SDM_MASK           0x3fffu
#define MPLL_N2_SHIFT           20
#define MPLL_N2_MASK            (0x1ffu << MPLL_N2_SHIFT)
#define MPLL_SSEN               (1u << 29)
#define MPLL_SDM_ENABLE         (1u << 30)
#define MPLL_GATE               (1u << 31)
#define MPLL2_N2                6u
#define MPLL2_SDM               12807u
#define MPLL2_SETTLE_US         100

#define AUDIO_CLK_GATE_EN       0x00
#define AUDIO_MCLK_B_CTRL       0x0c
#define AUDIO_MST_B_SCLK_CTRL0  0x48
#define AUDIO_MST_B_SCLK_CTRL1  0x4c
#define AUDIO_TDMOUT_B_CTRL     0x94

#define AUDIO_CLK_DDR_ARB       (1u << 0)
#define AUDIO_CLK_TDMOUT_B      (1u << 7)
#define AUDIO_CLK_FRDDR_A       (1u << 9)
#define AUDIO_MCLK_ENABLE       (1u << 31)
#define AUDIO_MCLK_PARENT_MASK  (7u << 24)
#define AUDIO_MCLK_DIV_MASK     0xffffu
#define AUDIO_SCLK_PRE_ENABLE   (1u << 31)
#define AUDIO_SCLK_POST_ENABLE  (1u << 30)
#define AUDIO_SCLK_DIV_MASK     (0x3ffu << 20)
#define AUDIO_LRCLK_DIV_MASK    0x000fffffu
#define AUDIO_TDM_SCLK_PARENT   (0xfu << 24)
#define AUDIO_TDM_LRCLK_PARENT  (0xfu << 20)
#define AUDIO_TDM_SCLK_ENABLE   (1u << 31)
#define AUDIO_TDM_LRCLK_ENABLE  (1u << 30)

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
#define HDMI_AUD_I2S_ENABLE0    0x01
#define HDMI_AUD_WIDTH_16       0x10
#define HDMI_AUD_INPUTCLKFS_64  0x04
#define HDMI_FC_AUDICONF0       0x1025
#define HDMI_FC_AUDICONF1       0x1026
#define HDMI_FC_AUDICONF2       0x1027
#define HDMI_FC_AUDICONF3       0x1028
#define HDMI_FC_AUDSCHNLS0      0x1067
#define HDMI_FC_AUDSCHNLS2      0x1069
#define HDMI_FC_AUDSCHNLS3      0x106a
#define HDMI_FC_AUDSCHNLS4      0x106b
#define HDMI_FC_AUDSCHNLS5      0x106c
#define HDMI_FC_AUDSCHNLS6      0x106d
#define HDMI_FC_AUDSCHNLS7      0x106e
#define HDMI_FC_AUDSCHNLS8      0x106f
#define HDMI_FC_DATAUTO3        0x10b7
#define HDMI_MC_CLKDIS          0x4001
#define HDMI_MC_AUDCLK_DISABLE  0x08
#define HDMI_FC_AUDIO_AUTO_MASK 0x03
#define HDMI_AUDIO_N_48KHZ      6144u

#define MESON_SM1_HDMI_PERIOD_MS 10
#define MESON_SM1_HDMI_FIFO_BYTES 256
#define MESON_SM1_HDMI_GAIN_ENABLE (1u << 26)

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

CMesonSm1HdmiAdapter::CMesonSm1HdmiAdapter()
    : m_TreeOpen(FALSE),
      m_Frddr(NULL),
      m_FrddrSize(0),
      m_Tdmout(NULL),
      m_TdmoutSize(0),
      m_ToHdmiTx(NULL),
      m_ToHdmiTxSize(0),
      m_AudioClock(NULL),
      m_AudioClockSize(0),
      m_Hhi(NULL),
      m_HhiSize(0),
      m_HdmiTx(NULL),
      m_HdmiTxSize(0),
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
    KeInitializeSpinLock(&m_EventLock);
    KeInitializeTimer(&m_PeriodTimer);
    KeInitializeDpc(&m_PeriodTimerDpc, PeriodDpc, this);
    for (ULONG Channel = 0; Channel < MESON_SM1_HDMI_CHANNELS; ++Channel)
        m_VolumeLevel[Channel] = MESON_SM1_HDMI_VOLUME_MAXIMUM;
}

CMesonSm1HdmiAdapter::~CMesonSm1HdmiAdapter()
{
    Shutdown();
}

NTSTATUS
NTAPI
CMesonSm1HdmiAdapter::QueryInterface(REFIID InterfaceId, PVOID *Interface)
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
CMesonSm1HdmiAdapter::Initialize(PDEVICE_OBJECT DeviceObject, PDEVICE_OBJECT PhysicalDeviceObject)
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
    DueTime.QuadPart = -static_cast<LONGLONG>(MESON_SM1_HDMI_PERIOD_MS) * 10000;
    KeSetTimerEx(&m_PeriodTimer, DueTime, MESON_SM1_HDMI_PERIOD_MS, &m_PeriodTimerDpc);
    return STATUS_SUCCESS;
}

ULONG
CMesonSm1HdmiAdapter::FindChildNamed(PFDT_DRIVER_TREE Tree, ULONG Parent, PCSTR Name)
{
    ULONG Child, NameLength;
    SIZE_T WantedLength = strlen(Name);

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
CMesonSm1HdmiAdapter::ReadSoundDai(PFDT_DRIVER_TREE Tree, ULONG Node, PCSTR Property)
{
    ULONG Length;
    const VOID *Value = FdtGetProperty(&Tree->Fdt, Node, Property, &Length);

    return ReadPhandleNode(Tree, Value, Length);
}

NTSTATUS
CMesonSm1HdmiAdapter::OpenHardware(PDEVICE_OBJECT PhysicalDeviceObject)
{
    ULONG AuxLength, Link0, Link3, Link4, Codec, AudioBus;
    ULONG RegSize, TdmoutNode, FrddrNode, ToHdmiNode, HdmiNode, ClockNode;
    ULONG ClkcNode, HhiNode, ClocksLength;
    ULONGLONG Phandle;
    const VOID *Aux, *Clocks;
    NTSTATUS Status;

    Status = FdtDriverOpen(PhysicalDeviceObject, &m_Tree);
    if (!NT_SUCCESS(Status))
        return Status;
    m_TreeOpen = TRUE;

    Aux = FdtGetProperty(&m_Tree.Fdt, m_Tree.Node, "audio-aux-devs", &AuxLength);
    if (!Aux || !FdtReadCells(Aux, AuxLength, 0, 1, &Phandle))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    TdmoutNode = FdtDriverFindPhandle(&m_Tree, (ULONG)Phandle);
    Link0 = FindChildNamed(&m_Tree, m_Tree.Node, "dai-link-0");
    Link3 = FindChildNamed(&m_Tree, m_Tree.Node, "dai-link-3");
    Link4 = FindChildNamed(&m_Tree, m_Tree.Node, "dai-link-4");
    FrddrNode = ReadSoundDai(&m_Tree, Link0, "sound-dai");

    Codec = FindChildNamed(&m_Tree, Link3, "codec");
    ToHdmiNode = ReadSoundDai(&m_Tree, Codec, "sound-dai");
    Codec = FindChildNamed(&m_Tree, Link4, "codec");
    HdmiNode = ReadSoundDai(&m_Tree, Codec, "sound-dai");

    if (!NodeHasCompatible(&m_Tree, FrddrNode, "amlogic,sm1-frddr") ||
        !NodeHasCompatible(&m_Tree, TdmoutNode, "amlogic,sm1-tdmout") ||
        !NodeHasCompatible(&m_Tree, ToHdmiNode, "amlogic,sm1-tohdmitx") ||
        !NodeHasCompatible(&m_Tree, HdmiNode, "amlogic,meson-g12a-dw-hdmi"))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    AudioBus = FdtDriverFindParentNode(&m_Tree, FrddrNode);
    ClockNode = FdtDriverFindChild(&m_Tree, AudioBus, "amlogic,sm1-audio-clkc");
    if (AudioBus == FDT_NO_NODE || ClockNode == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_Frddr = FdtDriverMapReg(&m_Tree, FrddrNode, 0, NULL, &RegSize);
    m_FrddrSize = RegSize;
    if (m_FrddrSize < 0x2c)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_Tdmout = FdtDriverMapReg(&m_Tree, TdmoutNode, 0, NULL, &RegSize);
    m_TdmoutSize = RegSize;
    if (m_TdmoutSize < 0x40)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_ToHdmiTx = FdtDriverMapReg(&m_Tree, ToHdmiNode, 0, NULL, &RegSize);
    m_ToHdmiTxSize = RegSize;
    if (m_ToHdmiTxSize < sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_AudioClock = FdtDriverMapReg(&m_Tree, ClockNode, 0, NULL, &RegSize);
    m_AudioClockSize = RegSize;
    if (m_AudioClockSize < 0xb4)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    Clocks = FdtGetProperty(&m_Tree.Fdt, ClockNode, "clocks", &ClocksLength);
    ClkcNode = ReadPhandleNode(&m_Tree, Clocks, ClocksLength);
    HhiNode = (ClkcNode == FDT_NO_NODE) ? FDT_NO_NODE : FdtDriverFindParentNode(&m_Tree, ClkcNode);
    if (!NodeHasCompatible(&m_Tree, ClkcNode, "amlogic,sm1-clkc") ||
        !NodeHasCompatible(&m_Tree, HhiNode, "amlogic,meson-gx-hhi-sysctrl"))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }
    m_Hhi = FdtDriverMapReg(&m_Tree, HhiNode, 0, NULL, &RegSize);
    m_HhiSize = RegSize;
    if (m_HhiSize < HHI_FIX_PLL_CNTL0 + sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_HdmiTx = FdtDriverMapReg(&m_Tree, HdmiNode, 0, NULL, &RegSize);
    m_HdmiTxSize = RegSize;
    if (m_HdmiTxSize <= HDMI_MC_CLKDIS)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    return STATUS_SUCCESS;

Failure:
    CloseHardware();
    return Status;
}

VOID
CMesonSm1HdmiAdapter::CloseHardware()
{
    if (m_Tree.Io)
    {
        if (m_HdmiTx)
            m_Tree.Io->Unmap(m_HdmiTx, m_HdmiTxSize);
        if (m_Hhi)
            m_Tree.Io->Unmap(m_Hhi, m_HhiSize);
        if (m_AudioClock)
            m_Tree.Io->Unmap(m_AudioClock, m_AudioClockSize);
        if (m_ToHdmiTx)
            m_Tree.Io->Unmap(m_ToHdmiTx, m_ToHdmiTxSize);
        if (m_Tdmout)
            m_Tree.Io->Unmap(m_Tdmout, m_TdmoutSize);
        if (m_Frddr)
            m_Tree.Io->Unmap(m_Frddr, m_FrddrSize);
    }

    m_HdmiTx = NULL;
    m_HdmiTxSize = 0;
    m_Hhi = NULL;
    m_HhiSize = 0;
    m_AudioClock = NULL;
    m_AudioClockSize = 0;
    m_ToHdmiTx = NULL;
    m_ToHdmiTxSize = 0;
    m_Tdmout = NULL;
    m_TdmoutSize = 0;
    m_Frddr = NULL;
    m_FrddrSize = 0;
    if (m_TreeOpen)
    {
        FdtDriverClose(&m_Tree);
        m_TreeOpen = FALSE;
    }
}

ULONG
CMesonSm1HdmiAdapter::ReadFrddr(ULONG Offset) const
{
    if (!m_Frddr || Offset + sizeof(ULONG) > m_FrddrSize)
        return 0;
    return READ_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Frddr) + Offset));
}

VOID
CMesonSm1HdmiAdapter::WriteFrddr(ULONG Offset, ULONG Value) const
{
    if (m_Frddr && Offset + sizeof(ULONG) <= m_FrddrSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Frddr) + Offset), Value);
}

VOID
CMesonSm1HdmiAdapter::WriteTdmout(ULONG Offset, ULONG Value) const
{
    if (m_Tdmout && Offset + sizeof(ULONG) <= m_TdmoutSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Tdmout) + Offset), Value);
}

VOID
CMesonSm1HdmiAdapter::WriteToHdmi(ULONG Value) const
{
    if (m_ToHdmiTx && sizeof(ULONG) <= m_ToHdmiTxSize)
        WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(m_ToHdmiTx), Value);
}

UCHAR
CMesonSm1HdmiAdapter::ReadHdmi(ULONG Offset) const
{
    if (!m_HdmiTx || Offset >= m_HdmiTxSize)
        return 0;
    return READ_REGISTER_UCHAR(reinterpret_cast<PUCHAR>(m_HdmiTx) + Offset);
}

VOID
CMesonSm1HdmiAdapter::WriteHdmi(UCHAR Value, ULONG Offset) const
{
    if (m_HdmiTx && Offset < m_HdmiTxSize)
        WRITE_REGISTER_UCHAR(reinterpret_cast<PUCHAR>(m_HdmiTx) + Offset, Value);
}

VOID
CMesonSm1HdmiAdapter::SetClockBits(PVOID Registers, ULONG Offset, ULONG Mask, ULONG Value)
{
    PUCHAR Address = reinterpret_cast<PUCHAR>(Registers) + Offset;
    ULONG Current = READ_REGISTER_ULONG(reinterpret_cast<PULONG>(Address));
    WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(Address), (Current & ~Mask) | (Value & Mask));
}

NTSTATUS
CMesonSm1HdmiAdapter::ProgramMpll2()
{
    PUCHAR Hhi = reinterpret_cast<PUCHAR>(m_Hhi);
    ULONG Fixed, Current, Config, Mask;

    if (!Hhi)
        return STATUS_DEVICE_NOT_READY;

    Fixed = READ_REGISTER_ULONG(reinterpret_cast<PULONG>(Hhi + HHI_FIX_PLL_CNTL0));
    if ((Fixed & (HHI_FIX_PLL_ENABLE | HHI_FIX_PLL_LOCKED)) != (HHI_FIX_PLL_ENABLE | HHI_FIX_PLL_LOCKED))
        return STATUS_DEVICE_NOT_READY;

    Config = MPLL_SDM_ENABLE | (MPLL2_N2 << MPLL_N2_SHIFT) | MPLL2_SDM;
    Mask = MPLL_GATE | MPLL_SSEN | MPLL_SDM_ENABLE | MPLL_N2_MASK | MPLL_SDM_MASK;
    Current = READ_REGISTER_ULONG(reinterpret_cast<PULONG>(Hhi + HHI_MPLL_CNTL5));
    if ((Current & Mask) == (MPLL_GATE | Config))
        return STATUS_SUCCESS;

    WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(Hhi + HHI_MPLL_CNTL5), Current & ~Mask);
    WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(Hhi + HHI_MPLL_CNTL6), MPLL_CNTL6_INIT);
    WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(Hhi + HHI_MPLL_CNTL5), (Current & ~Mask) | Config);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG(reinterpret_cast<PULONG>(Hhi + HHI_MPLL_CNTL5),
                         (Current & ~Mask) | Config | MPLL_GATE);
    KeMemoryBarrier();
    KeStallExecutionProcessor(MPLL2_SETTLE_US);
    return STATUS_SUCCESS;
}

NTSTATUS
CMesonSm1HdmiAdapter::ProgramClocks()
{
    NTSTATUS Status;

    Status = ProgramMpll2();
    if (!NT_SUCCESS(Status))
        return Status;

    /* SM1 audio clocks use MPLL2 (294.912 MHz) for a 12.288 MHz MCLK. */
    SetClockBits(m_AudioClock, AUDIO_CLK_GATE_EN,
                 AUDIO_CLK_DDR_ARB | AUDIO_CLK_TDMOUT_B | AUDIO_CLK_FRDDR_A,
                 AUDIO_CLK_DDR_ARB | AUDIO_CLK_TDMOUT_B | AUDIO_CLK_FRDDR_A);
    SetClockBits(m_AudioClock, AUDIO_MCLK_B_CTRL,
                 AUDIO_MCLK_ENABLE | AUDIO_MCLK_PARENT_MASK | AUDIO_MCLK_DIV_MASK,
                 AUDIO_MCLK_ENABLE | (2u << 24) | 23u);

    /* 48 kHz stereo I2S: 64-bit frame, 3.072 MHz SCLK and 48 kHz LRCLK. */
    SetClockBits(m_AudioClock, AUDIO_MST_B_SCLK_CTRL0,
                 AUDIO_SCLK_PRE_ENABLE | AUDIO_SCLK_POST_ENABLE | AUDIO_SCLK_DIV_MASK |
                     AUDIO_LRCLK_DIV_MASK,
                 AUDIO_SCLK_PRE_ENABLE | AUDIO_SCLK_POST_ENABLE | (3u << 20) |
                     (31u << 10) | 63u);
    SetClockBits(m_AudioClock, AUDIO_MST_B_SCLK_CTRL1,
                 (1u << 0) | (1u << 2) | (1u << 4),
                 (1u << 0) | (1u << 2) | (1u << 4));

    /* TDMOUT_B takes the B master SCLK/LRCLK pair. */
    SetClockBits(m_AudioClock, AUDIO_TDMOUT_B_CTRL,
                 AUDIO_TDM_SCLK_ENABLE | AUDIO_TDM_LRCLK_ENABLE |
                     AUDIO_TDM_SCLK_PARENT | AUDIO_TDM_LRCLK_PARENT,
                 AUDIO_TDM_SCLK_ENABLE | AUDIO_TDM_LRCLK_ENABLE |
                     (1u << 24) | (1u << 20));
    return STATUS_SUCCESS;
}

VOID
CMesonSm1HdmiAdapter::ApplyGain()
{
    static const UCHAR GainBySixDb[17] =
        {0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 4, 8, 16, 32, 64, 128, 255};
    ULONG Gain[2];

    if (!m_Tdmout)
        return;

    for (ULONG Channel = 0; Channel < MESON_SM1_HDMI_CHANNELS; ++Channel)
    {
        LONG Level = InterlockedCompareExchange(&m_VolumeLevel[Channel], 0, 0);
        LONG Index = (Level - MESON_SM1_HDMI_VOLUME_MINIMUM +
                      MESON_SM1_HDMI_VOLUME_STEP / 2) / MESON_SM1_HDMI_VOLUME_STEP;
        if (Index < 0)
            Index = 0;
        if (Index > 16)
            Index = 16;
        Gain[Channel] = (InterlockedCompareExchange(&m_Mute, 0, 0) != 0) ? 0 : GainBySixDb[Index];
    }

    WriteTdmout(TDMOUT_GAIN0, Gain[0] | (Gain[1] << 8));
    ULONG Control = READ_REGISTER_ULONG(
        reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Tdmout) + TDMOUT_CTRL1));
    WRITE_REGISTER_ULONG(
        reinterpret_cast<PULONG>(reinterpret_cast<PUCHAR>(m_Tdmout) + TDMOUT_CTRL1),
        Control | TDMOUT_GAIN_ENABLE);
}

VOID
CMesonSm1HdmiAdapter::ProgramAudioPath()
{
    ULONG PeriodUnits, Control, TdmControl, FrddrControl0;
    ULONGLONG Physical;

    if (!m_AudioBuffer || !m_AudioBufferMdl || !m_AudioBufferSize || !m_PeriodBytes)
        return;

    Physical = static_cast<ULONGLONG>(m_AudioBufferPhysical.QuadPart);

    /* Configure FRDDR_A for its single-buffer mode and TDMOUT_B input 0. */
    FrddrControl0 = ReadFrddr(FRDDR_CTRL0) &
                    ~(FRDDR_DMA_ENABLE | FRDDR_PP_MODE | FRDDR_CTRL0_INT_MASK);
    WriteFrddr(FRDDR_CTRL0, FrddrControl0);
    Control = ReadFrddr(FRDDR_CTRL2) & ~FRDDR_OUT1_SELECT_MASK;
    Control |= 1u | FRDDR_OUT1_ENABLE;
    WriteFrddr(FRDDR_CTRL2, Control);

    PeriodUnits = min(m_PeriodBytes, MESON_SM1_HDMI_FIFO_BYTES) / 8;
    if (!PeriodUnits)
        PeriodUnits = 1;
    Control = ReadFrddr(FRDDR_CTRL1) & ~(FRDDR_STATUS2_SEL_MASK | FRDDR_DEPTH_MASK | FRDDR_FORCE_FINISH);
    Control |= ((PeriodUnits - 1) << 24);
    WriteFrddr(FRDDR_CTRL1, Control);
    WriteFrddr(FRDDR_START_ADDR, static_cast<ULONG>(Physical));
    WriteFrddr(FRDDR_FINISH_ADDR, static_cast<ULONG>(Physical + m_AudioBufferSize - 8));
    WriteFrddr(FRDDR_INT_ADDR, static_cast<ULONG>(Physical + m_PeriodBytes - 8));
    WriteFrddr(FRDDR_INIT_ADDR, static_cast<ULONG>(Physical));
    WriteFrddr(FRDDR_CTRL1, Control | FRDDR_FORCE_FINISH);
    WriteFrddr(FRDDR_CTRL1, Control);

    /* TDMOUT_B formats signed 16-bit samples in two 32-bit I2S slots. */
    TdmControl = READ_REGISTER_ULONG(reinterpret_cast<PULONG>(m_Tdmout));
    TdmControl &= ~(TDMOUT_ENABLE | TDMOUT_RESET_OUT | TDMOUT_RESET_IN);
    TdmControl = (TdmControl & ~TDMOUT_CTRL0_FORMAT_MASK) |
                 (31u) | (1u << 5) | (2u << 15);
    WriteTdmout(TDMOUT_CTRL0, TdmControl);
    WriteTdmout(TDMOUT_CTRL1, (2u << 4) | (15u << 8) | TDMOUT_WS_INVERT);
    WriteTdmout(TDMOUT_SWAP, 0x76543210u);
    WriteTdmout(TDMOUT_MASK0, 0x3u);
    WriteTdmout(TDMOUT_MASK1, 0);
    WriteTdmout(TDMOUT_MASK2, 0);
    WriteTdmout(TDMOUT_MASK3, 0);

    /* The Linux SM1 path releases output reset before input reset. */
    WriteTdmout(TDMOUT_CTRL0, TdmControl | TDMOUT_RESET_OUT);
    WriteTdmout(TDMOUT_CTRL0, TdmControl | TDMOUT_RESET_OUT | TDMOUT_RESET_IN);

    /* The board routes TOHDMITX I2S input B to the DesignWare HDMI block. */
    WriteToHdmi(TOHDMITX_I2S_BLOCK_INV | (1u << 12) | (1u << 8) | (1u << 4));

    /* Configure 48 kHz LPCM and let the HDMI block derive CTS from TMDS. */
    WriteHdmi(0, HDMI_AUD_CONF0);
    WriteHdmi(HDMI_AUD_WIDTH_16, HDMI_AUD_CONF1);
    WriteHdmi(HDMI_AUD_INPUTCLKFS_64, HDMI_AUD_INPUTCLKFS);
    WriteHdmi(0, HDMI_AUD_CTS3);
    WriteHdmi(0, HDMI_AUD_CTS2);
    WriteHdmi(0, HDMI_AUD_CTS1);
    WriteHdmi((UCHAR)((HDMI_AUDIO_N_48KHZ >> 16) & 0x0f), HDMI_AUD_N3);
    WriteHdmi((UCHAR)((HDMI_AUDIO_N_48KHZ >> 8) & 0xff), HDMI_AUD_N2);
    WriteHdmi((UCHAR)(HDMI_AUDIO_N_48KHZ & 0xff), HDMI_AUD_N1);

    WriteHdmi(0x10, HDMI_FC_AUDICONF0); /* two channels */
    WriteHdmi(0x0d, HDMI_FC_AUDICONF1); /* 48 kHz, 16-bit LPCM */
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
    WriteHdmi(ReadHdmi(HDMI_FC_DATAUTO3) & ~HDMI_FC_AUDIO_AUTO_MASK, HDMI_FC_DATAUTO3);
    WriteHdmi(ReadHdmi(HDMI_MC_CLKDIS) | HDMI_MC_AUDCLK_DISABLE, HDMI_MC_CLKDIS);

    ApplyGain();
    WriteTdmout(TDMOUT_CTRL0, TdmControl | TDMOUT_RESET_OUT | TDMOUT_RESET_IN | TDMOUT_ENABLE);
    WriteToHdmi(TOHDMITX_ENABLE | TOHDMITX_I2S_BLOCK_INV |
                (1u << 12) | (1u << 8) | (1u << 4));

    /* Start DMA last so the HDMI sampler sees valid PCM data from its first frame. */
    WriteFrddr(FRDDR_CTRL0, FrddrControl0 | FRDDR_DMA_ENABLE);
    WriteHdmi(ReadHdmi(HDMI_MC_CLKDIS) & ~HDMI_MC_AUDCLK_DISABLE, HDMI_MC_CLKDIS);
    WriteHdmi(ReadHdmi(HDMI_FC_DATAUTO3) | HDMI_FC_AUDIO_AUTO_MASK, HDMI_FC_DATAUTO3);
    WriteHdmi(HDMI_AUD_I2S_ENABLE0, HDMI_AUD_CONF0);
    m_LastNotifiedPeriod = MAXULONG;
}

VOID
CMesonSm1HdmiAdapter::DisableAudioPath()
{
    if (m_HdmiTx)
    {
        WriteHdmi(0, HDMI_AUD_CONF0);
        WriteHdmi(ReadHdmi(HDMI_FC_DATAUTO3) & ~HDMI_FC_AUDIO_AUTO_MASK, HDMI_FC_DATAUTO3);
        WriteHdmi(ReadHdmi(HDMI_MC_CLKDIS) | HDMI_MC_AUDCLK_DISABLE, HDMI_MC_CLKDIS);
    }
    if (m_Frddr)
        WriteFrddr(FRDDR_CTRL0, ReadFrddr(FRDDR_CTRL0) & ~FRDDR_DMA_ENABLE);
    if (m_Tdmout)
        WriteTdmout(TDMOUT_CTRL0, READ_REGISTER_ULONG(reinterpret_cast<PULONG>(m_Tdmout)) & ~TDMOUT_ENABLE);
    if (m_ToHdmiTx)
        WriteToHdmi(READ_REGISTER_ULONG(reinterpret_cast<PULONG>(m_ToHdmiTx)) & ~TOHDMITX_ENABLE);
    if (m_AudioClock)
    {
        SetClockBits(m_AudioClock, AUDIO_TDMOUT_B_CTRL,
                     AUDIO_TDM_SCLK_ENABLE | AUDIO_TDM_LRCLK_ENABLE, 0);
        SetClockBits(m_AudioClock, AUDIO_MST_B_SCLK_CTRL0,
                     AUDIO_SCLK_PRE_ENABLE | AUDIO_SCLK_POST_ENABLE, 0);
        SetClockBits(m_AudioClock, AUDIO_MCLK_B_CTRL, AUDIO_MCLK_ENABLE, 0);
    }
    InterlockedExchange(&m_Running, 0);
}

NTSTATUS
CMesonSm1HdmiAdapter::RegisterJackEventPort(PPORTEVENTS PortEvents)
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
CMesonSm1HdmiAdapter::ClaimStream()
{
    return !InterlockedCompareExchange(&m_Shutdown, 0, 0) &&
           InterlockedCompareExchange(&m_StreamOpen, 1, 0) == 0;
}

VOID
CMesonSm1HdmiAdapter::ReleaseStream()
{
    SetStreamState(KSSTATE_STOP);
    InterlockedExchange(&m_StreamOpen, 0);
}

NTSTATUS
CMesonSm1HdmiAdapter::AllocateBuffer(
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

    if (!PortStream || !AudioBufferMdl || !ActualSize || !OffsetFromFirstPage || !CacheType)
        return STATUS_INVALID_PARAMETER;
    if (InterlockedCompareExchange(&m_Shutdown, 0, 0))
        return STATUS_DEVICE_REMOVED;
    if (m_AudioBufferMdl)
        return STATUS_DEVICE_BUSY;
    if (NotificationCount < 2 || NotificationCount > 64 ||
        RequestedSize < NotificationCount * MESON_SM1_HDMI_BLOCK_ALIGN ||
        RequestedSize > MESON_SM1_HDMI_MAX_BUFFER_SIZE ||
        RequestedSize % NotificationCount ||
        (RequestedSize / NotificationCount) % MESON_SM1_HDMI_BLOCK_ALIGN ||
        (RequestedSize / NotificationCount) % 8)
    {
        return STATUS_INVALID_PARAMETER;
    }

    LowAddress.QuadPart = 0;
    HighAddress.QuadPart = 0xffffffffULL;
    Mdl = PortStream->AllocateContiguousPagesForMdl(LowAddress, HighAddress, RequestedSize);
    if (!Mdl)
        return STATUS_INSUFFICIENT_RESOURCES;
    Buffer = PortStream->MapAllocatedPages(Mdl, MmNonCached);
    if (!Buffer)
    {
        PortStream->FreePagesFromMdl(Mdl);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Physical = PortStream->GetPhysicalPageAddress(Mdl, 0);
    if (Physical.QuadPart + RequestedSize - 1 > HighAddress.QuadPart)
    {
        PortStream->UnmapAllocatedPages(Buffer, Mdl);
        PortStream->FreePagesFromMdl(Mdl);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(Buffer, RequestedSize);
    m_AudioBufferMdl = Mdl;
    m_AudioBuffer = Buffer;
    m_AudioBufferPhysical = Physical;
    m_AudioBufferSize = RequestedSize;
    m_NotificationCount = NotificationCount;
    m_PeriodBytes = RequestedSize / NotificationCount;
    m_LastNotifiedPeriod = MAXULONG;

    *AudioBufferMdl = Mdl;
    *ActualSize = RequestedSize;
    *OffsetFromFirstPage = 0;
    *CacheType = MmNonCached;
    return STATUS_SUCCESS;
}

VOID
CMesonSm1HdmiAdapter::FreeBuffer(PPORTWAVERTSTREAM PortStream, PMDL AudioBufferMdl)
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
CMesonSm1HdmiAdapter::SetStreamState(KSSTATE State)
{
    NTSTATUS Status;

    if (State < KSSTATE_STOP || State > KSSTATE_RUN)
        return STATUS_INVALID_PARAMETER;
    if (InterlockedCompareExchange(&m_Shutdown, 0, 0))
        return STATUS_DEVICE_REMOVED;

    if (State != KSSTATE_RUN)
    {
        DisableAudioPath();
        return STATUS_SUCCESS;
    }
    if (!m_StreamOpen || !m_AudioBufferMdl || !m_AudioBuffer)
        return STATUS_INVALID_DEVICE_STATE;
    if (!IsSinkConnected())
        return STATUS_DEVICE_NOT_CONNECTED;
    if (InterlockedCompareExchange(&m_Running, 0, 0))
        return STATUS_SUCCESS;

    Status = ProgramClocks();
    if (!NT_SUCCESS(Status))
        return Status;
    ProgramAudioPath();
    InterlockedExchange(&m_Running, 1);
    return STATUS_SUCCESS;
}

NTSTATUS
CMesonSm1HdmiAdapter::GetPosition(PKSAUDIO_POSITION Position)
{
    ULONG Current;
    ULONGLONG Base, Offset;

    if (!Position)
        return STATUS_INVALID_PARAMETER;
    if (!m_AudioBufferSize || !m_Frddr)
    {
        Position->PlayOffset = 0;
        Position->WriteOffset = 0;
        return STATUS_SUCCESS;
    }

    Base = static_cast<ULONGLONG>(m_AudioBufferPhysical.QuadPart);
    Current = ReadFrddr(FRDDR_STATUS2);
    if (static_cast<ULONGLONG>(Current) < Base ||
        static_cast<ULONGLONG>(Current) >= Base + m_AudioBufferSize)
        Offset = 0;
    else
        Offset = (static_cast<ULONGLONG>(Current) - Base) % m_AudioBufferSize;
    Position->PlayOffset = Offset;
    Position->WriteOffset = Offset;
    return STATUS_SUCCESS;
}

NTSTATUS
CMesonSm1HdmiAdapter::RegisterNotificationEvent(PKEVENT NotificationEvent)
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
CMesonSm1HdmiAdapter::UnregisterNotificationEvent(PKEVENT NotificationEvent)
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
CMesonSm1HdmiAdapter::GetVolume(ULONG Channel, PLONG Level)
{
    if (Channel >= MESON_SM1_HDMI_CHANNELS || !Level)
        return STATUS_INVALID_PARAMETER;
    *Level = InterlockedCompareExchange(&m_VolumeLevel[Channel], 0, 0);
    return STATUS_SUCCESS;
}

NTSTATUS
CMesonSm1HdmiAdapter::SetVolume(ULONG Channel, LONG Level)
{
    if (Channel >= MESON_SM1_HDMI_CHANNELS ||
        Level < MESON_SM1_HDMI_VOLUME_MINIMUM || Level > MESON_SM1_HDMI_VOLUME_MAXIMUM)
        return STATUS_INVALID_PARAMETER;
    InterlockedExchange(&m_VolumeLevel[Channel], Level);
    if (InterlockedCompareExchange(&m_Running, 0, 0))
        ApplyGain();
    return STATUS_SUCCESS;
}

BOOLEAN
CMesonSm1HdmiAdapter::GetMute()
{
    return InterlockedCompareExchange(&m_Mute, 0, 0) != 0;
}

VOID
CMesonSm1HdmiAdapter::SetMute(BOOLEAN Mute)
{
    InterlockedExchange(&m_Mute, Mute ? 1 : 0);
    if (InterlockedCompareExchange(&m_Running, 0, 0))
        ApplyGain();
}

BOOLEAN
CMesonSm1HdmiAdapter::IsSinkConnected()
{
    return m_HdmiTx && ((ReadHdmi(HDMI_PHY_STAT0) & HDMI_PHY_HPD) != 0);
}

VOID
NTAPI
CMesonSm1HdmiAdapter::PeriodDpc(PRKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    CMesonSm1HdmiAdapter *Adapter = static_cast<CMesonSm1HdmiAdapter *>(DeferredContext);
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
CMesonSm1HdmiAdapter::Shutdown()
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
