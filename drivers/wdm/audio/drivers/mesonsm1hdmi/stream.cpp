/*
 * PROJECT:         LiberNT Amlogic SM1 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         WaveRT render stream
 * COPYRIGHT:       Copyright 2026 Ahmed Arif <arif193@gmail.com>
 */

#include "private.h"

CMesonSm1HdmiStream::CMesonSm1HdmiStream(CMesonSm1HdmiAdapter *Adapter, PPORTWAVERTSTREAM PortStream)
    : m_Adapter(Adapter), m_PortStream(PortStream), m_AudioBufferMdl(NULL), m_State(KSSTATE_STOP)
{
    m_Adapter->AddRef();
    m_PortStream->AddRef();
}

CMesonSm1HdmiStream::~CMesonSm1HdmiStream()
{
    m_Adapter->SetStreamState(KSSTATE_STOP);
    if (m_AudioBufferMdl)
        m_Adapter->FreeBuffer(m_PortStream, m_AudioBufferMdl);
    m_PortStream->Release();
    m_Adapter->ReleaseStream();
    m_Adapter->Release();
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::QueryInterface(REFIID InterfaceId, PVOID *Interface)
{
    if (!Interface)
        return STATUS_INVALID_PARAMETER;

    if (IsEqualGUIDAligned(InterfaceId, IID_IUnknown) ||
        IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveRTStream) ||
        IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveRTStreamNotification))
    {
        *Interface = static_cast<PMINIPORTWAVERTSTREAMNOTIFICATION>(this);
        AddRef();
        return STATUS_SUCCESS;
    }

    *Interface = NULL;
    return STATUS_NOINTERFACE;
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::SetFormat(PKSDATAFORMAT DataFormat)
{
    if (m_State == KSSTATE_RUN)
        return STATUS_INVALID_DEVICE_STATE;
    return MesonSm1HdmiIsFormatSupported(DataFormat) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::SetState(KSSTATE State)
{
    NTSTATUS Status;

    if (State < KSSTATE_STOP || State > KSSTATE_RUN)
        return STATUS_INVALID_PARAMETER;

    Status = m_Adapter->SetStreamState(State);
    if (NT_SUCCESS(Status))
        m_State = State;
    return Status;
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::GetPosition(PKSAUDIO_POSITION Position)
{
    return m_Adapter->GetPosition(Position);
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::AllocateAudioBuffer(
    ULONG RequestedSize,
    PMDL *AudioBufferMdl,
    ULONG *ActualSize,
    ULONG *OffsetFromFirstPage,
    MEMORY_CACHING_TYPE *CacheType)
{
    NTSTATUS Status;

    if (m_AudioBufferMdl)
        return STATUS_DEVICE_BUSY;
    Status = m_Adapter->AllocateBuffer(
        m_PortStream,
        2,
        RequestedSize,
        AudioBufferMdl,
        ActualSize,
        OffsetFromFirstPage,
        CacheType);
    if (NT_SUCCESS(Status))
        m_AudioBufferMdl = *AudioBufferMdl;
    return Status;
}

VOID
NTAPI
CMesonSm1HdmiStream::FreeAudioBuffer(PMDL AudioBufferMdl, ULONG BufferSize)
{
    UNREFERENCED_PARAMETER(BufferSize);

    if (m_AudioBufferMdl && AudioBufferMdl == m_AudioBufferMdl)
    {
        m_Adapter->FreeBuffer(m_PortStream, m_AudioBufferMdl);
        m_AudioBufferMdl = NULL;
    }
}

VOID
NTAPI
CMesonSm1HdmiStream::GetHWLatency(PKSRTAUDIO_HWLATENCY HardwareLatency)
{
    if (!HardwareLatency)
        return;
    HardwareLatency->FifoSize = 64;
    HardwareLatency->ChipsetDelay = 0;
    HardwareLatency->CodecDelay = 0;
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::GetPositionRegister(PKSRTAUDIO_HWREGISTER Register)
{
    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::GetClockRegister(PKSRTAUDIO_HWREGISTER Register)
{
    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::AllocateBufferWithNotification(
    ULONG NotificationCount,
    ULONG RequestedSize,
    PMDL *AudioBufferMdl,
    ULONG *ActualSize,
    ULONG *OffsetFromFirstPage,
    MEMORY_CACHING_TYPE *CacheType)
{
    NTSTATUS Status;

    if (m_AudioBufferMdl)
        return STATUS_DEVICE_BUSY;

    Status = m_Adapter->AllocateBuffer(
        m_PortStream,
        NotificationCount,
        RequestedSize,
        AudioBufferMdl,
        ActualSize,
        OffsetFromFirstPage,
        CacheType);
    if (NT_SUCCESS(Status))
        m_AudioBufferMdl = *AudioBufferMdl;
    return Status;
}

VOID
NTAPI
CMesonSm1HdmiStream::FreeBufferWithNotification(PMDL AudioBufferMdl, ULONG BufferSize)
{
    UNREFERENCED_PARAMETER(BufferSize);

    if (m_AudioBufferMdl && AudioBufferMdl == m_AudioBufferMdl)
    {
        m_Adapter->FreeBuffer(m_PortStream, m_AudioBufferMdl);
        m_AudioBufferMdl = NULL;
    }
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::RegisterNotificationEvent(PKEVENT NotificationEvent)
{
    return m_Adapter->RegisterNotificationEvent(NotificationEvent);
}

NTSTATUS
NTAPI
CMesonSm1HdmiStream::UnregisterNotificationEvent(PKEVENT NotificationEvent)
{
    return m_Adapter->UnregisterNotificationEvent(NotificationEvent);
}
