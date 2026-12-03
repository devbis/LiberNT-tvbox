/*
 * PROJECT:         LiberNT Rockchip RK3328 HDMI Audio Driver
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

#define TAG_RK3328_HDMI 'aRkH'
#define RK3328_HDMI_SAMPLE_RATE 48000
#define RK3328_HDMI_CHANNELS 2
#define RK3328_HDMI_BITS_PER_SAMPLE 16
#define RK3328_HDMI_BLOCK_ALIGN 4
#define RK3328_HDMI_MAX_BUFFER_SIZE (256 * 1024)
/* One DMAC loop pass moves 256 bursts of 8 four-byte beats. */
#define RK3328_HDMI_BUFFER_GRANULE 8192
#define RK3328_HDMI_RING_PASSES    200
#define RK3328_HDMI_VOLUME_MINIMUM (-96 * 0x10000)
#define RK3328_HDMI_VOLUME_MAXIMUM 0
#define RK3328_HDMI_VOLUME_STEP (6 * 0x10000)
/* Power-on level: the HDMI path has no gain stage and full scale is painfully loud. */
#define RK3328_HDMI_VOLUME_DEFAULT 0
/* Full scale is painfully loud and distorts downstream, so 100% on the slider is -30 dB (5 steps of 6 dB). */
#define RK3328_HDMI_OUTPUT_HEADROOM_STEPS 5
/* Bytes ahead of the DMA read pointer that are attenuated each DPC (~21 ms at 48 kHz stereo 16 bit). */
#define RK3328_HDMI_GAIN_LOOKAHEAD 8192
#define RK3328_HDMI_BUFFER_TAG 'bRkH'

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

class CRk3328HdmiAdapter : public CUnknownImpl<IUnknown>
{
  public:
    CRk3328HdmiAdapter();
    virtual ~CRk3328HdmiAdapter();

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
    NTSTATUS AttachCyclicBuffer(PVOID System, PHYSICAL_ADDRESS Physical, ULONG Size);
    VOID DetachCyclicBuffer();
    NTSTATUS SetStreamState(KSSTATE State);
    NTSTATUS GetPosition(PKSAUDIO_POSITION Position);
    VOID RestartDmaIfStopped();
    VOID ApplyGain();
    VOID CopyToDmaRing(ULONG Start, ULONG Length);
    ULONGLONG DmaSourcePhysical() const;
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
    VOID ProgramClocks();
    NTSTATUS ProgramAudioPath();
    VOID DisableAudioPath();
    VOID DumpState(PCSTR Reason) const;
    ULONG ReadI2s(ULONG Offset) const;
    VOID WriteI2s(ULONG Offset, ULONG Value) const;
    ULONG ReadDmac(ULONG Offset) const;
    VOID WriteDmac(ULONG Offset, ULONG Value) const;
    ULONG ReadCru(ULONG Offset) const;
    VOID WriteCru(ULONG Offset, ULONG Value) const;
    ULONG PllRate(ULONG ConOffset) const;
    UCHAR ReadHdmi(ULONG Reg) const;
    VOID WriteHdmi(UCHAR Value, ULONG Reg) const;
    ULONG BuildMicrocode(PUCHAR Code) const;
    BOOLEAN StartDma();
    VOID StopDma();
    static ULONG FindChildNamed(PFDT_DRIVER_TREE Tree, ULONG Parent, PCSTR Name);
    static ULONG ReadSoundDai(PFDT_DRIVER_TREE Tree, ULONG Node, PCSTR Property);

    FDT_DRIVER_TREE m_Tree;
    BOOLEAN m_TreeOpen;
    PVOID m_I2s;
    ULONG m_I2sSize;
    ULONGLONG m_I2sPhysical;
    PVOID m_Dmac;
    ULONG m_DmacSize;
    PVOID m_Cru;
    ULONG m_CruSize;
    PVOID m_HdmiTx;
    ULONG m_HdmiTxSize;
    ULONG m_DmaRequest;
    PVOID m_Microcode;
    PHYSICAL_ADDRESS m_MicrocodePhysical;
    BOOLEAN m_DmaRunning;
    ULONG m_DitherState;
    PVOID m_DmaRing;               /* uncached ring the DMAC reads; filled from the client ring */
    PHYSICAL_ADDRESS m_DmaRingPhysical;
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
    volatile LONG m_VolumeLevel[RK3328_HDMI_CHANNELS];
    PPORTEVENTS m_JackPortEvents;
    volatile LONG m_SinkConnected;
    volatile LONG m_Shutdown;
};

class CRk3328HdmiTopology : public CUnknownImpl<IMiniportTopology>
{
  public:
    explicit CRk3328HdmiTopology(CRk3328HdmiAdapter *Adapter);
    virtual ~CRk3328HdmiTopology();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportTopology;
    CRk3328HdmiAdapter *GetAdapter() const { return m_Adapter; }
    VOID AddEventToEventList(PKSEVENT_ENTRY EventEntry);

  private:
    CRk3328HdmiAdapter *m_Adapter;
    PPORTEVENTS m_PortEvents;
};

class CRk3328HdmiWave : public CUnknownImpl<IMiniportWaveRT>
{
  public:
    explicit CRk3328HdmiWave(CRk3328HdmiAdapter *Adapter);
    virtual ~CRk3328HdmiWave();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportWaveRT;

  private:
    CRk3328HdmiAdapter *m_Adapter;
};

class CRk3328HdmiStream : public CUnknownImpl<IMiniportWaveRTStreamNotification>
{
  public:
    CRk3328HdmiStream(CRk3328HdmiAdapter *Adapter, PPORTWAVERTSTREAM PortStream);
    virtual ~CRk3328HdmiStream();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportWaveRTStream;
    IMP_IMiniportWaveRTStreamNotification;

  private:
    CRk3328HdmiAdapter *m_Adapter;
    PPORTWAVERTSTREAM m_PortStream;
    PMDL m_AudioBufferMdl;
    KSSTATE m_State;
};

#define RK3328_HDMI_RING_SIZE (256 * 1024)

class CRk3328HdmiWaveCyclic : public CUnknownImpl<IMiniportWaveCyclic>
{
  public:
    explicit CRk3328HdmiWaveCyclic(CRk3328HdmiAdapter *Adapter);
    virtual ~CRk3328HdmiWaveCyclic();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportWaveCyclic;

  private:
    CRk3328HdmiAdapter *m_Adapter;
    PPORTWAVECYCLIC m_Port;
    PDMACHANNEL m_DmaChannel;
    PSERVICEGROUP m_ServiceGroup;
};

class CRk3328HdmiCyclicStream : public CUnknownImpl<IMiniportWaveCyclicStream>
{
  public:
    CRk3328HdmiCyclicStream(CRk3328HdmiAdapter *Adapter, PSERVICEGROUP ServiceGroup);
    virtual ~CRk3328HdmiCyclicStream();
    STDMETHODIMP QueryInterface(REFIID InterfaceId, PVOID *Interface);
    IMP_IMiniportWaveCyclicStream;

  private:
    static VOID NTAPI ServiceDpc(PRKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2);

    CRk3328HdmiAdapter *m_Adapter;
    PSERVICEGROUP m_ServiceGroup;
    KSSTATE m_State;
    ULONG m_IntervalMs;
    KTIMER m_Timer;
    KDPC m_TimerDpc;
    volatile LONG m_Timing;
};

typedef struct _RK3328_HDMI_DEVICE_EXTENSION
{
    ULONG_PTR PortClassReserved[64];
    CRk3328HdmiAdapter *Adapter;
} RK3328_HDMI_DEVICE_EXTENSION, *PRK3328_HDMI_DEVICE_EXTENSION;

extern PCFILTER_DESCRIPTOR Rk3328HdmiWaveFilterDescriptor;
extern PCFILTER_DESCRIPTOR Rk3328HdmiTopologyFilterDescriptor;

BOOLEAN Rk3328HdmiIsFormatSupported(PKSDATAFORMAT DataFormat);
NTSTATUS Rk3328HdmiCreateTopology(PUNKNOWN *Unknown, CRk3328HdmiAdapter *Adapter);
NTSTATUS Rk3328HdmiCreateWave(PUNKNOWN *Unknown, CRk3328HdmiAdapter *Adapter);
NTSTATUS Rk3328HdmiCreateWaveCyclic(PUNKNOWN *Unknown, CRk3328HdmiAdapter *Adapter);
