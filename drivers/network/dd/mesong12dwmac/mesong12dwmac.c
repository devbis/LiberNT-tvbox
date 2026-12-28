/*
 * PROJECT:     LiberNT ARM64 DWMAC Ethernet Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Amlogic G12A/SM1 and RK3328 DWMAC 3.70a NDIS 6.30 miniport
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "mesong12dwmac.h"

static NDIS_HANDLE MesonGmacDriverHandle;

static const NDIS_OID MesonGmacSupportedOids[] =
{
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_PHYSICAL_MEDIUM,
    OID_GEN_LINK_STATE,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE
};

static VOID
MesonGmacRkWriteMasked(
    _In_ PUCHAR Registers,
    _In_ ULONG Offset,
    _In_ USHORT Mask,
    _In_ USHORT Value);

static __inline ULONG
MesonGmacRead32(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Adapter->RegisterBase + Offset));
}

static __inline VOID
MesonGmacWrite32(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG Offset,
    _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Adapter->RegisterBase + Offset), Value);
}

static BOOLEAN
MesonGmacIsValidMacAddress(
    _In_reads_(ETH_LENGTH_OF_ADDRESS) const UCHAR *MacAddress)
{
    ULONG i;
    BOOLEAN AllZero = TRUE;
    BOOLEAN AllOnes = TRUE;

    for (i = 0; i < ETH_LENGTH_OF_ADDRESS; i++)
    {
        if (MacAddress[i] != 0x00)
            AllZero = FALSE;
        if (MacAddress[i] != 0xff)
            AllOnes = FALSE;
    }

    return !AllZero && !AllOnes && !(MacAddress[0] & 0x01);
}

static PMDL
MesonGmacAllocateMdl(
    _In_ PVOID VirtualAddress,
    _In_ ULONG Length)
{
    PMDL Mdl;

    Mdl = IoAllocateMdl(VirtualAddress, Length, FALSE, FALSE, NULL);
    if (Mdl)
        MmBuildMdlForNonPagedPool(Mdl);

    return Mdl;
}

static VOID
MesonGmacRearmRxDescriptor(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG Index)
{
    PMESONG12_DWMAC_DESCRIPTOR Descriptor = &Adapter->RxRing[Index];

    Descriptor->Des1 = MESONG12_DWMAC_BUFFER_SIZE & MESON_RX_DESC_BUFFER_SIZE_MASK;
    if (Index == MESONG12_DWMAC_RX_RING_SIZE - 1)
        Descriptor->Des1 |= MESON_DESC_END_RING;
    Descriptor->Des2 = Adapter->RxBuffers[Index].PhysicalAddress.LowPart;
    Descriptor->Des3 = 0;
    KeMemoryBarrier();
    Descriptor->Des0 = MESON_DESC_OWN;
    KeMemoryBarrier();
}

static VOID
MesonGmacKickRx(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    MesonGmacWrite32(Adapter, MESON_DMA_RX_POLL, 0);
}

static VOID
MesonGmacApplyPacketFilter(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG Filter = 0;

    if (Adapter->PacketFilter & NDIS_PACKET_TYPE_PROMISCUOUS)
        Filter |= MESON_MAC_FRAME_FILTER_PR;
    if (Adapter->PacketFilter & (NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_MULTICAST))
        Filter |= MESON_MAC_FRAME_FILTER_PM;

    MesonGmacWrite32(Adapter, MESON_MAC_FRAME_FILTER, Filter);
}

static BOOLEAN
MesonGmacShouldIndicateFrame(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_reads_(ETH_LENGTH_OF_ADDRESS) const UCHAR *Destination)
{
    ULONG i;

    if (Adapter->PacketFilter & NDIS_PACKET_TYPE_PROMISCUOUS)
        return TRUE;

    if (Destination[0] == 0xff && Destination[1] == 0xff && Destination[2] == 0xff &&
        Destination[3] == 0xff && Destination[4] == 0xff && Destination[5] == 0xff)
    {
        return (Adapter->PacketFilter & NDIS_PACKET_TYPE_BROADCAST) != 0;
    }

    if (Destination[0] & 1)
    {
        if (Adapter->PacketFilter & NDIS_PACKET_TYPE_ALL_MULTICAST)
            return TRUE;
        if (!(Adapter->PacketFilter & NDIS_PACKET_TYPE_MULTICAST))
            return FALSE;

        for (i = 0; i < Adapter->MulticastCount; i++)
        {
            if (RtlCompareMemory(Destination,
                                 Adapter->MulticastList[i],
                                 ETH_LENGTH_OF_ADDRESS) == ETH_LENGTH_OF_ADDRESS)
            {
                return TRUE;
            }
        }
        return FALSE;
    }

    return ((Adapter->PacketFilter & NDIS_PACKET_TYPE_DIRECTED) != 0) &&
           (RtlCompareMemory(Destination,
                             Adapter->CurrentMacAddress,
                             ETH_LENGTH_OF_ADDRESS) == ETH_LENGTH_OF_ADDRESS);
}

static VOID
MesonGmacWriteMacAddress(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    const UCHAR *Mac = Adapter->CurrentMacAddress;

    MesonGmacWrite32(Adapter, MESON_MAC_ADDR_HIGH0, MESON_MAC_ADDR_ENABLE | ((ULONG)Mac[5] << 8) | Mac[4]);
    MesonGmacWrite32(Adapter, MESON_MAC_ADDR_LOW0,
                  ((ULONG)Mac[3] << 24) | ((ULONG)Mac[2] << 16) | ((ULONG)Mac[1] << 8) | Mac[0]);
}

static VOID
MesonGmacEnableInterrupts(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    MesonGmacWrite32(Adapter, MESON_DMA_INTERRUPT_ENABLE, MESONG12_DWMAC_INT_MASK);
}

static VOID
MesonGmacDisableInterrupts(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    MesonGmacWrite32(Adapter, MESON_DMA_INTERRUPT_ENABLE, 0);
}

static VOID
MesonGmacStopHardware(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG i;

    if (!Adapter->RegisterBase || !Adapter->HardwarePowered)
        return;

    MesonGmacWrite32(Adapter, MESON_DMA_INTERRUPT_ENABLE, 0);
    MesonGmacWrite32(Adapter, MESON_DMA_OPERATION_MODE,
                  MesonGmacRead32(Adapter, MESON_DMA_OPERATION_MODE) &
                  ~(MESON_DMA_OPERATION_ST | MESON_DMA_OPERATION_SR));
    MesonGmacWrite32(Adapter, MESON_MAC_CONFIG,
                  MesonGmacRead32(Adapter, MESON_MAC_CONFIG) &
                  ~(MESON_MAC_CONFIG_TE | MESON_MAC_CONFIG_RE));
    MesonGmacWrite32(Adapter, MESON_DMA_BUS_MODE, MESON_DMA_BUS_MODE_SWR);
    for (i = 0; i < 10000; i++)
    {
        if (!(MesonGmacRead32(Adapter, MESON_DMA_BUS_MODE) & MESON_DMA_BUS_MODE_SWR))
            break;
        KeStallExecutionProcessor(10);
    }
    if (i == 10000)
        DPRINT1("MESONG12_DWMAC: DMA software reset on stop did not complete\n");
    MesonGmacWrite32(Adapter, MESON_DMA_STATUS, MESON_DMA_STATUS_ALL);
    Adapter->HardwarePowered = FALSE;
}

static VOID
MesonGmacUnmapResources(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    if (Adapter->EfuseMapped)
    {
        MmUnmapIoSpace(Adapter->EfuseOutputBase, Adapter->EfuseOutputLength);
        Adapter->EfuseOutputBase = NULL;
        Adapter->EfuseMapped = FALSE;
    }
    if (Adapter->GpioPullEnableMapped)
    {
        MmUnmapIoSpace(Adapter->GpioPullEnableBase, Adapter->GpioPullEnableLength);
        Adapter->GpioPullEnableBase = NULL;
        Adapter->GpioPullEnableMapped = FALSE;
    }
    if (Adapter->GpioDriveMapped)
    {
        MmUnmapIoSpace(Adapter->GpioDriveBase, Adapter->GpioDriveLength);
        Adapter->GpioDriveBase = NULL;
        Adapter->GpioDriveMapped = FALSE;
    }
    if (Adapter->GpioMuxMapped)
    {
        MmUnmapIoSpace(Adapter->GpioMuxBase, Adapter->GpioMuxLength);
        Adapter->GpioMuxBase = NULL;
        Adapter->GpioMuxMapped = FALSE;
    }
    if (Adapter->GpioMapped)
    {
        MmUnmapIoSpace(Adapter->GpioRegisterBase, Adapter->GpioRegisterLength);
        Adapter->GpioRegisterBase = NULL;
        Adapter->GpioMapped = FALSE;
    }
    if (Adapter->MdioMuxMapped)
    {
        MmUnmapIoSpace(Adapter->MdioMuxBase, Adapter->MdioMuxLength);
        Adapter->MdioMuxBase = NULL;
        Adapter->MdioMuxMapped = FALSE;
    }
    if (Adapter->RkGrfMapped)
    {
        MmUnmapIoSpace(Adapter->RkGrfBase, Adapter->RkGrfLength);
        Adapter->RkGrfBase = NULL;
        Adapter->RkGrfMapped = FALSE;
    }
    if (Adapter->RkCruMapped)
    {
        MmUnmapIoSpace(Adapter->RkCruBase, Adapter->RkCruLength);
        Adapter->RkCruBase = NULL;
        Adapter->RkCruMapped = FALSE;
    }
    if (Adapter->HhiMapped)
    {
        MmUnmapIoSpace(Adapter->HhiRegisterBase, Adapter->HhiRegisterLength);
        Adapter->HhiRegisterBase = NULL;
        Adapter->HhiMapped = FALSE;
    }
    if (Adapter->PrgMapped)
    {
        MmUnmapIoSpace(Adapter->PrgRegisterBase, Adapter->PrgRegisterLength);
        Adapter->PrgRegisterBase = NULL;
        Adapter->PrgMapped = FALSE;
    }
    if (Adapter->RegisterBase)
    {
        NdisMUnmapIoSpace(Adapter->MiniportHandle,
                          Adapter->RegisterBase,
                          Adapter->RegisterLength);
        Adapter->RegisterBase = NULL;
    }
}

static VOID
MesonGmacFreeDatapath(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG i;

    Adapter->DatapathReady = FALSE;

    for (i = 0; i < MESONG12_DWMAC_TX_RING_SIZE; i++)
    {
        if (Adapter->TxBuffers[i].VirtualAddress)
        {
            MmFreeContiguousMemorySpecifyCache(Adapter->TxBuffers[i].VirtualAddress,
                                               MESONG12_DWMAC_BUFFER_SIZE,
                                               MmNonCached);
            Adapter->TxBuffers[i].VirtualAddress = NULL;
        }
    }

    for (i = 0; i < MESONG12_DWMAC_RX_RING_SIZE; i++)
    {
        if (Adapter->RxBuffers[i].NetBufferList)
        {
            NdisFreeNetBufferList(Adapter->RxBuffers[i].NetBufferList);
            Adapter->RxBuffers[i].NetBufferList = NULL;
            Adapter->RxBuffers[i].Indicated = FALSE;
        }
        if (Adapter->RxBuffers[i].Mdl)
        {
            IoFreeMdl(Adapter->RxBuffers[i].Mdl);
            Adapter->RxBuffers[i].Mdl = NULL;
        }
        if (Adapter->RxBuffers[i].VirtualAddress)
        {
            MmFreeContiguousMemorySpecifyCache(Adapter->RxBuffers[i].VirtualAddress,
                                               MESONG12_DWMAC_BUFFER_SIZE,
                                               MmNonCached);
            Adapter->RxBuffers[i].VirtualAddress = NULL;
        }
    }

    if (Adapter->RxNblPool)
    {
        NdisFreeNetBufferListPool(Adapter->RxNblPool);
        Adapter->RxNblPool = NULL;
    }

    if (Adapter->RxRing)
    {
        MmFreeContiguousMemorySpecifyCache(Adapter->RxRing, Adapter->RxRingLength, MmNonCached);
        Adapter->RxRing = NULL;
    }

    if (Adapter->TxRing)
    {
        MmFreeContiguousMemorySpecifyCache(Adapter->TxRing, Adapter->TxRingLength, MmNonCached);
        Adapter->TxRing = NULL;
    }
}

static PVOID
MesonGmacAllocateDmaMemory(
    _In_ ULONG Length,
    _Out_ PNDIS_PHYSICAL_ADDRESS Physical)
{
    PHYSICAL_ADDRESS Low, High, Boundary;
    PVOID Va;

    Low.QuadPart = 0;
    High.QuadPart = MESONG12_DWMAC_DMA_LIMIT;
    Boundary.QuadPart = 0;
    Physical->QuadPart = 0;

    Va = MmAllocateContiguousMemorySpecifyCache(Length, Low, High, Boundary, MmNonCached);
    if (!Va)
        return NULL;

    *Physical = MmGetPhysicalAddress(Va);
    if ((ULONG64)Physical->QuadPart + Length - 1 > MESONG12_DWMAC_DMA_LIMIT)
    {
        MmFreeContiguousMemorySpecifyCache(Va, Length, MmNonCached);
        Physical->QuadPart = 0;
        return NULL;
    }

    return Va;
}

static NDIS_STATUS
MesonGmacAllocateReceivePath(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParams;
    ULONG i;

    RtlZeroMemory(&PoolParams, sizeof(PoolParams));
    PoolParams.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParams.Header.Size = sizeof(PoolParams);
    PoolParams.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    PoolParams.fAllocateNetBuffer = TRUE;
    PoolParams.PoolTag = MESONG12_DWMAC_TAG;
    PoolParams.DataSize = 0;

    Adapter->RxNblPool = NdisAllocateNetBufferListPool(Adapter->MiniportHandle, &PoolParams);
    if (!Adapter->RxNblPool)
        return NDIS_STATUS_RESOURCES;

    Adapter->RxRingLength = sizeof(MESONG12_DWMAC_DESCRIPTOR) * MESONG12_DWMAC_RX_RING_SIZE;
    Adapter->RxRing = MesonGmacAllocateDmaMemory(Adapter->RxRingLength, &Adapter->RxRingPhysical);
    if (!Adapter->RxRing)
        return NDIS_STATUS_RESOURCES;

    RtlZeroMemory(Adapter->RxRing, Adapter->RxRingLength);
    for (i = 0; i < MESONG12_DWMAC_RX_RING_SIZE; i++)
    {
        Adapter->RxBuffers[i].VirtualAddress =
            MesonGmacAllocateDmaMemory(MESONG12_DWMAC_BUFFER_SIZE, &Adapter->RxBuffers[i].PhysicalAddress);
        if (!Adapter->RxBuffers[i].VirtualAddress)
            return NDIS_STATUS_RESOURCES;

        Adapter->RxBuffers[i].Mdl =
            MesonGmacAllocateMdl(Adapter->RxBuffers[i].VirtualAddress, MESONG12_DWMAC_BUFFER_SIZE);
        if (!Adapter->RxBuffers[i].Mdl)
            return NDIS_STATUS_RESOURCES;

        Adapter->RxBuffers[i].NetBufferList =
            NdisAllocateNetBufferAndNetBufferList(Adapter->RxNblPool, 0, 0,
                                                  Adapter->RxBuffers[i].Mdl, 0, 0);
        if (!Adapter->RxBuffers[i].NetBufferList)
            return NDIS_STATUS_RESOURCES;
        Adapter->RxBuffers[i].NetBufferList->SourceHandle = Adapter->MiniportHandle;

        MesonGmacRearmRxDescriptor(Adapter, i);
    }

    Adapter->RxTail = 0;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
MesonGmacAllocateTransmitPath(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG i;

    Adapter->TxRingLength = sizeof(MESONG12_DWMAC_DESCRIPTOR) * MESONG12_DWMAC_TX_RING_SIZE;
    Adapter->TxRing = MesonGmacAllocateDmaMemory(Adapter->TxRingLength, &Adapter->TxRingPhysical);
    if (!Adapter->TxRing)
        return NDIS_STATUS_RESOURCES;

    RtlZeroMemory(Adapter->TxRing, Adapter->TxRingLength);
    for (i = 0; i < MESONG12_DWMAC_TX_RING_SIZE; i++)
    {
        Adapter->TxBuffers[i].VirtualAddress =
            MesonGmacAllocateDmaMemory(MESONG12_DWMAC_BUFFER_SIZE, &Adapter->TxBuffers[i].PhysicalAddress);
        if (!Adapter->TxBuffers[i].VirtualAddress)
            return NDIS_STATUS_RESOURCES;
        Adapter->TxRing[i].Des1 = (i == MESONG12_DWMAC_TX_RING_SIZE - 1) ? MESON_DESC_END_RING : 0;
    }
    KeMemoryBarrier();

    Adapter->TxHead = 0;
    Adapter->TxTail = 0;
    Adapter->TxFree = MESONG12_DWMAC_TX_RING_SIZE - 1;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
MesonGmacInitializeDatapath(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    NDIS_STATUS Status;
    ULONG Value;

    Status = MesonGmacAllocateReceivePath(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = MesonGmacAllocateTransmitPath(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    MesonGmacWrite32(Adapter, MESON_DMA_TX_DESC_BASE, Adapter->TxRingPhysical.LowPart);
    MesonGmacWrite32(Adapter, MESON_DMA_RX_DESC_BASE, Adapter->RxRingPhysical.LowPart);
    MesonGmacWrite32(Adapter, MESON_DMA_TX_POLL, 0);
    Value = MesonGmacRead32(Adapter, MESON_DMA_OPERATION_MODE);
    MesonGmacWrite32(Adapter, MESON_DMA_OPERATION_MODE,
                  Value | MESON_DMA_OPERATION_ST | MESON_DMA_OPERATION_SR);
    MesonGmacKickRx(Adapter);

    Value = MesonGmacRead32(Adapter, MESON_MAC_CONFIG);
    MesonGmacWrite32(Adapter, MESON_MAC_CONFIG,
                  Value | MESON_MAC_CONFIG_TE | MESON_MAC_CONFIG_RE);

    Adapter->DatapathReady = TRUE;
    return NDIS_STATUS_SUCCESS;

Failure:
    MesonGmacFreeDatapath(Adapter);
    return Status;
}

static BOOLEAN
MesonGmacWaitMdioIdle(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG i;

    for (i = 0; i < 1000; i++)
    {
        if (!(MesonGmacRead32(Adapter, MESON_MAC_GMII_ADDR) & MESON_GMII_ADDR_BUSY))
            return TRUE;

        KeStallExecutionProcessor(10);
    }

    return FALSE;
}

static NDIS_STATUS
MesonGmacMdioRead(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ UCHAR PhyAddress,
    _In_ UCHAR Register,
    _Out_ PUSHORT Value)
{
    NDIS_STATUS Status = NDIS_STATUS_FAILURE;

    *Value = 0xffff;
    NdisAcquireSpinLock(&Adapter->MdioLock);
    if (MesonGmacWaitMdioIdle(Adapter))
    {
        MesonGmacWrite32(Adapter, MESON_MAC_GMII_ADDR,
                      ((ULONG)(PhyAddress & 0x1f) << MESON_GMII_ADDR_PHY_SHIFT) |
                      ((ULONG)(Register & 0x1f) << MESON_GMII_ADDR_REG_SHIFT) |
                      (MESON_GMII_ADDR_CSR_250_300M << MESON_GMII_ADDR_CSR_SHIFT) |
                      MESON_GMII_ADDR_READ | MESON_GMII_ADDR_BUSY);
        if (MesonGmacWaitMdioIdle(Adapter))
        {
            *Value = (USHORT)MesonGmacRead32(Adapter, MESON_MAC_GMII_DATA);
            Status = NDIS_STATUS_SUCCESS;
        }
    }
    NdisReleaseSpinLock(&Adapter->MdioLock);
    return Status;
}

static NDIS_STATUS
MesonGmacMdioWrite(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ UCHAR PhyAddress,
    _In_ UCHAR Register,
    _In_ USHORT Value)
{
    NDIS_STATUS Status = NDIS_STATUS_FAILURE;

    NdisAcquireSpinLock(&Adapter->MdioLock);
    if (MesonGmacWaitMdioIdle(Adapter))
    {
        MesonGmacWrite32(Adapter, MESON_MAC_GMII_DATA, Value);
        MesonGmacWrite32(Adapter, MESON_MAC_GMII_ADDR,
                      ((ULONG)(PhyAddress & 0x1f) << MESON_GMII_ADDR_PHY_SHIFT) |
                      ((ULONG)(Register & 0x1f) << MESON_GMII_ADDR_REG_SHIFT) |
                      (MESON_GMII_ADDR_CSR_250_300M << MESON_GMII_ADDR_CSR_SHIFT) |
                      MESON_GMII_ADDR_WRITE | MESON_GMII_ADDR_BUSY);
        if (MesonGmacWaitMdioIdle(Adapter))
            Status = NDIS_STATUS_SUCCESS;
    }
    NdisReleaseSpinLock(&Adapter->MdioLock);
    return Status;
}

static BOOLEAN
MesonGmacReadPhyId(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ UCHAR PhyAddress,
    _Out_ PULONG PhyId)
{
    USHORT Id1, Id2;

    *PhyId = 0;
    if (MesonGmacMdioRead(Adapter, PhyAddress, MESON_MII_PHYSID1, &Id1) != NDIS_STATUS_SUCCESS ||
        MesonGmacMdioRead(Adapter, PhyAddress, MESON_MII_PHYSID2, &Id2) != NDIS_STATUS_SUCCESS)
    {
        return FALSE;
    }

    *PhyId = ((ULONG)Id1 << 16) | Id2;
    return (Id1 != 0x0000 || Id2 != 0x0000) && (Id1 != 0xffff || Id2 != 0xffff);
}

static BOOLEAN
MesonGmacProbePhy(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    UCHAR Address;

    if (MesonGmacReadPhyId(Adapter, Adapter->PhyAddress, &Adapter->PhyId))
    {
        if (!Adapter->Rockchip || Adapter->PhyId == 0x1234d400u)
            return TRUE;
        return FALSE;
    }

    if (Adapter->Rockchip)
        return FALSE;

    for (Address = 0; Address < 32; Address++)
    {
        if (MesonGmacReadPhyId(Adapter, Address, &Adapter->PhyId))
        {
            Adapter->PhyAddress = Address;
            return TRUE;
        }
    }

    Adapter->PhyId = 0;
    return FALSE;
}

static VOID
MesonGmacConfigurePhy(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    USHORT Value;
    BOOLEAN Restart = FALSE;

    if (MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_ADVERTISE, &Value) == NDIS_STATUS_SUCCESS &&
        (Value & (MESON_ADVERTISE_ALL | MESON_ADVERTISE_CSMA)) !=
        (MESON_ADVERTISE_ALL | MESON_ADVERTISE_CSMA))
    {
        MesonGmacMdioWrite(Adapter, Adapter->PhyAddress, MESON_MII_ADVERTISE,
                           Value | MESON_ADVERTISE_ALL | MESON_ADVERTISE_CSMA);
        Restart = TRUE;
    }

    if (!Adapter->Rockchip &&
        MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_CTRL1000, &Value) == NDIS_STATUS_SUCCESS &&
        !(Value & MESON_ADVERTISE_1000FULL))
    {
        MesonGmacMdioWrite(Adapter, Adapter->PhyAddress, MESON_MII_CTRL1000,
                           Value | MESON_ADVERTISE_1000FULL);
        Restart = TRUE;
    }

    if (MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_BMCR, &Value) == NDIS_STATUS_SUCCESS &&
        (Restart || !(Value & MESON_BMCR_ANENABLE)))
    {
        MesonGmacMdioWrite(Adapter, Adapter->PhyAddress, MESON_MII_BMCR,
                           Value | MESON_BMCR_ANENABLE | MESON_BMCR_ANRESTART);
    }
}

static VOID
MesonGmacApplyLinkState(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG Config;

    if (Adapter->MediaConnectState != MediaConnectStateConnected)
        return;

    Config = MesonGmacRead32(Adapter, MESON_MAC_CONFIG);
    Config &= ~(MESON_MAC_CONFIG_PS | MESON_MAC_CONFIG_FES | MESON_MAC_CONFIG_DM);
    if (Adapter->LinkSpeed == MESONG12_DWMAC_LINK_SPEED_100M)
        Config |= MESON_MAC_CONFIG_PS | MESON_MAC_CONFIG_FES;
    else if (Adapter->LinkSpeed == MESONG12_DWMAC_LINK_SPEED_10M)
        Config |= MESON_MAC_CONFIG_PS;
    if (Adapter->MediaDuplexState == MediaDuplexStateFull)
        Config |= MESON_MAC_CONFIG_DM;
    MesonGmacWrite32(Adapter, MESON_MAC_CONFIG, Config);

    if (Adapter->Rockchip)
    {
        USHORT SpeedMask = (1u << 2) | (1u << 7);
        USHORT SpeedValue = (Adapter->LinkSpeed == MESONG12_DWMAC_LINK_SPEED_100M) ? SpeedMask : 0;
        MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                               RK3328_GRF_MAC_CON2,
                               SpeedMask,
                               SpeedValue);
    }
}

static BOOLEAN
MesonGmacRefreshLink(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    NDIS_MEDIA_CONNECT_STATE OldConnectState = Adapter->MediaConnectState;
    NDIS_MEDIA_DUPLEX_STATE OldDuplexState = Adapter->MediaDuplexState;
    ULONG64 OldLinkSpeed = Adapter->LinkSpeed;
    USHORT Bmcr = 0, Bmsr = 0, Advertise = 0, Lpa = 0, Control1000 = 0, Status1000 = 0;
    BOOLEAN LinkChanged;

    if (MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_BMCR, &Bmcr) != NDIS_STATUS_SUCCESS ||
        (Bmcr & MESON_BMCR_ANRESTART) ||
        MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_BMSR, &Bmsr) != NDIS_STATUS_SUCCESS ||
        MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_BMSR, &Bmsr) != NDIS_STATUS_SUCCESS ||
        !(Bmsr & MESON_BMSR_LSTATUS) ||
        ((Bmcr & MESON_BMCR_ANENABLE) && !(Bmsr & MESON_BMSR_ANEGCOMPLETE)))
    {
        Adapter->MediaConnectState = MediaConnectStateDisconnected;
        Adapter->MediaDuplexState = MediaDuplexStateUnknown;
        Adapter->LinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    }
    else
    {
        Adapter->MediaConnectState = MediaConnectStateConnected;
        Adapter->MediaDuplexState = MediaDuplexStateHalf;
        Adapter->LinkSpeed = MESONG12_DWMAC_LINK_SPEED_10M;

        if (MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_ADVERTISE, &Advertise) != NDIS_STATUS_SUCCESS ||
            MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_LPA, &Lpa) != NDIS_STATUS_SUCCESS ||
            (!Adapter->Rockchip &&
             (MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_CTRL1000, &Control1000) != NDIS_STATUS_SUCCESS ||
              MesonGmacMdioRead(Adapter, Adapter->PhyAddress, MESON_MII_STAT1000, &Status1000) != NDIS_STATUS_SUCCESS)))
        {
            Adapter->MediaConnectState = MediaConnectStateDisconnected;
            Adapter->MediaDuplexState = MediaDuplexStateUnknown;
            Adapter->LinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
        }
        else if (!Adapter->Rockchip &&
                 (Control1000 & MESON_ADVERTISE_1000FULL) && (Status1000 & MESON_LPA_1000FULL))
        {
            Adapter->LinkSpeed = MESONG12_DWMAC_LINK_SPEED_1G;
            Adapter->MediaDuplexState = MediaDuplexStateFull;
        }
        else if (!Adapter->Rockchip &&
                 (Control1000 & MESON_ADVERTISE_1000HALF) && (Status1000 & MESON_LPA_1000HALF))
        {
            Adapter->LinkSpeed = MESONG12_DWMAC_LINK_SPEED_1G;
        }
        else if ((Advertise & MESON_ADVERTISE_100FULL) && (Lpa & MESON_ADVERTISE_100FULL))
        {
            Adapter->LinkSpeed = MESONG12_DWMAC_LINK_SPEED_100M;
            Adapter->MediaDuplexState = MediaDuplexStateFull;
        }
        else if ((Advertise & MESON_ADVERTISE_100HALF) && (Lpa & MESON_ADVERTISE_100HALF))
        {
            Adapter->LinkSpeed = MESONG12_DWMAC_LINK_SPEED_100M;
        }
        else if ((Advertise & MESON_ADVERTISE_10FULL) && (Lpa & MESON_ADVERTISE_10FULL))
        {
            Adapter->MediaDuplexState = MediaDuplexStateFull;
        }
        else if (!(Advertise & MESON_ADVERTISE_10HALF) || !(Lpa & MESON_ADVERTISE_10HALF))
        {
            Adapter->MediaConnectState = MediaConnectStateDisconnected;
            Adapter->MediaDuplexState = MediaDuplexStateUnknown;
            Adapter->LinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
        }
    }

    LinkChanged = OldConnectState != Adapter->MediaConnectState ||
                  OldDuplexState != Adapter->MediaDuplexState ||
                  OldLinkSpeed != Adapter->LinkSpeed;
    if (LinkChanged)
    {
        MesonGmacApplyLinkState(Adapter);
        DPRINT1("MESONG12_DWMAC: PHY%u link %s speed %I64u duplex %s\n",
                Adapter->PhyAddress,
                (Adapter->MediaConnectState == MediaConnectStateConnected) ? "up" : "down",
                Adapter->LinkSpeed,
                (Adapter->MediaDuplexState == MediaDuplexStateFull) ? "full" : "half");
    }

    return LinkChanged;
}

static VOID
MesonGmacIndicateLinkState(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    NDIS_STATUS_INDICATION StatusIndication;
    NDIS_LINK_STATE LinkState;

    RtlZeroMemory(&LinkState, sizeof(LinkState));
    LinkState.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    LinkState.Header.Size = sizeof(NDIS_LINK_STATE);
    LinkState.MediaConnectState = Adapter->MediaConnectState;
    LinkState.MediaDuplexState = Adapter->MediaDuplexState;
    LinkState.XmitLinkSpeed = Adapter->LinkSpeed;
    LinkState.RcvLinkSpeed = Adapter->LinkSpeed;
    LinkState.PauseFunctions = NdisPauseFunctionsUnsupported;

    RtlZeroMemory(&StatusIndication, sizeof(StatusIndication));
    StatusIndication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    StatusIndication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    StatusIndication.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    StatusIndication.SourceHandle = Adapter->MiniportHandle;
    StatusIndication.StatusCode = NDIS_STATUS_LINK_STATE;
    StatusIndication.StatusBuffer = &LinkState;
    StatusIndication.StatusBufferSize = sizeof(LinkState);

    NdisMIndicateStatusEx(Adapter->MiniportHandle, &StatusIndication);
}

static VOID
MesonGmacDrainTxCompletions(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    PNET_BUFFER_LIST CompleteHead = NULL;
    PNET_BUFFER_LIST CompleteTail = NULL;

    if (!Adapter->DatapathReady)
        return;

    NdisAcquireSpinLock(&Adapter->TxLock);

    while (Adapter->TxTail != Adapter->TxHead)
    {
        ULONG Index = Adapter->TxTail;
        ULONG Des0;
        PMESONG12_DWMAC_TX_BUFFER TxBuffer = &Adapter->TxBuffers[Index];

        KeMemoryBarrier();
        Des0 = Adapter->TxRing[Index].Des0;
        if (Des0 & MESON_DESC_OWN)
            break;

        if (Des0 & MESON_TX_DESC_ERROR_SUMMARY)
        {
            Adapter->TxErrors++;
            if (TxBuffer->NetBufferList)
                NET_BUFFER_LIST_STATUS(TxBuffer->NetBufferList) = NDIS_STATUS_FAILURE;
        }
        else
        {
            Adapter->TxPackets++;
            Adapter->TxBytes += TxBuffer->Length;
        }

        if (TxBuffer->EndOfNetBufferList && TxBuffer->NetBufferList)
        {
            PNET_BUFFER_LIST NetBufferList = TxBuffer->NetBufferList;

            if (NET_BUFFER_LIST_STATUS(NetBufferList) == NDIS_STATUS_PENDING)
                NET_BUFFER_LIST_STATUS(NetBufferList) = NDIS_STATUS_SUCCESS;
            NET_BUFFER_LIST_NEXT_NBL(NetBufferList) = NULL;
            if (!CompleteHead)
                CompleteHead = NetBufferList;
            else
                NET_BUFFER_LIST_NEXT_NBL(CompleteTail) = NetBufferList;
            CompleteTail = NetBufferList;
        }
        TxBuffer->Length = 0;
        TxBuffer->NetBufferList = NULL;
        TxBuffer->EndOfNetBufferList = FALSE;
        Adapter->TxTail = (Index + 1) % MESONG12_DWMAC_TX_RING_SIZE;
        Adapter->TxFree++;
    }

    NdisReleaseSpinLock(&Adapter->TxLock);

    if (CompleteHead)
    {
        ULONG Flags = 0;

        if (KeGetCurrentIrql() == DISPATCH_LEVEL)
            Flags |= NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL;
        NdisMSendNetBufferListsComplete(Adapter->MiniportHandle, CompleteHead, Flags);
    }
}

static NDIS_STATUS
MesonGmacCopyNetBuffer(
    _In_ PNET_BUFFER NetBuffer,
    _Out_writes_bytes_(DestinationLength) PVOID Destination,
    _In_ ULONG DestinationLength,
    _Out_ PULONG BytesCopied)
{
    PMDL Mdl;
    ULONG MdlOffset;
    SIZE_T Remaining;
    ULONG Copied;

    *BytesCopied = 0;
    Remaining = NET_BUFFER_DATA_LENGTH(NetBuffer);
    if (Remaining > DestinationLength)
        return NDIS_STATUS_BUFFER_OVERFLOW;

    Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    MdlOffset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    Copied = 0;

    while (Remaining)
    {
        PVOID Source;
        ULONG MdlLength;
        ULONG CopyLength;

        if (!Mdl)
            return NDIS_STATUS_INVALID_PACKET;

        MdlLength = MmGetMdlByteCount(Mdl);
        if (MdlOffset >= MdlLength)
        {
            Mdl = Mdl->Next;
            MdlOffset = 0;
            continue;
        }

        CopyLength = MdlLength - MdlOffset;
        if (CopyLength > Remaining)
            CopyLength = (ULONG)Remaining;

        Source = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
        if (!Source)
            return NDIS_STATUS_RESOURCES;

        RtlCopyMemory((PUCHAR)Destination + Copied,
                      (PUCHAR)Source + MdlOffset,
                      CopyLength);

        Copied += CopyLength;
        Remaining -= CopyLength;
        Mdl = Mdl->Next;
        MdlOffset = 0;
    }

    *BytesCopied = Copied;
    return NDIS_STATUS_SUCCESS;
}

static BOOLEAN
MesonGmacReceivePending(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    BOOLEAN Pending;

    if (!Adapter->DatapathReady || !Adapter->RxRing)
        return FALSE;

    NdisAcquireSpinLock(&Adapter->RxLock);
    KeMemoryBarrier();
    Pending = !Adapter->RxBuffers[Adapter->RxTail].Indicated &&
              !(Adapter->RxRing[Adapter->RxTail].Des0 & MESON_DESC_OWN);
    NdisReleaseSpinLock(&Adapter->RxLock);
    return Pending;
}

static VOID
MesonGmacPollReceive(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG Budget)
{
    PNET_BUFFER_LIST NblChain = NULL;
    PNET_BUFFER_LIST LastNbl = NULL;
    ULONG Received = 0;
    BOOLEAN Rearmed = FALSE;

    if (!Adapter->DatapathReady || !Adapter->RxRing)
        return;

    NdisAcquireSpinLock(&Adapter->RxLock);

    while (Budget-- > 0)
    {
        ULONG Index = Adapter->RxTail;
        PMESONG12_DWMAC_RX_BUFFER RxBuffer = &Adapter->RxBuffers[Index];
        PNET_BUFFER_LIST Nbl;
        PNET_BUFFER Nb;
        ULONG Des0;
        ULONG Length;

        if (RxBuffer->Indicated)
            break;

        KeMemoryBarrier();
        Des0 = Adapter->RxRing[Index].Des0;
        if (Des0 & MESON_DESC_OWN)
            break;
        KeMemoryBarrier();

        Length = (Des0 & MESON_RX_DESC_FRAME_LENGTH_MASK) >> 16;
        if ((Des0 & (MESON_RX_DESC_FIRST | MESON_RX_DESC_LAST)) !=
                (MESON_RX_DESC_FIRST | MESON_RX_DESC_LAST) ||
            (Des0 & MESON_RX_DESC_ERROR_SUMMARY) ||
            Length < ETH_LENGTH_OF_ADDRESS * 2 + 2 + MESONG12_DWMAC_FCS_SIZE ||
            Length > MESONG12_DWMAC_FRAME_SIZE + MESONG12_DWMAC_FCS_SIZE)
        {
            Adapter->RxErrors++;
            MesonGmacRearmRxDescriptor(Adapter, Index);
            Rearmed = TRUE;
            Adapter->RxTail = (Index + 1) % MESONG12_DWMAC_RX_RING_SIZE;
            continue;
        }

        Length -= MESONG12_DWMAC_FCS_SIZE;
        if (!MesonGmacShouldIndicateFrame(Adapter, RxBuffer->VirtualAddress))
        {
            MesonGmacRearmRxDescriptor(Adapter, Index);
            Rearmed = TRUE;
            Adapter->RxTail = (Index + 1) % MESONG12_DWMAC_RX_RING_SIZE;
            continue;
        }

        Nbl = RxBuffer->NetBufferList;
        Nb = NET_BUFFER_LIST_FIRST_NB(Nbl);
        NET_BUFFER_CURRENT_MDL(Nb) = RxBuffer->Mdl;
        NET_BUFFER_CURRENT_MDL_OFFSET(Nb) = 0;
        NET_BUFFER_DATA_LENGTH(Nb) = Length;
        RxBuffer->Indicated = TRUE;
        Nbl->SourceHandle = Adapter->MiniportHandle;
        NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
        NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0] = (PVOID)(ULONG_PTR)Index;
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        if (!NblChain)
            NblChain = Nbl;
        else
            NET_BUFFER_LIST_NEXT_NBL(LastNbl) = Nbl;
        LastNbl = Nbl;
        Received++;
        Adapter->RxPackets++;
        Adapter->RxBytes += Length;
        Adapter->RxTail = (Index + 1) % MESONG12_DWMAC_RX_RING_SIZE;
    }

    if (Rearmed)
        MesonGmacKickRx(Adapter);

    NdisReleaseSpinLock(&Adapter->RxLock);

    if (NblChain)
    {
        ULONG Flags = 0;

        if (KeGetCurrentIrql() == DISPATCH_LEVEL)
            Flags |= NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL;

        NdisMIndicateReceiveNetBufferLists(Adapter->MiniportHandle,
                                           NblChain,
                                           0,
                                           Received,
                                           Flags);
    }
}

static BOOLEAN NTAPI
MesonGmacInterrupt(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)ServiceContext;
    ULONG Status;

    UNREFERENCED_PARAMETER(Interrupt);

    Status = MesonGmacRead32(Adapter, MESON_DMA_STATUS);
    if (!(Status & MESON_DMA_STATUS_ALL))
        return FALSE;

    MesonGmacDisableInterrupts(Adapter);
    MesonGmacWrite32(Adapter, MESON_DMA_STATUS, Status & MESON_DMA_STATUS_ALL);
    Adapter->InterruptCount++;
    InterlockedOr(&Adapter->InterruptPending, (LONG)(Status & MESON_DMA_STATUS_ALL));
    KeInsertQueueDpc(&Adapter->InterruptDpc, NULL, NULL);
    return TRUE;
}

static VOID NTAPI
MesonGmacInterruptDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)DeferredContext;
    ULONG Pending;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (!Adapter || !Adapter->DatapathReady)
        return;

    Pending = (ULONG)InterlockedExchange(&Adapter->InterruptPending, 0);
    if (Pending & MESON_DMA_STATUS_RU)
        Adapter->RxNoBuffer++;
    if (Pending & MESON_DMA_STATUS_FBE)
        DPRINT1("MESONG12_DWMAC: fatal bus error, status 0x%08lx\n", Pending);

    MesonGmacPollReceive(Adapter, MESONG12_DWMAC_RX_BUDGET);
    MesonGmacDrainTxCompletions(Adapter);
    MesonGmacEnableInterrupts(Adapter);

    if (MesonGmacReceivePending(Adapter))
        KeInsertQueueDpc(&Adapter->InterruptDpc, NULL, NULL);
}

static VOID NTAPI
MesonGmacLinkTimer(
    _In_ PVOID SystemSpecific1,
    _In_ PVOID FunctionContext,
    _In_ PVOID SystemSpecific2,
    _In_ PVOID SystemSpecific3)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)FunctionContext;

    UNREFERENCED_PARAMETER(SystemSpecific1);
    UNREFERENCED_PARAMETER(SystemSpecific2);
    UNREFERENCED_PARAMETER(SystemSpecific3);

    if (!Adapter || !Adapter->RegisterBase)
        return;

    if (MesonGmacRefreshLink(Adapter))
        MesonGmacIndicateLinkState(Adapter);

    if (Adapter->DatapathReady)
    {
        MesonGmacPollReceive(Adapter, MESONG12_DWMAC_RX_BUDGET);
        MesonGmacDrainTxCompletions(Adapter);
    }
}

static VOID
MesonGmacStopLinkTimer(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    BOOLEAN Cancelled;

    if (Adapter->LinkTimerInitialized)
    {
        NdisMCancelTimer(&Adapter->LinkTimer, &Cancelled);
        Adapter->LinkTimerInitialized = FALSE;
        if (!Cancelled)
            KeFlushQueuedDpcs();
    }
}

static BOOLEAN
MesonGmacMapPhysical(
    _In_ ULONG64 Address,
    _In_ ULONG64 Length,
    _Out_ PUCHAR *Base)
{
    PHYSICAL_ADDRESS Physical;

    *Base = NULL;
    if (!Address || !Length || Length > MAXULONG || Address > MAXULONG64 - (Length - 1))
        return FALSE;

    Physical.QuadPart = Address;
    *Base = MmMapIoSpace(Physical, (ULONG)Length, MmNonCached);
    return *Base != NULL;
}

static ULONGLONG
MesonGmacCallSmc(
    _In_ ULONGLONG FunctionId,
    _In_ ULONGLONG Arg0,
    _In_ ULONGLONG Arg1,
    _In_ ULONGLONG Arg2,
    _In_ ULONGLONG Arg3,
    _In_ ULONGLONG Arg4)
{
    register ULONGLONG x0 __asm__("x0") = FunctionId;
    register ULONGLONG x1 __asm__("x1") = Arg0;
    register ULONGLONG x2 __asm__("x2") = Arg1;
    register ULONGLONG x3 __asm__("x3") = Arg2;
    register ULONGLONG x4 __asm__("x4") = Arg3;
    register ULONGLONG x5 __asm__("x5") = Arg4;

    __asm__ __volatile__(
        "smc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5)
        :
        : "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
          "x14", "x15", "x16", "x17", "memory");

    return x0;
}

static NDIS_STATUS
MesonGmacReadEfuseMac(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    LONG Result;
    ULONGLONG Address;

    Address = MesonGmacCallSmc(MESON_EFUSE_SHMEM_OUT_SMC, 0, 0, 0, 0, 0);
    if ((LONG64)Address <= 0 || Address > MAXULONG64 - (MESON_EFUSE_SHMEM_SIZE - 1))
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Adapter->EfuseOutputPhysical.QuadPart = Address;
    Adapter->EfuseOutputLength = MESON_EFUSE_SHMEM_SIZE;
    Adapter->EfuseOutputBase = MmMapIoSpace(Adapter->EfuseOutputPhysical,
                                            Adapter->EfuseOutputLength,
                                            MmCached);
    if (!Adapter->EfuseOutputBase)
        return NDIS_STATUS_RESOURCES;

    Adapter->EfuseMapped = TRUE;
    KeMemoryBarrier();
    Result = (LONG)MesonGmacCallSmc(MESON_EFUSE_READ_SMC, Offset, Length, 0, 0, 0);
    KeMemoryBarrier();
    if (Result < 0 || (ULONG)Result != Length)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    RtlCopyMemory(Adapter->PermanentMacAddress, Adapter->EfuseOutputBase, Length);
    return NDIS_STATUS_SUCCESS;
}

/* A board without a programmed address gets a stable, locally administered one from the serial number of the SoC */
static BOOLEAN
MesonGmacMakeMacFromChipId(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    const UCHAR *ChipId;
    ULONG64 Hash = 0xCBF29CE484222325ULL;
    ULONG Index;
    UCHAR Used = 0;

    if (!Adapter->EfuseMapped)
        return FALSE;
    RtlZeroMemory(Adapter->EfuseOutputBase, MESON_CHIP_ID_OFFSET + MESON_CHIP_ID_SIZE);
    KeMemoryBarrier();
    if ((LONG)MesonGmacCallSmc(MESON_CHIP_ID_SMC, 2, 0, 0, 0, 0) < 0)
        return FALSE;
    KeMemoryBarrier();
    ChipId = Adapter->EfuseOutputBase + MESON_CHIP_ID_OFFSET;
    for (Index = 0; Index < MESON_CHIP_ID_SIZE; Index++)
    {
        Used |= ChipId[Index];
        Hash = (Hash ^ ChipId[Index]) * 0x100000001B3ULL;
    }
    if (!Used)
        return FALSE;
    Adapter->PermanentMacAddress[0] = 0x02;
    for (Index = 1; Index < ETH_LENGTH_OF_ADDRESS; Index++)
        Adapter->PermanentMacAddress[Index] = (UCHAR)(Hash >> (Index * 8));
    return TRUE;
}

static const MESON_GPIOZ_LAYOUT MesonGpiozLayouts[] =
{
    { "amlogic,meson-g12a-periphs-pinctrl", "pull-enable", "ds", 0, 0x30, 0x34, 0x18, 0x10, 0x14 },
    { "amlogic,meson-sc2-periphs-pinctrl", "gpio", "gpio", 70, 0x08, 0x04, 0x18, 0x0C, 0x1C }
};

static NDIS_STATUS
MesonGmacMapPhyReset(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG PhyNode,
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    const UCHAR *Specifier;
    const UCHAR *Compatible;
    ULONG Length, GpioController, PinctrlNode, Pin, Flags;
    ULONG GpioRegIndex, MuxRegIndex, PullEnableRegIndex, DriveRegIndex;
    ULONG64 GpioAddress, GpioSize, MuxAddress, MuxSize;
    ULONG64 PullEnableAddress, PullEnableSize, DriveAddress, DriveSize;
    ULONG Index;

    Adapter->PhyResetAssertUs = MESON_PHY_RESET_DEFAULT_ASSERT_US;
    Adapter->PhyResetDeassertUs = MESON_PHY_RESET_DEFAULT_DEASSERT_US;
    Specifier = FdtGetProperty(&Tree->Fdt, PhyNode, "reset-gpios", &Length);
    if (!Specifier)
        return NDIS_STATUS_SUCCESS;

    if (Length != 3 * sizeof(ULONG))
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    GpioController = FdtReadBigEndian32(Specifier);
    Pin = FdtReadBigEndian32(Specifier + sizeof(ULONG));
    Flags = FdtReadBigEndian32(Specifier + 2 * sizeof(ULONG));
    GpioController = FdtDriverFindPhandle(Tree, GpioController);
    if (GpioController == FDT_NO_NODE || (Flags & ~7u))
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    if (!FdtReadU32(&Tree->Fdt, GpioController, "#gpio-cells", &Length) || Length != 2)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    PinctrlNode = FdtDriverFindParentNode(Tree, GpioController);
    Compatible = PinctrlNode == FDT_NO_NODE ? NULL :
                 FdtGetProperty(&Tree->Fdt, PinctrlNode, "compatible", &Length);
    if (!Compatible)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    for (Index = 0; Index < RTL_NUMBER_OF(MesonGpiozLayouts); Index++)
    {
        if (FdtStringListContains(Compatible, Length, MesonGpiozLayouts[Index].Compatible))
            Adapter->GpioLayout = &MesonGpiozLayouts[Index];
    }
    if (!Adapter->GpioLayout ||
        Pin < Adapter->GpioLayout->FirstPin || Pin - Adapter->GpioLayout->FirstPin >= MESON_GPIOZ_COUNT)
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Pin -= Adapter->GpioLayout->FirstPin;

    GpioRegIndex = FdtDriverFindRegIndex(Tree, GpioController, "gpio");
    MuxRegIndex = FdtDriverFindRegIndex(Tree, GpioController, "mux");
    if (GpioRegIndex == MAXULONG || MuxRegIndex == MAXULONG ||
        !FdtDriverReadReg(Tree, GpioController, GpioRegIndex, &GpioAddress, &GpioSize) ||
        GpioSize < max(Adapter->GpioLayout->Direction, Adapter->GpioLayout->Output) + sizeof(ULONG) ||
        !FdtDriverReadReg(Tree, GpioController, MuxRegIndex, &MuxAddress, &MuxSize) ||
        MuxSize < Adapter->GpioLayout->Mux + MESON_G12A_GPIOZ_MUX_REGISTER_COUNT * sizeof(ULONG))
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    if (!MesonGmacMapPhysical(GpioAddress, GpioSize, &Adapter->GpioRegisterBase))
        return NDIS_STATUS_RESOURCES;
    Adapter->GpioRegisterPhysical.QuadPart = GpioAddress;
    Adapter->GpioRegisterLength = (ULONG)GpioSize;
    Adapter->GpioMapped = TRUE;

    if (!MesonGmacMapPhysical(MuxAddress, MuxSize, &Adapter->GpioMuxBase))
        return NDIS_STATUS_RESOURCES;
    Adapter->GpioMuxPhysical.QuadPart = MuxAddress;
    Adapter->GpioMuxLength = (ULONG)MuxSize;
    Adapter->GpioMuxMapped = TRUE;

    PullEnableRegIndex = FdtDriverFindRegIndex(Tree, GpioController, Adapter->GpioLayout->PullEnableRegion);
    if (PullEnableRegIndex != MAXULONG &&
        FdtDriverReadReg(Tree, GpioController, PullEnableRegIndex, &PullEnableAddress, &PullEnableSize) &&
        PullEnableSize >= Adapter->GpioLayout->PullEnable + sizeof(ULONG) &&
        MesonGmacMapPhysical(PullEnableAddress, PullEnableSize, &Adapter->GpioPullEnableBase))
    {
        Adapter->GpioPullEnableLength = (ULONG)PullEnableSize;
        Adapter->GpioPullEnableMapped = TRUE;
    }

    DriveRegIndex = FdtDriverFindRegIndex(Tree, GpioController, Adapter->GpioLayout->DriveRegion);
    if (DriveRegIndex != MAXULONG &&
        FdtDriverReadReg(Tree, GpioController, DriveRegIndex, &DriveAddress, &DriveSize) &&
        DriveSize >= Adapter->GpioLayout->Drive + sizeof(ULONG) &&
        MesonGmacMapPhysical(DriveAddress, DriveSize, &Adapter->GpioDriveBase))
    {
        Adapter->GpioDriveLength = (ULONG)DriveSize;
        Adapter->GpioDriveMapped = TRUE;
    }

    Adapter->PhyResetPresent = TRUE;
    Adapter->PhyResetPin = (UCHAR)Pin;
    Adapter->PhyResetActiveLow = (Flags & 1u) != 0;
    Adapter->PhyResetOpenDrain = (Flags & 4u) != 0;
    if (Adapter->PhyResetOpenDrain && !Adapter->PhyResetActiveLow)
        return NDIS_STATUS_NOT_SUPPORTED;

    FdtReadU32(&Tree->Fdt, PhyNode, "reset-assert-us", &Adapter->PhyResetAssertUs);
    FdtReadU32(&Tree->Fdt, PhyNode, "reset-deassert-us", &Adapter->PhyResetDeassertUs);
    if (Adapter->PhyResetAssertUs > MESON_PHY_RESET_MAX_DELAY_US ||
        Adapter->PhyResetDeassertUs > MESON_PHY_RESET_MAX_DELAY_US)
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    return NDIS_STATUS_SUCCESS;
}

static VOID
MesonGmacRkWriteMasked(
    _In_ PUCHAR Registers,
    _In_ ULONG Offset,
    _In_ USHORT Mask,
    _In_ USHORT Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Registers + Offset),
                          ((ULONG)Mask << 16) | (Value & Mask));
}

static BOOLEAN
MesonGmacRkEnableClock(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG ClockId)
{
    ULONG RegisterOffset, Bit;

    switch (ClockId)
    {
        case RK3328_SCLK_MAC2PHY_SRC:
            RegisterOffset = RK3328_CRU_CLKGATE_BASE + 3 * sizeof(ULONG);
            Bit = 0;
            break;
        case RK3328_SCLK_MAC2PHY_RXTX:
            RegisterOffset = RK3328_CRU_CLKGATE_BASE + 9 * sizeof(ULONG);
            Bit = 1;
            break;
        case RK3328_SCLK_MAC2PHY_REF:
            RegisterOffset = RK3328_CRU_CLKGATE_BASE + 9 * sizeof(ULONG);
            Bit = 3;
            break;
        case RK3328_SCLK_MAC2PHY_OUT:
            RegisterOffset = RK3328_CRU_CLKGATE_BASE + 9 * sizeof(ULONG);
            Bit = 2;
            break;
        case RK3328_ACLK_MAC2PHY:
            RegisterOffset = RK3328_CRU_CLKGATE_BASE + 26 * sizeof(ULONG);
            Bit = 0;
            break;
        case RK3328_PCLK_MAC2PHY:
            RegisterOffset = RK3328_CRU_CLKGATE_BASE + 26 * sizeof(ULONG);
            Bit = 1;
            break;
        default:
            return FALSE;
    }

    MesonGmacRkWriteMasked(Adapter->RkCruBase,
                           RegisterOffset,
                           (USHORT)(1u << Bit),
                           0);
    return TRUE;
}

static VOID
MesonGmacRkPulseReset(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ ULONG ResetId)
{
    ULONG Offset;
    USHORT Mask;

    Offset = RK3328_CRU_SOFTRST_BASE + (ResetId / 16) * sizeof(ULONG);
    Mask = (USHORT)(1u << (ResetId % 16));
    MesonGmacRkWriteMasked(Adapter->RkCruBase, Offset, Mask, Mask);
    KeStallExecutionProcessor(10);
    MesonGmacRkWriteMasked(Adapter->RkCruBase, Offset, Mask, 0);
}

static BOOLEAN
MesonGmacRkValidateReset(
    _In_ PFDT_DRIVER_TREE Tree,
    _In_ ULONG Node,
    _In_ ULONG CruNode,
    _In_ ULONG ExpectedReset)
{
    const UCHAR *Resets;
    ULONG Length, Provider;

    Resets = FdtGetProperty(&Tree->Fdt, Node, "resets", &Length);
    if (Resets == NULL || Length != 2 * sizeof(ULONG))
        return FALSE;

    Provider = FdtDriverFindPhandle(Tree, FdtReadBigEndian32(Resets));
    return Provider == CruNode &&
           FdtReadBigEndian32(Resets + sizeof(ULONG)) == ExpectedReset;
}

static BOOLEAN
MesonGmacReadFdtMac(
    _In_ PFDT_DRIVER_TREE Tree,
    _Out_writes_(ETH_LENGTH_OF_ADDRESS) PUCHAR MacAddress)
{
    static const CHAR *const Names[] = { "local-mac-address", "mac-address" };
    const VOID *Property;
    ULONG Length, i;

    for (i = 0; i < RTL_NUMBER_OF(Names); i++)
    {
        Property = FdtGetProperty(&Tree->Fdt, Tree->Node, Names[i], &Length);
        if (Property != NULL && Length == ETH_LENGTH_OF_ADDRESS &&
            MesonGmacIsValidMacAddress(Property))
        {
            RtlCopyMemory(MacAddress, Property, ETH_LENGTH_OF_ADDRESS);
            return TRUE;
        }
    }
    return FALSE;
}

static NDIS_STATUS
MesonGmacReadRockchipConfiguration(
    _Inout_ PFDT_DRIVER_TREE Tree,
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    const UCHAR *Cells;
    const VOID *Property, *Compatible;
    ULONG Length, Index, ClockId, Provider, CruNode, GrfNode, PhyNode;
    ULONG SeenClocks = 0, RxTxCount = 0;
    ULONG64 Address, Size;
    NDIS_STATUS NdisStatus;
    NDIS_HANDLE ConfigurationHandle = NULL;
    PVOID NetworkAddress = NULL;
    UINT NetworkAddressLength = 0;

    Compatible = FdtGetProperty(&Tree->Fdt, Tree->Node, "compatible", &Length);
    if (Adapter->RegisterLength < MESON_DMA_INTERRUPT_ENABLE + sizeof(ULONG) ||
        Compatible == NULL ||
        !FdtStringListContains(Compatible, Length, "rockchip,rk3328-gmac") ||
        !FdtDriverReadReg(Tree, Tree->Node, 0, &Address, &Size) ||
        Address != 0xff550000ULL ||
        Address != (ULONG64)Adapter->RegisterPhysical.QuadPart ||
        Size < MESON_DMA_INTERRUPT_ENABLE + sizeof(ULONG) ||
        Size > Adapter->RegisterLength)
    {
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    Cells = FdtGetProperty(&Tree->Fdt, Tree->Node, "clocks", &Length);
    if (Cells == NULL || Length != 7 * 2 * sizeof(ULONG))
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    CruNode = FDT_NO_NODE;
    for (Index = 0; Index < 7; ++Index)
    {
        Provider = FdtDriverFindPhandle(Tree,
                                        FdtReadBigEndian32(Cells + Index * 2 * sizeof(ULONG)));
        if (Provider == FDT_NO_NODE || (CruNode != FDT_NO_NODE && Provider != CruNode))
            return NDIS_STATUS_ADAPTER_NOT_FOUND;
        CruNode = Provider;

        ClockId = FdtReadBigEndian32(Cells + (Index * 2 + 1) * sizeof(ULONG));
        switch (ClockId)
        {
            case RK3328_SCLK_MAC2PHY_SRC:
                SeenClocks |= 1u << 0;
                break;
            case RK3328_SCLK_MAC2PHY_RXTX:
                ++RxTxCount;
                SeenClocks |= 1u << 1;
                break;
            case RK3328_SCLK_MAC2PHY_REF:
                SeenClocks |= 1u << 2;
                break;
            case RK3328_ACLK_MAC2PHY:
                SeenClocks |= 1u << 3;
                break;
            case RK3328_PCLK_MAC2PHY:
                SeenClocks |= 1u << 4;
                break;
            case RK3328_SCLK_MAC2PHY_OUT:
                SeenClocks |= 1u << 5;
                break;
            default:
                return NDIS_STATUS_NOT_SUPPORTED;
        }
    }

    if (SeenClocks != 0x3fu || RxTxCount != 2)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    Compatible = FdtGetProperty(&Tree->Fdt, CruNode, "compatible", &Length);
    if (Compatible == NULL || !FdtStringListContains(Compatible, Length, "rockchip,rk3328-cru") ||
        !FdtDriverReadReg(Tree, CruNode, 0, &Address, &Size) ||
        Size < RK3328_CRU_MIN_SIZE || Size > MAXULONG ||
        !MesonGmacMapPhysical(Address, Size, &Adapter->RkCruBase))
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Adapter->RkCruPhysical.QuadPart = Address;
    Adapter->RkCruLength = (ULONG)Size;
    Adapter->RkCruMapped = TRUE;

    if (!FdtReadU32(&Tree->Fdt, Tree->Node, "rockchip,grf", &Provider) ||
        (GrfNode = FdtDriverFindPhandle(Tree, Provider)) == FDT_NO_NODE)
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Compatible = FdtGetProperty(&Tree->Fdt, GrfNode, "compatible", &Length);
    if (Compatible == NULL || !FdtStringListContains(Compatible, Length, "rockchip,rk3328-grf") ||
        !FdtDriverReadReg(Tree, GrfNode, 0, &Address, &Size) ||
        Size < RK3328_GRF_MIN_SIZE || Size > MAXULONG ||
        !MesonGmacMapPhysical(Address, Size, &Adapter->RkGrfBase))
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Adapter->RkGrfPhysical.QuadPart = Address;
    Adapter->RkGrfLength = (ULONG)Size;
    Adapter->RkGrfMapped = TRUE;

    if (!FdtReadU32(&Tree->Fdt, Tree->Node, "phy-handle", &Provider) ||
        (PhyNode = FdtDriverFindPhandle(Tree, Provider)) == FDT_NO_NODE ||
        !FdtReadU32(&Tree->Fdt, PhyNode, "reg", &ClockId) || ClockId != 0 ||
        FdtGetProperty(&Tree->Fdt, PhyNode, "phy-is-integrated", &Length) == NULL ||
        !MesonGmacRkValidateReset(Tree, Tree->Node, CruNode, RK3328_SRST_GMAC2PHY_A) ||
        !MesonGmacRkValidateReset(Tree, PhyNode, CruNode, RK3328_SRST_MACPHY))
    {
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Compatible = FdtGetProperty(&Tree->Fdt, PhyNode, "compatible", &Length);
    if (Compatible == NULL ||
        !FdtStringListContains(Compatible, Length, "ethernet-phy-id1234.d400"))
    {
        return NDIS_STATUS_NOT_SUPPORTED;
    }
    Property = FdtGetProperty(&Tree->Fdt, Tree->Node, "phy-mode", &Length);
    if (Property == NULL || !FdtStringListContains(Property, Length, "rmii"))
        return NDIS_STATUS_NOT_SUPPORTED;

    Adapter->PhyAddress = 0;
    Adapter->Rockchip = TRUE;
    Adapter->MaximumLinkSpeed = MESONG12_DWMAC_LINK_SPEED_100M;

    Property = FdtGetProperty(&Tree->Fdt, Tree->Node, "local-mac-address", &Length);
    if (Property == NULL || Length != ETH_LENGTH_OF_ADDRESS ||
        !MesonGmacIsValidMacAddress(Property))
    {
        Property = FdtGetProperty(&Tree->Fdt, Tree->Node, "mac-address", &Length);
    }
    if (Property == NULL || Length != ETH_LENGTH_OF_ADDRESS ||
        !MesonGmacIsValidMacAddress(Property))
    {
        DPRINT1("MESONG12_DWMAC: RK3328 GMAC2PHY DT has no valid MAC address\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    RtlCopyMemory(Adapter->PermanentMacAddress, Property, ETH_LENGTH_OF_ADDRESS);
    RtlCopyMemory(Adapter->CurrentMacAddress, Adapter->PermanentMacAddress, ETH_LENGTH_OF_ADDRESS);

    NdisOpenConfiguration(&NdisStatus, &ConfigurationHandle, Adapter->MiniportHandle);
    if (NdisStatus == NDIS_STATUS_SUCCESS)
    {
        NdisReadNetworkAddress(&NdisStatus, &NetworkAddress, &NetworkAddressLength, ConfigurationHandle);
        if (NdisStatus == NDIS_STATUS_SUCCESS && NetworkAddressLength == ETH_LENGTH_OF_ADDRESS &&
            MesonGmacIsValidMacAddress(NetworkAddress))
        {
            RtlCopyMemory(Adapter->CurrentMacAddress, NetworkAddress, ETH_LENGTH_OF_ADDRESS);
        }
        NdisCloseConfiguration(ConfigurationHandle);
    }

    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
MesonGmacReadConfiguration(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    FDT_DRIVER_TREE Tree;
    NDIS_HANDLE ConfigurationHandle = NULL;
    NDIS_STATUS NdisStatus;
    NTSTATUS Status;
    const VOID *Property;
    const UCHAR *Cells;
    ULONG Length, CellsLength, Phandle, Node, Parent, RxDelayPs = 0, RxDelayNs, TxDelayNs = 2;
    ULONG64 Address, Size;
    const UCHAR *Compatible;
    PVOID NetworkAddress = NULL;
    UINT NetworkAddressLength = 0;
    RtlZeroMemory(&Tree, sizeof(Tree));
    Tree.Node = FDT_NO_NODE;
    Status = FdtDriverOpen(Adapter->PhysicalDeviceObject, &Tree);
    if (!NT_SUCCESS(Status))
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    if (Tree.Node == FDT_NO_NODE)
    {
        FdtDriverClose(&Tree);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Compatible = FdtGetProperty(&Tree.Fdt, Tree.Node, "compatible", &Length);
    if (Adapter->RegisterLength < MESON_DMA_INTERRUPT_ENABLE + sizeof(ULONG) || !Compatible)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    if (FdtStringListContains(Compatible, Length, "rockchip,rk3328-gmac"))
    {
        NdisStatus = MesonGmacReadRockchipConfiguration(&Tree, Adapter);
        FdtDriverClose(&Tree);
        return NdisStatus;
    }
    if ((!FdtStringListContains(Compatible, Length, "amlogic,meson-g12a-dwmac") &&
         !FdtStringListContains(Compatible, Length, "amlogic,meson-axg-dwmac")) ||
        !FdtDriverReadReg(&Tree, Tree.Node, 0, &Address, &Size) ||
        Address != (ULONG64)Adapter->RegisterPhysical.QuadPart ||
        Size < MESON_DMA_INTERRUPT_ENABLE + sizeof(ULONG) || Size > Adapter->RegisterLength ||
        !FdtDriverReadReg(&Tree, Tree.Node, 1, &Address, &Size) ||
        Size < 8 || !MesonGmacMapPhysical(Address, Size, &Adapter->PrgRegisterBase))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Adapter->PrgRegisterPhysical.QuadPart = Address;
    Adapter->PrgRegisterLength = (ULONG)Size;
    Adapter->PrgMapped = TRUE;

    Status = MesonSc2PowerOn(&Tree, Tree.Node, 0);
    if (NT_SUCCESS(Status))
        Status = MesonSc2EnableClock(&Tree, Tree.Node, 0);
    if (NT_SUCCESS(Status))
    {
        Adapter->Sc2 = TRUE;
        goto PowerReady;
    }
    if (Status != STATUS_NOT_SUPPORTED)
        goto Done;

    Property = FdtGetProperty(&Tree.Fdt, Tree.Node, "clocks", &Length);
    if (!Property || Length < 2 * sizeof(ULONG) ||
        FdtReadBigEndian32((const UCHAR *)Property + sizeof(ULONG)) != 0x26)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Phandle = FdtReadBigEndian32(Property);
    Node = FdtDriverFindPhandle(&Tree, Phandle);
    if (Node == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Compatible = FdtGetProperty(&Tree.Fdt, Node, "compatible", &Length);
    if (!Compatible || (!FdtStringListContains(Compatible, Length, "amlogic,sm1-clkc") &&
                        !FdtStringListContains(Compatible, Length, "amlogic,g12a-clkc")))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Parent = FdtDriverFindParentNode(&Tree, Node);
    if (Parent == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Compatible = FdtGetProperty(&Tree.Fdt, Parent, "compatible", &Length);
    if (!Compatible ||
        !FdtStringListContains(Compatible, Length, "amlogic,meson-gx-hhi-sysctrl") ||
        !FdtDriverReadReg(&Tree, Parent, 0, &Address, &Size) ||
        Size < MESON_HHI_GCLK_MPEG1 + sizeof(ULONG) ||
        !MesonGmacMapPhysical(Address, Size, &Adapter->HhiRegisterBase))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Adapter->HhiRegisterPhysical.QuadPart = Address;
    Adapter->HhiRegisterLength = (ULONG)Size;
    Adapter->HhiMapped = TRUE;

    Property = FdtGetProperty(&Tree.Fdt, Tree.Node, "power-domains", &Length);
    if (!Property || Length < 2 * sizeof(ULONG) ||
        FdtReadBigEndian32((const UCHAR *)Property + sizeof(ULONG)) != 6)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Node = FdtDriverFindPhandle(&Tree, FdtReadBigEndian32(Property));
    if (Node == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Compatible = FdtGetProperty(&Tree.Fdt, Node, "compatible", &Length);
    if (!Compatible ||
        !FdtStringListContains(Compatible, Length, "amlogic,meson-sm1-pwrc"))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

PowerReady:
    if (!FdtReadU32(&Tree.Fdt, Tree.Node, "phy-handle", &Phandle))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Node = FdtDriverFindPhandle(&Tree, Phandle);
    if (Node == FDT_NO_NODE || !FdtReadU32(&Tree.Fdt, Node, "reg", &Phandle) || Phandle >= 32)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Adapter->PhyAddress = (UCHAR)Phandle;
    if (MesonGmacMapPhyReset(&Tree, Node, Adapter) != NDIS_STATUS_SUCCESS)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Parent = FdtDriverFindParentNode(&Tree, Node);
    if (Parent == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Node = FdtDriverFindParentNode(&Tree, Parent);
    if (Node == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Compatible = FdtGetProperty(&Tree.Fdt, Node, "compatible", &Length);
    if (!Compatible ||
        !FdtStringListContains(Compatible, Length, "amlogic,g12a-mdio-mux") ||
        !FdtDriverReadReg(&Tree, Node, 0, &Address, &Size) ||
        Size < MESON_MDIO_MUX_PHY_CNTL2 + sizeof(ULONG) ||
        !MesonGmacMapPhysical(Address, Size, &Adapter->MdioMuxBase))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    if (Adapter->Sc2 && !NT_SUCCESS(Status = MesonSc2EnableClock(&Tree, Node, 0)))
    {
        MmUnmapIoSpace(Adapter->MdioMuxBase, (SIZE_T)Size);
        Adapter->MdioMuxBase = NULL;
        goto Done;
    }
    Adapter->MdioMuxPhysical.QuadPart = Address;
    Adapter->MdioMuxLength = (ULONG)Size;
    Adapter->MdioMuxMapped = TRUE;

    Property = FdtGetProperty(&Tree.Fdt, Tree.Node, "phy-mode", &Length);
    if (!Property || !FdtStringListContains(Property, Length, "rgmii"))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }
    if (FdtReadU32(&Tree.Fdt, Tree.Node, "amlogic,tx-delay-ns", &TxDelayNs) &&
        (TxDelayNs > 6 || (TxDelayNs & 1)))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    if (!FdtReadU32(&Tree.Fdt, Tree.Node, "rx-internal-delay-ps", &RxDelayPs) &&
        FdtReadU32(&Tree.Fdt, Tree.Node, "amlogic,rx-delay-ns", &RxDelayNs))
    {
        if (RxDelayNs > 3)
        {
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }
        RxDelayPs = RxDelayNs * 1000;
    }
    if (RxDelayPs > 3000 || (RxDelayPs % 200))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Adapter->TxDelayNs = TxDelayNs;
    Adapter->RxDelayPs = RxDelayPs;

    if (MesonGmacReadFdtMac(&Tree, Adapter->PermanentMacAddress))
        goto MacReady;

    Property = FdtGetProperty(&Tree.Fdt, Tree.Node, "nvmem-cells", &Length);
    if (!Property || Length < sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Node = FdtDriverFindPhandle(&Tree, FdtReadBigEndian32(Property));
    if (Node == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Parent = FdtDriverFindParentNode(&Tree, Node);
    if (Parent == FDT_NO_NODE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Compatible = FdtGetProperty(&Tree.Fdt, Parent, "compatible", &Length);
    Cells = FdtGetProperty(&Tree.Fdt, Node, "reg", &CellsLength);
    if (!Compatible ||
        !FdtStringListContains(Compatible, Length, "amlogic,meson-gxbb-efuse") ||
        !Cells || CellsLength != 2 * sizeof(ULONG))
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    Address = FdtReadBigEndian32(Cells);
    Size = FdtReadBigEndian32(Cells + sizeof(ULONG));
    if (Size != ETH_LENGTH_OF_ADDRESS)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }
    if ((MesonGmacReadEfuseMac(Adapter, (ULONG)Address, (ULONG)Size) != NDIS_STATUS_SUCCESS ||
         !MesonGmacIsValidMacAddress(Adapter->PermanentMacAddress)) &&
        !MesonGmacMakeMacFromChipId(Adapter))
    {
        DPRINT1("MESONG12_DWMAC: no MAC address and no chip number\n");
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

MacReady:
    RtlCopyMemory(Adapter->CurrentMacAddress, Adapter->PermanentMacAddress, ETH_LENGTH_OF_ADDRESS);
    NdisOpenConfiguration(&NdisStatus, &ConfigurationHandle, Adapter->MiniportHandle);
    if (NdisStatus == NDIS_STATUS_SUCCESS)
    {
        NdisReadNetworkAddress(&NdisStatus, &NetworkAddress, &NetworkAddressLength, ConfigurationHandle);
        if (NdisStatus == NDIS_STATUS_SUCCESS && NetworkAddressLength == ETH_LENGTH_OF_ADDRESS &&
            MesonGmacIsValidMacAddress(NetworkAddress))
        {
            RtlCopyMemory(Adapter->CurrentMacAddress, NetworkAddress, ETH_LENGTH_OF_ADDRESS);
        }
        NdisCloseConfiguration(ConfigurationHandle);
    }
    Status = STATUS_SUCCESS;

Done:
    FdtDriverClose(&Tree);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MESONG12_DWMAC: cannot use the device tree node, 0x%08lx\n", Status);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    return NDIS_STATUS_SUCCESS;
}

static VOID
MesonGmacDelayMicroseconds(
    _In_ ULONG Microseconds)
{
    LARGE_INTEGER Interval;

    if (!Microseconds)
        return;

    Interval.QuadPart = -((LONGLONG)Microseconds * 10);
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static VOID
MesonGmacResetPhy(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG PinMask, Direction, Output, MuxOffset, MuxShift, MuxMask, Mux;
    BOOLEAN AssertHigh;
    volatile ULONG *DirectionRegister, *OutputRegister, *MuxRegister;

    if (!Adapter->PhyResetPresent)
        return;

    PinMask = 1u << Adapter->PhyResetPin;
    DirectionRegister = (volatile ULONG *)(Adapter->GpioRegisterBase + Adapter->GpioLayout->Direction);
    OutputRegister = (volatile ULONG *)(Adapter->GpioRegisterBase + Adapter->GpioLayout->Output);
    MuxOffset = Adapter->GpioLayout->Mux +
                ((Adapter->PhyResetPin * MESON_GPIOZ_MUX_FUNCTION_WIDTH) / 32) * sizeof(ULONG);
    MuxShift = (Adapter->PhyResetPin * MESON_GPIOZ_MUX_FUNCTION_WIDTH) % 32;
    MuxMask = MESON_GPIOZ_MUX_FUNCTION_MASK << MuxShift;
    MuxRegister = (volatile ULONG *)(Adapter->GpioMuxBase + MuxOffset);
    AssertHigh = !Adapter->PhyResetActiveLow;

    Direction = READ_REGISTER_ULONG((PULONG)DirectionRegister) | PinMask;
    WRITE_REGISTER_ULONG((PULONG)DirectionRegister, Direction);

    Output = READ_REGISTER_ULONG((PULONG)OutputRegister);
    if (AssertHigh)
        Output |= PinMask;
    else
        Output &= ~PinMask;
    WRITE_REGISTER_ULONG((PULONG)OutputRegister, Output);

    Mux = READ_REGISTER_ULONG((PULONG)MuxRegister) & ~MuxMask;
    WRITE_REGISTER_ULONG((PULONG)MuxRegister, Mux);
    KeMemoryBarrier();

    Direction = READ_REGISTER_ULONG((PULONG)DirectionRegister) & ~PinMask;
    WRITE_REGISTER_ULONG((PULONG)DirectionRegister, Direction);
    KeMemoryBarrier();
    MesonGmacDelayMicroseconds(Adapter->PhyResetAssertUs);

    if (Adapter->PhyResetOpenDrain)
    {
        Direction = READ_REGISTER_ULONG((PULONG)DirectionRegister) | PinMask;
        WRITE_REGISTER_ULONG((PULONG)DirectionRegister, Direction);
    }
    else
    {
        Output = READ_REGISTER_ULONG((PULONG)OutputRegister);
        if (AssertHigh)
            Output &= ~PinMask;
        else
            Output |= PinMask;
        WRITE_REGISTER_ULONG((PULONG)OutputRegister, Output);
    }
    KeMemoryBarrier();
    MesonGmacDelayMicroseconds(Adapter->PhyResetDeassertUs);
}

static NDIS_STATUS
MesonGmacRkPowerOn(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    static const ULONG ClockIds[] =
    {
        RK3328_SCLK_MAC2PHY_SRC,
        RK3328_SCLK_MAC2PHY_RXTX,
        RK3328_SCLK_MAC2PHY_REF,
        RK3328_ACLK_MAC2PHY,
        RK3328_PCLK_MAC2PHY,
        RK3328_SCLK_MAC2PHY_OUT
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(ClockIds); ++Index)
    {
        if (!MesonGmacRkEnableClock(Adapter, ClockIds[Index]))
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    MesonGmacRkPulseReset(Adapter, RK3328_SRST_GMAC2PHY_A);

    /* Select RMII for gmac2phy and the integrated Ethernet PHY. */
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MAC_CON2,
                           0x0270u,
                           0x0210u);
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON1,
                           (USHORT)(1u << 9),
                           (USHORT)(1u << 9));

    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON0,
                           (USHORT)(1u << 14),
                           (USHORT)(1u << 14));
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON0,
                           (USHORT)(3u << 6),
                           (USHORT)(1u << 6));
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON2,
                           0xffffu,
                           0x1234u);
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON3,
                           0x003fu,
                           0x0035u);

    /* Disable the PHY while asserting its CRU reset, then bring it up. */
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON0,
                           1u,
                           0);
    MesonGmacRkPulseReset(Adapter, RK3328_SRST_MACPHY);
    KeStallExecutionProcessor(10);
    MesonGmacRkWriteMasked(Adapter->RkGrfBase,
                           RK3328_GRF_MACPHY_CON0,
                           1u,
                           1u);
    KeStallExecutionProcessor(30000);

    Adapter->MaximumLinkSpeed = MESONG12_DWMAC_LINK_SPEED_100M;
    return NDIS_STATUS_SUCCESS;
}

static VOID
MesonGmacMuxEthernetPins(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG Index;
    volatile ULONG *Register;

    if (Adapter->GpioMuxMapped)
    {
        for (Index = 0; Index < MESON_G12A_GPIOZ_MUX_REGISTER_COUNT; Index++)
        {
            Register = (volatile ULONG *)(Adapter->GpioMuxBase + Adapter->GpioLayout->Mux +
                                          Index * sizeof(ULONG));
            WRITE_REGISTER_ULONG((PULONG)Register,
                                 MesonG12aEthernetMuxValue(Index, READ_REGISTER_ULONG((PULONG)Register)));
        }
    }

    if (Adapter->GpioPullEnableMapped)
    {
        Register = (volatile ULONG *)(Adapter->GpioPullEnableBase + Adapter->GpioLayout->PullEnable);
        WRITE_REGISTER_ULONG((PULONG)Register,
                             MesonG12aEthernetPullEnableValue(READ_REGISTER_ULONG((PULONG)Register)));
    }

    if (Adapter->GpioDriveMapped)
    {
        Register = (volatile ULONG *)(Adapter->GpioDriveBase + Adapter->GpioLayout->Drive);
        WRITE_REGISTER_ULONG((PULONG)Register,
                             MesonG12aEthernetDriveValue(READ_REGISTER_ULONG((PULONG)Register)));
    }
    KeMemoryBarrier();
}

static NDIS_STATUS
MesonGmacPowerOn(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG Value;

    if (Adapter->Rockchip)
        return MesonGmacRkPowerOn(Adapter);

    if (!Adapter->Sc2)
    {
        Value = READ_REGISTER_ULONG((PULONG)(Adapter->HhiRegisterBase + MESON_HHI_MEM_PD_REG0));
        WRITE_REGISTER_ULONG((PULONG)(Adapter->HhiRegisterBase + MESON_HHI_MEM_PD_REG0),
                             Value & ~MESON_HHI_ETH_POWER_DOWN_MASK);
        KeStallExecutionProcessor(20);

        Value = READ_REGISTER_ULONG((PULONG)(Adapter->HhiRegisterBase + MESON_HHI_GCLK_MPEG1));
        WRITE_REGISTER_ULONG((PULONG)(Adapter->HhiRegisterBase + MESON_HHI_GCLK_MPEG1),
                             Value | MESON_HHI_ETH_CLK_ENABLE);
        Value = READ_REGISTER_ULONG((PULONG)(Adapter->HhiRegisterBase + MESON_HHI_GCLK_MPEG0));
        WRITE_REGISTER_ULONG((PULONG)(Adapter->HhiRegisterBase + MESON_HHI_GCLK_MPEG0),
                             Value | MESON_HHI_ETH_PHY_CLK_ENABLE);
    }

    MesonGmacMuxEthernetPins(Adapter);
    WRITE_REGISTER_ULONG((PULONG)(Adapter->MdioMuxBase + MESON_MDIO_MUX_PHY_CNTL2), 0);

    Value = READ_REGISTER_ULONG((PULONG)(Adapter->PrgRegisterBase + MESON_PRG_ETH0));
    Value &= ~(MESON_PRG_ETH0_PHY_MODE_MASK | MESON_PRG_ETH0_TX_DELAY_MASK |
               MESON_PRG_ETH0_CLK_DIV_MASK | MESON_PRG_ETH0_CLK_PARENT_MPLL2);
    Value |= MESON_PRG_ETH0_PHY_MODE_RGMII |
             ((Adapter->TxDelayNs >> 1) << MESON_PRG_ETH0_TX_DELAY_SHIFT) |
             MESON_PRG_ETH0_CLK_DIV_4 | MESON_PRG_ETH0_RGMII_TX_CLK_ENABLE |
             MESON_PRG_ETH0_TX_AND_PHY_REF_CLK;
    WRITE_REGISTER_ULONG((PULONG)(Adapter->PrgRegisterBase + MESON_PRG_ETH0), Value);

    Value = READ_REGISTER_ULONG((PULONG)(Adapter->PrgRegisterBase + MESON_PRG_ETH1));
    Value &= ~MESON_PRG_ETH1_RX_CLK_DELAY_MASK;
    Value |= (Adapter->RxDelayPs / 200) << 16;
    WRITE_REGISTER_ULONG((PULONG)(Adapter->PrgRegisterBase + MESON_PRG_ETH1), Value);
    KeStallExecutionProcessor(10);
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
MesonGmacInitializeHardware(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    ULONG i, Value;

    /* The reset ends only when the PHY sends its clock, up to 120 ms after its own reset on the Vontar X4 */
    MesonGmacWrite32(Adapter, MESON_DMA_BUS_MODE, MESON_DMA_BUS_MODE_SWR);
    for (i = 0; i < 1000; i++)
    {
        if (!(MesonGmacRead32(Adapter, MESON_DMA_BUS_MODE) & MESON_DMA_BUS_MODE_SWR))
            break;
        MesonGmacDelayMicroseconds(1000);
    }
    if (i == 1000)
    {
        DPRINT1("MESONG12_DWMAC: DMA software reset did not complete\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Value = (8u << MESON_DMA_BUS_MODE_PBL_SHIFT) |
            (8u << MESON_DMA_BUS_MODE_RPBL_SHIFT) |
            MESON_DMA_BUS_MODE_USP | MESON_DMA_BUS_MODE_AAL;
    MesonGmacWrite32(Adapter, MESON_DMA_BUS_MODE, Value);
    MesonGmacWrite32(Adapter, MESON_DMA_OPERATION_MODE, 0);
    MesonGmacWrite32(Adapter, MESON_DMA_INTERRUPT_ENABLE, 0);
    MesonGmacWrite32(Adapter, MESON_MAC_CONFIG, MESON_MAC_CONFIG_PS | MESON_MAC_CONFIG_DM);
    MesonGmacWriteMacAddress(Adapter);
    MesonGmacApplyPacketFilter(Adapter);
    MesonGmacWrite32(Adapter, MESON_DMA_STATUS, MESON_DMA_STATUS_ALL);
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
MesonGmacSetRegistrationAttributes(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES RegAttrs;

    RtlZeroMemory(&RegAttrs, sizeof(RegAttrs));
    RegAttrs.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    RegAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    RegAttrs.Header.Size = sizeof(RegAttrs);
    RegAttrs.MiniportAdapterContext = Adapter;
    RegAttrs.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                              NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER;
    RegAttrs.CheckForHangTimeInSeconds = 4;
    RegAttrs.InterfaceType = NdisInterfaceInternal;

    return NdisMSetMiniportAttributes(Adapter->MiniportHandle,
                                      (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&RegAttrs);
}

static NDIS_STATUS
MesonGmacSetGeneralAttributes(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES GenAttrs;

    RtlZeroMemory(&GenAttrs, sizeof(GenAttrs));
    GenAttrs.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    GenAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_1;
    GenAttrs.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_1;
    GenAttrs.MediaType = NdisMedium802_3;
    GenAttrs.PhysicalMediumType = NdisPhysicalMedium802_3;
    GenAttrs.MtuSize = MESONG12_DWMAC_MTU;
    GenAttrs.MaxXmitLinkSpeed = Adapter->MaximumLinkSpeed;
    GenAttrs.MaxRcvLinkSpeed = Adapter->MaximumLinkSpeed;
    GenAttrs.XmitLinkSpeed = Adapter->LinkSpeed;
    GenAttrs.RcvLinkSpeed = Adapter->LinkSpeed;
    GenAttrs.MediaConnectState = Adapter->MediaConnectState;
    GenAttrs.MediaDuplexState = Adapter->MediaDuplexState;
    GenAttrs.LookaheadSize = Adapter->Lookahead;
    GenAttrs.MacOptions = MESONG12_DWMAC_MAC_OPTIONS;
    GenAttrs.SupportedPacketFilters = MESONG12_DWMAC_SUPPORTED_FILTERS;
    GenAttrs.MaxMulticastListSize = MESONG12_DWMAC_MAX_MULTICAST;
    GenAttrs.MacAddressLength = ETH_LENGTH_OF_ADDRESS;
    RtlCopyMemory(GenAttrs.PermanentMacAddress, Adapter->PermanentMacAddress, ETH_LENGTH_OF_ADDRESS);
    RtlCopyMemory(GenAttrs.CurrentMacAddress, Adapter->CurrentMacAddress, ETH_LENGTH_OF_ADDRESS);
    GenAttrs.AccessType = NET_IF_ACCESS_BROADCAST;
    GenAttrs.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    GenAttrs.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    GenAttrs.IfType = IF_TYPE_ETHERNET_CSMACD;
    GenAttrs.IfConnectorPresent = TRUE;
    GenAttrs.SupportedPauseFunctions = NdisPauseFunctionsUnsupported;
    GenAttrs.SupportedOidList = (PNDIS_OID)MesonGmacSupportedOids;
    GenAttrs.SupportedOidListLength = sizeof(MesonGmacSupportedOids);
    GenAttrs.SupportedStatistics =
        NDIS_STATISTICS_XMIT_OK_SUPPORTED |
        NDIS_STATISTICS_RCV_OK_SUPPORTED |
        NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
        NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
        NDIS_STATISTICS_RCV_NO_BUFFER_SUPPORTED;

    return NdisMSetMiniportAttributes(Adapter->MiniportHandle,
                                      (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&GenAttrs);
}

static NDIS_STATUS
MesonGmacMapResources(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _In_ PNDIS_RESOURCE_LIST ResourceList)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    ULONG i;
    NDIS_STATUS Status;

    if (!ResourceList || !ResourceList->Count)
        return NDIS_STATUS_RESOURCES;

    Descriptor = &ResourceList->PartialDescriptors[0];
    for (i = 0; i < ResourceList->Count; i++, Descriptor++)
    {
        if (Descriptor->Type == CmResourceTypeMemory && !Adapter->RegisterBase)
        {
            Adapter->RegisterPhysical = Descriptor->u.Memory.Start;
            Adapter->RegisterLength = Descriptor->u.Memory.Length;
            Status = NdisMMapIoSpace((PVOID *)&Adapter->RegisterBase,
                                     Adapter->MiniportHandle,
                                     Adapter->RegisterPhysical,
                                     Adapter->RegisterLength);
            if (Status != NDIS_STATUS_SUCCESS)
            {
                Adapter->RegisterBase = NULL;
                return Status;
            }
        }
        else if (Descriptor->Type == CmResourceTypeInterrupt && !Adapter->InterruptAssigned)
        {
            Adapter->InterruptSource = Descriptor->u.Interrupt.Vector;
            Adapter->InterruptAssigned = TRUE;
        }
    }

    return (Adapter->RegisterBase && Adapter->InterruptAssigned) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_RESOURCES;
}

static NDIS_STATUS
MesonGmacConnectInterrupt(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    KAFFINITY Affinity = 0;
    KIRQL Irql = 0;
    ULONG Vector;
    NTSTATUS Status;

    KeInitializeDpc(&Adapter->InterruptDpc, MesonGmacInterruptDpc, Adapter);
    Vector = HalGetInterruptVector(Internal,
                                   0,
                                   Adapter->InterruptSource,
                                   Adapter->InterruptSource,
                                   &Irql,
                                   &Affinity);
    if (!Vector)
        return NDIS_STATUS_RESOURCES;

    Status = IoConnectInterrupt(&Adapter->InterruptObject,
                                MesonGmacInterrupt,
                                Adapter,
                                NULL,
                                Vector,
                                Irql,
                                Irql,
                                LevelSensitive,
                                FALSE,
                                Affinity,
                                FALSE);
    if (!NT_SUCCESS(Status))
    {
        Adapter->InterruptObject = NULL;
        return NDIS_STATUS_RESOURCES;
    }

    return NDIS_STATUS_SUCCESS;
}

static VOID
MesonGmacDisconnectInterrupt(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    if (Adapter->InterruptObject)
    {
        MesonGmacDisableInterrupts(Adapter);
        IoDisconnectInterrupt(Adapter->InterruptObject);
        Adapter->InterruptObject = NULL;
        KeRemoveQueueDpc(&Adapter->InterruptDpc);
        KeFlushQueuedDpcs();
    }
}

static NDIS_STATUS
MesonGmacCopyQuery(
    _Inout_ PNDIS_OID_REQUEST OidRequest,
    _In_reads_bytes_(Length) const VOID *Source,
    _In_ ULONG Length)
{
    PVOID InfoBuffer = OidRequest->DATA.QUERY_INFORMATION.InformationBuffer;
    UINT InfoBufferLength = OidRequest->DATA.QUERY_INFORMATION.InformationBufferLength;
    PUINT BytesWritten = &OidRequest->DATA.QUERY_INFORMATION.BytesWritten;
    PUINT BytesNeeded = &OidRequest->DATA.QUERY_INFORMATION.BytesNeeded;

    *BytesWritten = 0;
    *BytesNeeded = 0;

    if (InfoBufferLength < Length)
    {
        *BytesNeeded = Length;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }

    RtlCopyMemory(InfoBuffer, Source, Length);
    *BytesWritten = Length;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
MesonGmacQueryInformation(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _Inout_ PNDIS_OID_REQUEST OidRequest)
{
    NDIS_OID Oid = OidRequest->DATA.QUERY_INFORMATION.Oid;
    union
    {
        ULONG Ulong;
        USHORT Ushort;
        ULONG64 Ulong64;
        NDIS_MEDIUM Medium;
        NDIS_HARDWARE_STATUS HardwareStatus;
        NDIS_MEDIA_STATE MediaState;
        NDIS_PHYSICAL_MEDIUM PhysicalMedium;
        NDIS_LINK_STATE LinkState;
        UCHAR Mac[ETH_LENGTH_OF_ADDRESS];
    } Data;

    RtlZeroMemory(&Data, sizeof(Data));

    switch (Oid)
    {
        case OID_GEN_SUPPORTED_LIST:
            return MesonGmacCopyQuery(OidRequest, MesonGmacSupportedOids, sizeof(MesonGmacSupportedOids));

        case OID_GEN_HARDWARE_STATUS:
            Data.HardwareStatus = NdisHardwareStatusReady;
            return MesonGmacCopyQuery(OidRequest, &Data.HardwareStatus, sizeof(Data.HardwareStatus));

        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE:
            Data.Medium = NdisMedium802_3;
            return MesonGmacCopyQuery(OidRequest, &Data.Medium, sizeof(Data.Medium));

        case OID_GEN_PHYSICAL_MEDIUM:
            Data.PhysicalMedium = NdisPhysicalMedium802_3;
            return MesonGmacCopyQuery(OidRequest, &Data.PhysicalMedium, sizeof(Data.PhysicalMedium));

        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_MAXIMUM_FRAME_SIZE:
            Data.Ulong = MESONG12_DWMAC_MTU;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_CURRENT_LOOKAHEAD:
            Data.Ulong = Adapter->Lookahead;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_MAXIMUM_TOTAL_SIZE:
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE:
            Data.Ulong = MESONG12_DWMAC_FRAME_SIZE;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_LINK_SPEED:
            Data.Ulong = (ULONG)(Adapter->LinkSpeed / 100);
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_VENDOR_ID:
            Data.Ulong = ((ULONG)Adapter->PermanentMacAddress[0] << 16) |
                         ((ULONG)Adapter->PermanentMacAddress[1] << 8) |
                         Adapter->PermanentMacAddress[2];
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_VENDOR_DESCRIPTION:
        {
            static const CHAR Description[] = "Amlogic G12A/SM1 Gigabit Ethernet";
            return MesonGmacCopyQuery(OidRequest, Description, sizeof(Description));
        }

        case OID_GEN_DRIVER_VERSION:
        case OID_GEN_VENDOR_DRIVER_VERSION:
            Data.Ushort = MESONG12_DWMAC_DRIVER_VERSION;
            return MesonGmacCopyQuery(OidRequest, &Data.Ushort, sizeof(Data.Ushort));

        case OID_GEN_CURRENT_PACKET_FILTER:
            Data.Ulong = Adapter->PacketFilter;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_MAC_OPTIONS:
            Data.Ulong = MESONG12_DWMAC_MAC_OPTIONS;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        case OID_GEN_MEDIA_CONNECT_STATUS:
            Data.MediaState = (Adapter->MediaConnectState == MediaConnectStateConnected) ?
                              NdisMediaStateConnected :
                              NdisMediaStateDisconnected;
            return MesonGmacCopyQuery(OidRequest, &Data.MediaState, sizeof(Data.MediaState));

        case OID_GEN_LINK_STATE:
            Data.LinkState.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
            Data.LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
            Data.LinkState.Header.Size = sizeof(NDIS_LINK_STATE);
            Data.LinkState.MediaConnectState = Adapter->MediaConnectState;
            Data.LinkState.MediaDuplexState = Adapter->MediaDuplexState;
            Data.LinkState.XmitLinkSpeed = Adapter->LinkSpeed;
            Data.LinkState.RcvLinkSpeed = Adapter->LinkSpeed;
            Data.LinkState.PauseFunctions = NdisPauseFunctionsUnsupported;
            return MesonGmacCopyQuery(OidRequest, &Data.LinkState, sizeof(Data.LinkState));

        case OID_GEN_XMIT_OK:
            Data.Ulong64 = Adapter->TxPackets;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong64, sizeof(Data.Ulong64));

        case OID_GEN_RCV_OK:
            Data.Ulong64 = Adapter->RxPackets;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong64, sizeof(Data.Ulong64));

        case OID_GEN_XMIT_ERROR:
            Data.Ulong64 = Adapter->TxErrors;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong64, sizeof(Data.Ulong64));

        case OID_GEN_RCV_ERROR:
            Data.Ulong64 = Adapter->RxErrors;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong64, sizeof(Data.Ulong64));

        case OID_GEN_RCV_NO_BUFFER:
            Data.Ulong64 = Adapter->RxNoBuffer;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong64, sizeof(Data.Ulong64));

        case OID_802_3_PERMANENT_ADDRESS:
            RtlCopyMemory(Data.Mac, Adapter->PermanentMacAddress, ETH_LENGTH_OF_ADDRESS);
            return MesonGmacCopyQuery(OidRequest, Data.Mac, ETH_LENGTH_OF_ADDRESS);

        case OID_802_3_CURRENT_ADDRESS:
            RtlCopyMemory(Data.Mac, Adapter->CurrentMacAddress, ETH_LENGTH_OF_ADDRESS);
            return MesonGmacCopyQuery(OidRequest, Data.Mac, ETH_LENGTH_OF_ADDRESS);

        case OID_802_3_MULTICAST_LIST:
            return MesonGmacCopyQuery(OidRequest,
                                   Adapter->MulticastList,
                                   Adapter->MulticastCount * ETH_LENGTH_OF_ADDRESS);

        case OID_802_3_MAXIMUM_LIST_SIZE:
            Data.Ulong = MESONG12_DWMAC_MAX_MULTICAST;
            return MesonGmacCopyQuery(OidRequest, &Data.Ulong, sizeof(Data.Ulong));

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static NDIS_STATUS
MesonGmacSetInformation(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter,
    _Inout_ PNDIS_OID_REQUEST OidRequest)
{
    NDIS_OID Oid = OidRequest->DATA.SET_INFORMATION.Oid;
    PVOID InfoBuffer = OidRequest->DATA.SET_INFORMATION.InformationBuffer;
    UINT InfoBufferLength = OidRequest->DATA.SET_INFORMATION.InformationBufferLength;
    PUINT BytesRead = &OidRequest->DATA.SET_INFORMATION.BytesRead;
    PUINT BytesNeeded = &OidRequest->DATA.SET_INFORMATION.BytesNeeded;

    *BytesRead = 0;
    *BytesNeeded = 0;

    switch (Oid)
    {
        case OID_GEN_CURRENT_PACKET_FILTER:
            if (InfoBufferLength < sizeof(ULONG))
            {
                *BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }

            if (*(PULONG)InfoBuffer & ~MESONG12_DWMAC_SUPPORTED_FILTERS)
                return NDIS_STATUS_NOT_SUPPORTED;
            Adapter->PacketFilter = *(PULONG)InfoBuffer;
            MesonGmacApplyPacketFilter(Adapter);
            *BytesRead = sizeof(ULONG);
            return NDIS_STATUS_SUCCESS;

        case OID_GEN_CURRENT_LOOKAHEAD:
            if (InfoBufferLength < sizeof(ULONG))
            {
                *BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }

            Adapter->Lookahead = min(*(PULONG)InfoBuffer, MESONG12_DWMAC_MTU);
            *BytesRead = sizeof(ULONG);
            return NDIS_STATUS_SUCCESS;

        case OID_802_3_MULTICAST_LIST:
            if ((InfoBufferLength % ETH_LENGTH_OF_ADDRESS) != 0)
                return NDIS_STATUS_INVALID_LENGTH;

            if (InfoBufferLength > sizeof(Adapter->MulticastList))
            {
                *BytesNeeded = sizeof(Adapter->MulticastList);
                return NDIS_STATUS_INVALID_LENGTH;
            }

            Adapter->MulticastCount = InfoBufferLength / ETH_LENGTH_OF_ADDRESS;
            RtlCopyMemory(Adapter->MulticastList, InfoBuffer, InfoBufferLength);
            MesonGmacApplyPacketFilter(Adapter);
            *BytesRead = InfoBufferLength;
            return NDIS_STATUS_SUCCESS;

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static VOID
MesonGmacFreeAdapter(
    _In_ PMESONG12_DWMAC_ADAPTER Adapter)
{
    MesonGmacDisconnectInterrupt(Adapter);
    MesonGmacStopHardware(Adapter);
    MesonGmacFreeDatapath(Adapter);
    MesonGmacUnmapResources(Adapter);
    NdisFreeSpinLock(&Adapter->MdioLock);
    NdisFreeSpinLock(&Adapter->TxLock);
    NdisFreeSpinLock(&Adapter->RxLock);
    ExFreePoolWithTag(Adapter, MESONG12_DWMAC_TAG);
}

static NDIS_STATUS NTAPI
MesonGmacInitializeEx(
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    PMESONG12_DWMAC_ADAPTER Adapter;
    NDIS_STATUS Status;

    UNREFERENCED_PARAMETER(MiniportDriverContext);

    Adapter = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Adapter), MESONG12_DWMAC_TAG);
    if (!Adapter)
        return NDIS_STATUS_RESOURCES;

    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->MiniportHandle = MiniportAdapterHandle;
    Adapter->Lookahead = MESONG12_DWMAC_MTU;
    Adapter->MaximumLinkSpeed = MESONG12_DWMAC_LINK_SPEED_1G;
    Adapter->LinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    Adapter->MediaConnectState = MediaConnectStateDisconnected;
    Adapter->MediaDuplexState = MediaDuplexStateUnknown;
    Adapter->PacketFilter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST;
    NdisAllocateSpinLock(&Adapter->RxLock);
    NdisAllocateSpinLock(&Adapter->TxLock);
    NdisAllocateSpinLock(&Adapter->MdioLock);

    Status = MesonGmacSetRegistrationAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    NdisMGetDeviceProperty(MiniportAdapterHandle,
                           &Adapter->PhysicalDeviceObject,
                           NULL,
                           NULL,
                           NULL,
                           NULL);

    Status = MesonGmacMapResources(Adapter,
                                (PNDIS_RESOURCE_LIST)MiniportInitParameters->AllocatedResources);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = MesonGmacReadConfiguration(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = MesonGmacPowerOn(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;
    Adapter->HardwarePowered = TRUE;

    MesonGmacResetPhy(Adapter);

    Status = MesonGmacInitializeHardware(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    if (!MesonGmacProbePhy(Adapter))
    {
        DPRINT1("MESONG12_DWMAC: no PHY answers on the MDIO bus\n");
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Failure;
    }
    MesonGmacConfigurePhy(Adapter);
    DPRINT1("MESONG12_DWMAC: version 0x%08lx MMIO 0x%I64x irq %lu PHY%u id 0x%08lx MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            MesonGmacRead32(Adapter, MESON_MAC_VERSION),
            Adapter->RegisterPhysical.QuadPart,
            Adapter->InterruptSource,
            Adapter->PhyAddress,
            Adapter->PhyId,
            Adapter->CurrentMacAddress[0],
            Adapter->CurrentMacAddress[1],
            Adapter->CurrentMacAddress[2],
            Adapter->CurrentMacAddress[3],
            Adapter->CurrentMacAddress[4],
            Adapter->CurrentMacAddress[5]);
    MesonGmacRefreshLink(Adapter);

    Status = MesonGmacInitializeDatapath(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = MesonGmacConnectInterrupt(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = MesonGmacSetGeneralAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    MesonGmacWrite32(Adapter, MESON_DMA_STATUS, MESON_DMA_STATUS_ALL);
    MesonGmacEnableInterrupts(Adapter);

    NdisMInitializeTimer(&Adapter->LinkTimer, Adapter->MiniportHandle, MesonGmacLinkTimer, Adapter);
    Adapter->LinkTimerInitialized = TRUE;
    NdisMSetPeriodicTimer(&Adapter->LinkTimer, 1000);
    return NDIS_STATUS_SUCCESS;

Failure:
    DPRINT1("MESONG12_DWMAC: initialization failed 0x%08x\n", Status);
    MesonGmacFreeAdapter(Adapter);
    return Status;
}

static VOID NTAPI
MesonGmacHaltEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)MiniportAdapterContext;

    UNREFERENCED_PARAMETER(HaltAction);

    if (!Adapter)
        return;

    MesonGmacStopLinkTimer(Adapter);
    MesonGmacFreeAdapter(Adapter);
}

static NDIS_STATUS NTAPI
MesonGmacPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(PauseParameters);
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI
MesonGmacRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RestartParameters);
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI
MesonGmacSendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER_LIST NextNbl;
    PNET_BUFFER_LIST FailHead = NULL;
    PNET_BUFFER_LIST FailTail = NULL;
    ULONG CompleteFlags = 0;

    UNREFERENCED_PARAMETER(PortNumber);

    if (NDIS_TEST_SEND_AT_DISPATCH_LEVEL(SendFlags))
        CompleteFlags |= NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL;

    MesonGmacDrainTxCompletions(Adapter);

    for (Nbl = NetBufferLists; Nbl; Nbl = NextNbl)
    {
        PNET_BUFFER NetBuffer;
        NDIS_STATUS Status = NDIS_STATUS_SUCCESS;
        ULONG Index;
        ULONG Length = 0;
        ULONG NetBufferCount = 0;
        ULONG Offset;
        ULONG StartIndex;

        NextNbl = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        NetBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
        if (!Adapter->DatapathReady ||
            Adapter->MediaConnectState != MediaConnectStateConnected)
        {
            Status = NDIS_STATUS_MEDIA_DISCONNECTED;
            goto FailNbl;
        }

        if (!NetBuffer)
        {
            Status = NDIS_STATUS_INVALID_PACKET;
            goto FailNbl;
        }

        for (; NetBuffer; NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
        {
            if (NET_BUFFER_DATA_LENGTH(NetBuffer) > MESONG12_DWMAC_FRAME_SIZE ||
                NET_BUFFER_DATA_LENGTH(NetBuffer) < ETH_LENGTH_OF_ADDRESS)
            {
                Status = NDIS_STATUS_INVALID_LENGTH;
                goto FailNbl;
            }

            NetBufferCount++;
            if (NetBufferCount >= MESONG12_DWMAC_TX_RING_SIZE)
            {
                Status = NDIS_STATUS_RESOURCES;
                goto FailNbl;
            }
        }

        NdisAcquireSpinLock(&Adapter->TxLock);
        if (Adapter->TxFree < NetBufferCount)
        {
            NdisReleaseSpinLock(&Adapter->TxLock);
            Status = NDIS_STATUS_RESOURCES;
            goto FailNbl;
        }

        StartIndex = Adapter->TxHead;
        NetBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
        for (Offset = 0; NetBuffer; Offset++, NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
        {
            Index = (StartIndex + Offset) % MESONG12_DWMAC_TX_RING_SIZE;
            Status = MesonGmacCopyNetBuffer(NetBuffer,
                                         Adapter->TxBuffers[Index].VirtualAddress,
                                         MESONG12_DWMAC_BUFFER_SIZE,
                                         &Length);
            if (Status != NDIS_STATUS_SUCCESS)
            {
                while (Offset > 0)
                {
                    Offset--;
                    Index = (StartIndex + Offset) % MESONG12_DWMAC_TX_RING_SIZE;
                    Adapter->TxBuffers[Index].Length = 0;
                }
                NdisReleaseSpinLock(&Adapter->TxLock);
                goto FailNbl;
            }

            Adapter->TxBuffers[Index].Length = Length;
        }

        NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_PENDING;
        KeMemoryBarrier();
        for (Offset = 0; Offset < NetBufferCount; Offset++)
        {
            PMESONG12_DWMAC_DESCRIPTOR Descriptor;
            PMESONG12_DWMAC_TX_BUFFER TxBuffer;

            Index = (StartIndex + Offset) % MESONG12_DWMAC_TX_RING_SIZE;
            Descriptor = &Adapter->TxRing[Index];
            TxBuffer = &Adapter->TxBuffers[Index];
            Length = TxBuffer->Length;

            TxBuffer->NetBufferList = Nbl;
            TxBuffer->EndOfNetBufferList = (Offset == NetBufferCount - 1);
            Descriptor->Des1 = (Length & MESON_TX_DESC_BUFFER_SIZE_MASK) |
                               MESON_TX_DESC_FIRST | MESON_TX_DESC_LAST |
                               MESON_TX_DESC_INTERRUPT;
            if (Index == MESONG12_DWMAC_TX_RING_SIZE - 1)
                Descriptor->Des1 |= MESON_DESC_END_RING;
            Descriptor->Des2 = TxBuffer->PhysicalAddress.LowPart;
            Descriptor->Des3 = 0;
            KeMemoryBarrier();
            Descriptor->Des0 = MESON_DESC_OWN;
        }

        Adapter->TxHead = (StartIndex + NetBufferCount) % MESONG12_DWMAC_TX_RING_SIZE;
        Adapter->TxFree -= NetBufferCount;
        KeMemoryBarrier();
        MesonGmacWrite32(Adapter, MESON_DMA_TX_POLL, 0);

        NdisReleaseSpinLock(&Adapter->TxLock);

        continue;

FailNbl:
        NET_BUFFER_LIST_STATUS(Nbl) = Status;
        Adapter->TxErrors++;
        if (!FailHead)
            FailHead = Nbl;
        else
            NET_BUFFER_LIST_NEXT_NBL(FailTail) = Nbl;
        FailTail = Nbl;
    }

    if (FailHead)
    {
        NET_BUFFER_LIST_NEXT_NBL(FailTail) = NULL;
        NdisMSendNetBufferListsComplete(Adapter->MiniportHandle, FailHead, CompleteFlags);
    }
}

static VOID NTAPI
MesonGmacReturnNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER_LIST NextNbl;

    UNREFERENCED_PARAMETER(ReturnFlags);

    if (!Adapter)
        return;

    for (Nbl = NetBufferLists; Nbl; Nbl = NextNbl)
    {
        ULONG Index;

        NextNbl = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
        Index = (ULONG)(ULONG_PTR)NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0];

        NdisAcquireSpinLock(&Adapter->RxLock);
        if (Index < MESONG12_DWMAC_RX_RING_SIZE &&
            Adapter->RxBuffers[Index].NetBufferList == Nbl &&
            Adapter->RxBuffers[Index].Indicated)
        {
            Adapter->RxBuffers[Index].Indicated = FALSE;
            MesonGmacRearmRxDescriptor(Adapter, Index);
            if (Adapter->DatapathReady)
                MesonGmacKickRx(Adapter);
        }
        NdisReleaseSpinLock(&Adapter->RxLock);
    }
}

static VOID NTAPI
MesonGmacCancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}

static BOOLEAN NTAPI
MesonGmacCheckForHang(
    _In_ NDIS_HANDLE MiniportAdapterContext)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    return FALSE;
}

static NDIS_STATUS NTAPI
MesonGmacReset(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Out_ PBOOLEAN AddressingReset)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);

    if (AddressingReset)
        *AddressingReset = FALSE;

    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI
MesonGmacOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Inout_ PNDIS_OID_REQUEST OidRequest)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)MiniportAdapterContext;

    switch (OidRequest->RequestType)
    {
        case NdisRequestQueryInformation:
        case NdisRequestQueryStatistics:
            return MesonGmacQueryInformation(Adapter, OidRequest);

        case NdisRequestSetInformation:
            return MesonGmacSetInformation(Adapter, OidRequest);

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static VOID NTAPI
MesonGmacCancelOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID RequestId)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RequestId);
}

static VOID NTAPI
MesonGmacDevicePnPEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ struct _NET_DEVICE_PNP_EVENT *NetDevicePnPEvent)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(NetDevicePnPEvent);
}

static VOID NTAPI
MesonGmacShutdown(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    PMESONG12_DWMAC_ADAPTER Adapter = (PMESONG12_DWMAC_ADAPTER)MiniportAdapterContext;

    UNREFERENCED_PARAMETER(ShutdownAction);

    if (Adapter)
        MesonGmacStopHardware(Adapter);
}

static VOID NTAPI
MesonGmacUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    if (MesonGmacDriverHandle)
    {
        NdisMDeregisterMiniportDriver(MesonGmacDriverHandle);
        MesonGmacDriverHandle = NULL;
    }
}

NTSTATUS NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Chars;

    RtlZeroMemory(&Chars, sizeof(Chars));
    Chars.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Chars.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Chars.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Chars.MajorNdisVersion = 6;
    Chars.MinorNdisVersion = 30;
    Chars.MajorDriverVersion = 1;
    Chars.MinorDriverVersion = 0;
    Chars.InitializeHandlerEx = MesonGmacInitializeEx;
    Chars.HaltHandlerEx = MesonGmacHaltEx;
    Chars.UnloadHandler = MesonGmacUnload;
    Chars.PauseHandler = MesonGmacPause;
    Chars.RestartHandler = MesonGmacRestart;
    Chars.OidRequestHandler = MesonGmacOidRequest;
    Chars.SendNetBufferListsHandler = MesonGmacSendNetBufferLists;
    Chars.ReturnNetBufferListsHandler = MesonGmacReturnNetBufferLists;
    Chars.CancelSendHandler = MesonGmacCancelSend;
    Chars.CheckForHangHandlerEx = MesonGmacCheckForHang;
    Chars.ResetHandlerEx = MesonGmacReset;
    Chars.DevicePnPEventNotifyHandler = MesonGmacDevicePnPEventNotify;
    Chars.ShutdownHandlerEx = MesonGmacShutdown;
    Chars.CancelOidRequestHandler = MesonGmacCancelOidRequest;

    return NdisMRegisterMiniportDriver(DriverObject,
                                       RegistryPath,
                                       NULL,
                                       &Chars,
                                       &MesonGmacDriverHandle);
}
