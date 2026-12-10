/*
 * PROJECT:         LiberNT Amlogic SM1 HDMI Audio Driver
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:         Internal driver definitions
 * COPYRIGHT:       Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include <ks.h>
#include <portcls.h>
#include <ksmedia.h>
#include <libernt/drivers/fdtdrv.h>

#define TAG_MESON_SM1_HDMI 'aSmH'
#define MESON_SM1_HDMI_SAMPLE_RATE 48000
#define MESON_SM1_HDMI_CHANNELS 2
#define MESON_SM1_HDMI_BITS_PER_SAMPLE 16
#define MESON_SM1_HDMI_BLOCK_ALIGN 4
#define MESON_SM1_HDMI_MAX_BUFFER_SIZE (256 * 1024)
#define MESON_SM1_HDMI_VOLUME_MINIMUM (-96 * 0x10000)
#define MESON_SM1_HDMI_VOLUME_MAXIMUM 0
#define MESON_SM1_HDMI_VOLUME_STEP (6 * 0x10000)
#define MESON_SM1_HDMI_BUFFER_TAG 'bSmH'

PVOID
__cdecl
operator new(size_t Size, POOL_TYPE PoolType, ULONG Tag);

template <typename Interface> class CUnknownImpl : public Interface
{
  private:
    volatile LONG m_RefCount;

  protected:
    CUnknownImpl() : m_RefCount(0) {}
    virtual ~CUnknownImpl() {}

  public:
    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&m_RefCount); }
    STDMETHODIMP_(ULONG) Release()
    {
        ULONG RefCount = InterlockedDecrement(&m_RefCount);
        if (!RefCount)
            delete this;
        return RefCount;
    }
};

class CMesonSm1HdmiAdapter : public CUnknownImpl<IUnknown>
{
  public:
    CMesonSm1HdmiAdapter();
    virtual ~CMesonSm1HdmiAdapter();

    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    NTSTATUS Initialize(PDEVICE_OBJECT DeviceObject, PDEVICE_OBJECT PhysicalDeviceObject);
    VOID Shutdown();
    NTSTATUS RegisterJackEventPort(PPORTEVENTS PortEvents);
    BOOLEAN ClaimStream();
    VOID ReleaseStream();
    NTSTATUS AllocateBuffer(PPORTWAVERTSTREAM PortStream, ULONG NotificationCount, ULONG RequestedSize,
                            PMDL *AudioBufferMdl, ULONG *ActualSize, ULONG *OffsetFromFirstPage,
                            MEMORY_CACHING_TYPE *CacheType);
    VOID FreeBuffer(PPORTWAVERTSTREAM PortStream, PMDL AudioBufferMdl);
    NTSTATUS SetStreamState(KSSTATE State);
    NTSTATUS GetPosition(PKSAUDIO_POSITION Position);
    NTSTATUS RegisterNotificationEvent(PKEVENT NotificationEvent);
    NTSTATUS UnregisterNotificationEvent(PKEVENT NotificationEvent);
    NTSTATUS GetVolume(ULONG Channel, PLONG Level);
    NTSTATUS SetVolume(ULONG Channel, LONG Level);
    BOOLEAN GetMute();
    VOID SetMute(BOOLEAN Mute);
    BOOLEAN IsSinkConnected();

  private:
    static VOID NTAPI PeriodDpc(PRKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2);
    NTSTATUS OpenHardware(PDEVICE_OBJECT PhysicalDeviceObject);
    VOID CloseHardware();
    NTSTATUS ProgramMpll2();
    NTSTATUS ProgramClocks();
    VOID ProgramAudioPath();
    VOID DisableAudioPath();
    VOID ApplyGain();
    ULONG ReadFrddr(ULONG Offset) const;
    VOID WriteFrddr(ULONG Offset, ULONG Value) const;
    VOID WriteTdmout(ULONG Offset, ULONG Value) const;
    VOID WriteToHdmi(ULONG Value) const;
    UCHAR ReadHdmi(ULONG Offset) const;
    VOID WriteHdmi(UCHAR Value, ULONG Offset) const;
    static ULONG FindChildNamed(PFDT_DRIVER_TREE Tree, ULONG Parent, PCSTR Name);
    static ULONG ReadSoundDai(PFDT_DRIVER_TREE Tree, ULONG Node, PCSTR Property);
    static VOID SetClockBits(PVOID Registers, ULONG Offset, ULONG Mask, ULONG Value);

    FDT_DRIVER_TREE m_Tree;
    BOOLEAN m_TreeOpen;
    PVOID m_Frddr;
    ULONG m_FrddrSize;
    PVOID m_Tdmout;
    ULONG m_TdmoutSize;
    PVOID m_ToHdmiTx;
    ULONG m_ToHdmiTxSize;
    PVOID m_AudioClock;
    ULONG m_AudioClockSize;
    PVOID m_Hhi;
    ULONG m_HhiSize;
    PVOID m_HdmiTx;
    ULONG m_HdmiTxSize;
    PMDL m_AudioBufferMdl;
    PVOID m_AudioBuffer;
    PHYSICAL_ADDRESS m_AudioBufferPhysical;
    ULONG m_AudioBufferSize;
    ULONG m_NotificationCount;
    ULONG m_PeriodBytes;
    ULONG m_LastNotifiedPeriod;
    KSPIN_LOCK m_EventLock;
    PKEVENT m_NotificationEvent;
    KTIMER m_PeriodTimer;
    KDPC m_PeriodTimerDpc;
    volatile LONG m_StreamOpen;
    volatile LONG m_Running;
    volatile LONG m_Mute;
    volatile LONG m_VolumeLevel[MESON_SM1_HDMI_CHANNELS];
    PPORTEVENTS m_JackPortEvents;
    volatile LONG m_SinkConnected;
    volatile LONG m_Shutdown;
};

class CMesonSm1HdmiTopology : public CUnknownImpl<IMiniportTopology>
{
  public:
    explicit CMesonSm1HdmiTopology(CMesonSm1HdmiAdapter *Adapter);
    virtual ~CMesonSm1HdmiTopology();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportTopology;
    CMesonSm1HdmiAdapter *GetAdapter() const { return m_Adapter; }
    VOID AddEventToEventList(PKSEVENT_ENTRY EventEntry);

  private:
    CMesonSm1HdmiAdapter *m_Adapter;
    PPORTEVENTS m_PortEvents;
};

class CMesonSm1HdmiWave : public CUnknownImpl<IMiniportWaveRT>
{
  public:
    explicit CMesonSm1HdmiWave(CMesonSm1HdmiAdapter *Adapter);
    virtual ~CMesonSm1HdmiWave();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportWaveRT;

  private:
    CMesonSm1HdmiAdapter *m_Adapter;
};

class CMesonSm1HdmiStream : public CUnknownImpl<IMiniportWaveRTStreamNotification>
{
  public:
    CMesonSm1HdmiStream(CMesonSm1HdmiAdapter *Adapter, PPORTWAVERTSTREAM PortStream);
    virtual ~CMesonSm1HdmiStream();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportWaveRTStream;
    IMP_IMiniportWaveRTStreamNotification;

  private:
    CMesonSm1HdmiAdapter *m_Adapter;
    PPORTWAVERTSTREAM m_PortStream;
    PMDL m_AudioBufferMdl;
    KSSTATE m_State;
};

typedef struct _MESON_SM1_HDMI_DEVICE_EXTENSION
{
    ULONG_PTR PortClassReserved[64];
    CMesonSm1HdmiAdapter *Adapter;
} MESON_SM1_HDMI_DEVICE_EXTENSION, *PMESON_SM1_HDMI_DEVICE_EXTENSION;

extern PCFILTER_DESCRIPTOR MesonSm1HdmiWaveFilterDescriptor;
extern PCFILTER_DESCRIPTOR MesonSm1HdmiTopologyFilterDescriptor;

BOOLEAN MesonSm1HdmiIsFormatSupported(PKSDATAFORMAT DataFormat);
NTSTATUS MesonSm1HdmiCreateTopology(PUNKNOWN *Unknown, CMesonSm1HdmiAdapter *Adapter);
NTSTATUS MesonSm1HdmiCreateWave(PUNKNOWN *Unknown, CMesonSm1HdmiAdapter *Adapter);
