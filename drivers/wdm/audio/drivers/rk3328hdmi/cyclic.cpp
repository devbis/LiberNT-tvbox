/*
 * PROJECT:         LiberNT Rockchip RK3328 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         WaveCyclic render miniport
 *
 * The userland audio path of this system (wdmaud -> kmixer -> sysaudio) streams with
 * KSSTREAM write IRPs, which the PortCls WaveRT pin does not accept. The WaveCyclic port
 * does, so the same hardware ring (PL330 -> I2S0 -> HDMI) is exposed through it.
 */

#include "private.h"

#define CLOG(...) DbgPrintEx(101, 0, "RK3328HDMI: " __VA_ARGS__)

/* ---- miniport --------------------------------------------------------------------------- */

CRk3328HdmiWaveCyclic::CRk3328HdmiWaveCyclic(CRk3328HdmiAdapter *Adapter)
    : m_Adapter(Adapter), m_Port(NULL), m_DmaChannel(NULL), m_ServiceGroup(NULL)
{
    m_Adapter->AddRef();
}

CRk3328HdmiWaveCyclic::~CRk3328HdmiWaveCyclic()
{
    if (m_DmaChannel)
        m_DmaChannel->Release();
    if (m_ServiceGroup)
        m_ServiceGroup->Release();
    if (m_Port)
        m_Port->Release();
    m_Adapter->Release();
}

NTSTATUS
NTAPI
CRk3328HdmiWaveCyclic::QueryInterface(REFIID InterfaceId, PVOID *Interface)
{
    if (!Interface)
        return STATUS_INVALID_PARAMETER;

    if (IsEqualGUIDAligned(InterfaceId, IID_IUnknown) || IsEqualGUIDAligned(InterfaceId, IID_IMiniport) ||
        IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveCyclic))
    {
        *Interface = static_cast<PMINIPORTWAVECYCLIC>(this);
        AddRef();
        return STATUS_SUCCESS;
    }
    *Interface = NULL;
    return STATUS_NOINTERFACE;
}

NTSTATUS
NTAPI
CRk3328HdmiWaveCyclic::GetDescription(PPCFILTER_DESCRIPTOR *Description)
{
    CLOG("Cyclic GetDescription\n");
    if (!Description)
        return STATUS_INVALID_PARAMETER;
    *Description = &Rk3328HdmiWaveFilterDescriptor;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
CRk3328HdmiWaveCyclic::DataRangeIntersection(
    ULONG PinId,
    PKSDATARANGE DataRange,
    PKSDATARANGE MatchingDataRange,
    ULONG OutputBufferLength,
    PVOID ResultantFormat,
    PULONG ResultantFormatLength)
{
    CLOG("Cyclic DataRangeIntersection pin %lu\n", PinId);
    if (!ResultantFormatLength || PinId != 0 || !DataRange || !MatchingDataRange)
        return STATUS_INVALID_PARAMETER;

    if (!IsEqualGUIDAligned(DataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(DataRange->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) ||
        !IsEqualGUIDAligned(DataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
    {
        return STATUS_NO_MATCH;
    }
    if (!Rk3328HdmiIsFormatSupported(reinterpret_cast<PKSDATAFORMAT>(DataRange)))
    {
        CLOG("Cyclic DataRangeIntersection: format not supported\n");
        return STATUS_NO_MATCH;
    }

    *ResultantFormatLength = DataRange->FormatSize;
    if (!OutputBufferLength || !ResultantFormat)
        return STATUS_BUFFER_OVERFLOW;
    if (OutputBufferLength < DataRange->FormatSize)
        return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(ResultantFormat, DataRange, DataRange->FormatSize);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
CRk3328HdmiWaveCyclic::Init(PUNKNOWN UnknownAdapter, PRESOURCELIST ResourceList, PPORTWAVECYCLIC Port)
{
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(ResourceList);
    if (!Port)
        return STATUS_INVALID_PARAMETER;

    m_Port = Port;
    m_Port->AddRef();

    Status = PcNewServiceGroup(&m_ServiceGroup, NULL);
    if (!NT_SUCCESS(Status))
    {
        CLOG("Cyclic: PcNewServiceGroup failed 0x%08lx\n", Status);
        return Status;
    }
    Status = m_Port->NewMasterDmaChannel(&m_DmaChannel, NULL, NULL, RK3328_HDMI_RING_SIZE, TRUE, FALSE, Width32Bits,
                                         MaximumDmaSpeed);
    CLOG("Cyclic Init: NewMasterDmaChannel 0x%08lx\n", Status);
    return Status;
}

NTSTATUS
NTAPI
CRk3328HdmiWaveCyclic::NewStream(
    PMINIPORTWAVECYCLICSTREAM *Stream,
    PUNKNOWN OuterUnknown,
    POOL_TYPE PoolType,
    ULONG Pin,
    BOOLEAN Capture,
    PKSDATAFORMAT DataFormat,
    PDMACHANNEL *DmaChannel,
    PSERVICEGROUP *ServiceGroup)
{
    CRk3328HdmiCyclicStream *NewStream;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(OuterUnknown);
    UNREFERENCED_PARAMETER(PoolType);

    CLOG("Cyclic NewStream pin %lu capture %u\n", Pin, Capture);
    if (!Stream || !DmaChannel || !ServiceGroup || Pin != 0 || Capture || !Rk3328HdmiIsFormatSupported(DataFormat))
    {
        CLOG("Cyclic NewStream refused\n");
        return STATUS_NOT_SUPPORTED;
    }
    if (!m_Adapter->ClaimStream())
    {
        CLOG("Cyclic NewStream: stream already claimed\n");
        return STATUS_DEVICE_BUSY;
    }

    if (m_DmaChannel->AllocatedBufferSize() == 0)
    {
        Status = m_DmaChannel->AllocateBuffer(RK3328_HDMI_RING_SIZE, NULL);
        if (!NT_SUCCESS(Status))
        {
            CLOG("Cyclic: AllocateBuffer failed 0x%08lx\n", Status);
            m_Adapter->ReleaseStream();
            return Status;
        }
    }
    m_DmaChannel->SetBufferSize(RK3328_HDMI_RING_SIZE);
    RtlZeroMemory(m_DmaChannel->SystemAddress(), RK3328_HDMI_RING_SIZE);

    Status = m_Adapter->AttachCyclicBuffer(m_DmaChannel->SystemAddress(), m_DmaChannel->PhysicalAddress(),
                                           RK3328_HDMI_RING_SIZE);
    if (!NT_SUCCESS(Status))
    {
        CLOG("Cyclic: AttachCyclicBuffer failed 0x%08lx\n", Status);
        m_Adapter->ReleaseStream();
        return Status;
    }

    NewStream = new (NonPagedPool, TAG_RK3328_HDMI) CRk3328HdmiCyclicStream(m_Adapter, m_ServiceGroup);
    if (!NewStream)
    {
        m_Adapter->DetachCyclicBuffer();
        m_Adapter->ReleaseStream();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    NewStream->AddRef();

    m_DmaChannel->AddRef();
    *DmaChannel = m_DmaChannel;
    m_ServiceGroup->AddRef();
    *ServiceGroup = m_ServiceGroup;
    *Stream = static_cast<PMINIPORTWAVECYCLICSTREAM>(NewStream);
    CLOG("Cyclic NewStream ok\n");
    return STATUS_SUCCESS;
}

NTSTATUS
Rk3328HdmiCreateWaveCyclic(PUNKNOWN *Unknown, CRk3328HdmiAdapter *Adapter)
{
    CRk3328HdmiWaveCyclic *Miniport;

    if (!Unknown || !Adapter)
        return STATUS_INVALID_PARAMETER;
    Miniport = new (NonPagedPool, TAG_RK3328_HDMI) CRk3328HdmiWaveCyclic(Adapter);
    if (!Miniport)
        return STATUS_INSUFFICIENT_RESOURCES;
    Miniport->AddRef();
    *Unknown = static_cast<PMINIPORTWAVECYCLIC>(Miniport);
    return STATUS_SUCCESS;
}

/* ---- stream ------------------------------------------------------------------------------ */

CRk3328HdmiCyclicStream::CRk3328HdmiCyclicStream(CRk3328HdmiAdapter *Adapter, PSERVICEGROUP ServiceGroup)
    : m_Adapter(Adapter), m_ServiceGroup(ServiceGroup), m_State(KSSTATE_STOP), m_IntervalMs(10), m_Timing(0)
{
    m_Adapter->AddRef();
    m_ServiceGroup->AddRef();
    KeInitializeTimer(&m_Timer);
    KeInitializeDpc(&m_TimerDpc, ServiceDpc, this);
}

CRk3328HdmiCyclicStream::~CRk3328HdmiCyclicStream()
{
    InterlockedExchange(&m_Timing, 0);
    KeCancelTimer(&m_Timer);
    KeFlushQueuedDpcs();
    m_Adapter->DetachCyclicBuffer();
    m_Adapter->ReleaseStream();
    m_ServiceGroup->Release();
    m_Adapter->Release();
}

NTSTATUS
NTAPI
CRk3328HdmiCyclicStream::QueryInterface(REFIID InterfaceId, PVOID *Interface)
{
    if (!Interface)
        return STATUS_INVALID_PARAMETER;
    if (IsEqualGUIDAligned(InterfaceId, IID_IUnknown) || IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveCyclicStream))
    {
        *Interface = static_cast<PMINIPORTWAVECYCLICSTREAM>(this);
        AddRef();
        return STATUS_SUCCESS;
    }
    *Interface = NULL;
    return STATUS_NOINTERFACE;
}

VOID
NTAPI
CRk3328HdmiCyclicStream::ServiceDpc(PRKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    CRk3328HdmiCyclicStream *Stream = static_cast<CRk3328HdmiCyclicStream *>(Context);

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    if (!InterlockedCompareExchange(&Stream->m_Timing, 0, 0))
        return;
    Stream->m_Adapter->ApplyGain();
    Stream->m_Adapter->RestartDmaIfStopped();
    Stream->m_ServiceGroup->RequestService();
    /* the timer is periodic: no re-arming here, so DPC time and timer latency do not stretch the period */
}

NTSTATUS
NTAPI
CRk3328HdmiCyclicStream::SetFormat(PKSDATAFORMAT DataFormat)
{
    if (m_State == KSSTATE_RUN)
        return STATUS_INVALID_DEVICE_STATE;
    return Rk3328HdmiIsFormatSupported(DataFormat) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

ULONG
NTAPI
CRk3328HdmiCyclicStream::SetNotificationFreq(ULONG Interval, PULONG FrameSize)
{
    ULONG Bytes;

    if (!FrameSize)
        return 0;
    m_IntervalMs = Interval ? Interval : 10;
    Bytes = (RK3328_HDMI_SAMPLE_RATE * RK3328_HDMI_BLOCK_ALIGN * m_IntervalMs) / 1000;
    Bytes &= ~(RK3328_HDMI_BLOCK_ALIGN - 1);
    *FrameSize = Bytes ? Bytes : RK3328_HDMI_BLOCK_ALIGN;
    CLOG("Cyclic SetNotificationFreq %lu ms -> frame %lu bytes\n", m_IntervalMs, *FrameSize);
    return m_IntervalMs;
}

NTSTATUS
NTAPI
CRk3328HdmiCyclicStream::SetState(KSSTATE State)
{
    NTSTATUS Status;
    LARGE_INTEGER Due;

    Status = m_Adapter->SetStreamState(State);
    CLOG("Cyclic SetState %d -> 0x%08lx\n", (int)State, (ULONG)Status);
    if (!NT_SUCCESS(Status))
        return Status;

    if (State == KSSTATE_RUN)
    {
        if (!InterlockedExchange(&m_Timing, 1))
        {
            Due.QuadPart = -10000LL * m_IntervalMs;
            KeSetTimerEx(&m_Timer, Due, (LONG)m_IntervalMs, &m_TimerDpc);
        }
    }
    else
    {
        InterlockedExchange(&m_Timing, 0);
        KeCancelTimer(&m_Timer);
    }
    m_State = State;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
CRk3328HdmiCyclicStream::GetPosition(PULONG Position)
{
    KSAUDIO_POSITION Pos;
    NTSTATUS Status;

    if (!Position)
        return STATUS_INVALID_PARAMETER;
    Status = m_Adapter->GetPosition(&Pos);
    if (NT_SUCCESS(Status))
        *Position = (ULONG)Pos.PlayOffset;
    return Status;
}

NTSTATUS
NTAPI
CRk3328HdmiCyclicStream::NormalizePhysicalPosition(PLONGLONG PhysicalPosition)
{
    if (!PhysicalPosition)
        return STATUS_INVALID_PARAMETER;
    /* bytes -> 100 ns units */
    *PhysicalPosition = (*PhysicalPosition * 10000000LL) / (RK3328_HDMI_SAMPLE_RATE * RK3328_HDMI_BLOCK_ALIGN);
    return STATUS_SUCCESS;
}

VOID
NTAPI
CRk3328HdmiCyclicStream::Silence(PVOID Buffer, ULONG ByteCount)
{
    RtlZeroMemory(Buffer, ByteCount);
}
