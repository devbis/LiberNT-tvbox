/*
 * PROJECT:         LiberNT Amlogic SM1 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         Amlogic FRDDR, TDMOUT and DesignWare HDMI audio path
 * COPYRIGHT:       Copyright 2026 LiberNT contributors
 */

#include "private.h"

#define MESON_SM1_HDMI_TICK     10000
#define HDMI_TX_BYTES           0x4002
#define SC2_AUDIO_BUS_BYTES     0xaf4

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
    RtlZeroMemory(&m_Path, sizeof(m_Path));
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
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);
    if (!PhysicalDeviceObject)
        return STATUS_INVALID_PARAMETER;

    Status = OpenHardware(PhysicalDeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    m_SinkConnected = IsSinkConnected();
    StartPolling(MESON_AUDIO_IDLE_POLL_MS);
    return STATUS_SUCCESS;
}

VOID
CMesonSm1HdmiAdapter::StartPolling(ULONG IntervalMs)
{
    LARGE_INTEGER DueTime;

    DueTime.QuadPart = -static_cast<LONGLONG>(IntervalMs) * 10000;
    KeSetTimerEx(&m_PeriodTimer, DueTime, IntervalMs, &m_PeriodTimerDpc);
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

    if (NodeHasCompatible(&m_Tree, m_Tree.Node, "amlogic,sc2-hdmi-audio"))
    {
        Status = OpenSc2();
        if (NT_SUCCESS(Status))
            return Status;
        goto Failure;
    }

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
    if (m_HhiSize < MesonAudioSm1.FixPll + sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_HdmiTx = FdtDriverMapReg(&m_Tree, HdmiNode, 0, NULL, &RegSize);
    m_HdmiTxSize = RegSize;
    if (m_HdmiTxSize < HDMI_TX_BYTES)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Failure;
    }

    m_Path.Clock = static_cast<PUCHAR>(m_AudioClock);
    m_Path.Frddr = static_cast<PUCHAR>(m_Frddr);
    m_Path.Tdmout = static_cast<PUCHAR>(m_Tdmout);
    m_Path.ToHdmiTx = static_cast<PUCHAR>(m_ToHdmiTx);
    m_Path.Pll = static_cast<PUCHAR>(m_Hhi);
    m_Path.HdmiTx = static_cast<PUCHAR>(m_HdmiTx);
    m_Path.Soc = &MesonAudioSm1;
    return STATUS_SUCCESS;

Failure:
    CloseHardware();
    return Status;
}

NTSTATUS
CMesonSm1HdmiAdapter::OpenSc2()
{
    ULONG HdmiNode, ClkcNode, Length;
    const VOID *Property;
    PUCHAR Bus;
    NTSTATUS Status;

    Property = FdtGetProperty(&m_Tree.Fdt, m_Tree.Node, "sound-dai", &Length);
    HdmiNode = ReadPhandleNode(&m_Tree, Property, Length);
    Property = FdtGetProperty(&m_Tree.Fdt, m_Tree.Node, "clocks", &Length);
    ClkcNode = ReadPhandleNode(&m_Tree, Property, Length);
    if (!NodeHasCompatible(&m_Tree, HdmiNode, "amlogic,meson-sc2-dw-hdmi") ||
        !NodeHasCompatible(&m_Tree, ClkcNode, "amlogic,sc2-clkc"))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Status = MesonSc2PowerOn(&m_Tree, m_Tree.Node, 0);
    if (NT_SUCCESS(Status))
        Status = MesonSc2EnableClock(&m_Tree, m_Tree.Node, 0);
    if (NT_SUCCESS(Status))
        Status = MesonSc2EnableClock(&m_Tree, HdmiNode, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    m_AudioClock = FdtDriverMapReg(&m_Tree, m_Tree.Node, 0, NULL, &m_AudioClockSize);
    m_Hhi = FdtDriverMapReg(&m_Tree, ClkcNode, 1, NULL, &m_HhiSize);
    m_HdmiTx = FdtDriverMapReg(&m_Tree, HdmiNode, 0, NULL, &m_HdmiTxSize);
    if (!m_AudioClock || m_AudioClockSize < SC2_AUDIO_BUS_BYTES ||
        !m_Hhi || m_HhiSize < MesonAudioSc2.Mpll + 2 * sizeof(ULONG) ||
        !m_HdmiTx || m_HdmiTxSize < MesonAudioSc2.HotPlugStatus + sizeof(ULONG))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Bus = static_cast<PUCHAR>(m_AudioClock);
    m_Path.Clock = Bus;
    m_Path.Frddr = Bus + 0x1c0;
    m_Path.Arbiter = Bus + 0x280;
    m_Path.Tdmout = Bus + 0x540;
    m_Path.ToHdmiTx = Bus + 0x744;
    m_Path.GainEnable = Bus + 0xaf0;
    m_Path.Pll = static_cast<PUCHAR>(m_Hhi);
    m_Path.HdmiTx = static_cast<PUCHAR>(m_HdmiTx);
    m_Path.Soc = &MesonAudioSc2;
    return STATUS_SUCCESS;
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

    RtlZeroMemory(&m_Path, sizeof(m_Path));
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

VOID
CMesonSm1HdmiAdapter::ReadGain(PUCHAR Gain)
{
    static const UCHAR GainBySixDb[17] =
        {0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 4, 8, 16, 32, 64, 128, 255};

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
}

VOID
CMesonSm1HdmiAdapter::ApplyGain()
{
    UCHAR Gain[MESON_SM1_HDMI_CHANNELS];

    ReadGain(Gain);
    MesonAudioSetGain(&m_Path, Gain);
}

VOID
CMesonSm1HdmiAdapter::DisableAudioPath()
{
    if (m_Path.Soc)
        MesonAudioStop(&m_Path);
    if (InterlockedExchange(&m_Running, 0))
    {
        ExSetTimerResolution(0, FALSE);
        if (!InterlockedCompareExchange(&m_Shutdown, 0, 0))
            StartPolling(MESON_AUDIO_IDLE_POLL_MS);
    }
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
    UCHAR Gain[MESON_SM1_HDMI_CHANNELS];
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

    Status = MesonAudioStartClocks(&m_Path);
    if (!NT_SUCCESS(Status))
        return Status;
    ReadGain(Gain);
    MesonAudioStart(&m_Path, m_AudioBufferPhysical.LowPart, m_AudioBufferSize, m_PeriodBytes, Gain);
    m_LastNotifiedPeriod = MAXULONG;
    InterlockedExchange(&m_Running, 1);
    ExSetTimerResolution(MESON_SM1_HDMI_TICK, TRUE);
    StartPolling(MesonAudioPollMs(m_PeriodBytes));
    return STATUS_SUCCESS;
}

NTSTATUS
CMesonSm1HdmiAdapter::GetPosition(PKSAUDIO_POSITION Position)
{
    ULONG Current;
    ULONGLONG Base, Offset;

    if (!Position)
        return STATUS_INVALID_PARAMETER;
    if (!m_AudioBufferSize || !m_Path.Soc)
    {
        Position->PlayOffset = 0;
        Position->WriteOffset = 0;
        return STATUS_SUCCESS;
    }

    Base = static_cast<ULONGLONG>(m_AudioBufferPhysical.QuadPart);
    Current = MesonAudioPosition(&m_Path);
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
    return m_Path.Soc && MesonAudioSinkConnected(&m_Path);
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
