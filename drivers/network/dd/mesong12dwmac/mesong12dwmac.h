/*
 * PROJECT:     LiberNT ARM64 DWMAC Ethernet Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Amlogic G12A/SM1/SC2 and RK3328 DWMAC 3.70a NDIS 6.30 miniport header
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include <ndis.h>
#include <ifdef.h>
#include <ipifcons.h>
#include <libernt/drivers/fdtdrv.h>
#include <libernt/drivers/mesonsc2.h>

#define NDEBUG
#include <libernt/debug.h>

#ifndef ETH_LENGTH_OF_ADDRESS
#define ETH_LENGTH_OF_ADDRESS 6
#endif

#define MESONG12_DWMAC_TAG 'G2DM'
#define MESONG12_DWMAC_DRIVER_VERSION 0x0100
#define MESONG12_DWMAC_MAX_MULTICAST 32
#define MESONG12_DWMAC_MTU 1500
#define MESONG12_DWMAC_FRAME_SIZE 1514
#define MESONG12_DWMAC_FCS_SIZE 4
#define MESONG12_DWMAC_BUFFER_SIZE 1536
#define MESONG12_DWMAC_RX_RING_SIZE 512
#define MESONG12_DWMAC_TX_RING_SIZE 256
#define MESONG12_DWMAC_RX_BUDGET 128
#define MESONG12_DWMAC_DMA_LIMIT 0xFFFFFFFFULL
#define MESONG12_DWMAC_LINK_SPEED_10M 10000000ULL
#define MESONG12_DWMAC_LINK_SPEED_100M 100000000ULL
#define MESONG12_DWMAC_LINK_SPEED_1G 1000000000ULL
#define MESONG12_DWMAC_MAC_OPTIONS (NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | \
                                    NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | \
                                    NDIS_MAC_OPTION_NO_LOOPBACK)
#define MESONG12_DWMAC_SUPPORTED_FILTERS (NDIS_PACKET_TYPE_DIRECTED | \
                                          NDIS_PACKET_TYPE_MULTICAST | \
                                          NDIS_PACKET_TYPE_ALL_MULTICAST | \
                                          NDIS_PACKET_TYPE_BROADCAST | \
                                          NDIS_PACKET_TYPE_PROMISCUOUS)

#define MESON_MAC_CONFIG 0x0000
#define MESON_MAC_FRAME_FILTER 0x0004
#define MESON_MAC_GMII_ADDR 0x0010
#define MESON_MAC_GMII_DATA 0x0014
#define MESON_MAC_VERSION 0x0020
#define MESON_MAC_ADDR_HIGH0 0x0040
#define MESON_MAC_ADDR_LOW0 0x0044

#define MESON_MAC_CONFIG_RE (1u << 2)
#define MESON_MAC_CONFIG_TE (1u << 3)
#define MESON_MAC_CONFIG_DM (1u << 11)
#define MESON_MAC_CONFIG_FES (1u << 14)
#define MESON_MAC_CONFIG_PS (1u << 15)
#define MESON_MAC_FRAME_FILTER_PR (1u << 0)
#define MESON_MAC_FRAME_FILTER_PM (1u << 4)
#define MESON_MAC_ADDR_ENABLE (1u << 31)

#define MESON_GMII_ADDR_BUSY (1u << 0)
#define MESON_GMII_ADDR_WRITE (1u << 1)
#define MESON_GMII_ADDR_READ 0u
#define MESON_GMII_ADDR_CSR_SHIFT 2
#define MESON_GMII_ADDR_CSR_250_300M 5u
#define MESON_GMII_ADDR_REG_SHIFT 6
#define MESON_GMII_ADDR_PHY_SHIFT 11

#define MESON_DMA_BUS_MODE 0x1000
#define MESON_DMA_TX_POLL 0x1004
#define MESON_DMA_RX_POLL 0x1008
#define MESON_DMA_RX_DESC_BASE 0x100c
#define MESON_DMA_TX_DESC_BASE 0x1010
#define MESON_DMA_STATUS 0x1014
#define MESON_DMA_OPERATION_MODE 0x1018
#define MESON_DMA_INTERRUPT_ENABLE 0x101c

#define MESON_DMA_BUS_MODE_SWR (1u << 0)
#define MESON_DMA_BUS_MODE_PBL_SHIFT 8
#define MESON_DMA_BUS_MODE_PBL_MASK (0x3fu << MESON_DMA_BUS_MODE_PBL_SHIFT)
#define MESON_DMA_BUS_MODE_RPBL_SHIFT 17
#define MESON_DMA_BUS_MODE_RPBL_MASK (0x3fu << MESON_DMA_BUS_MODE_RPBL_SHIFT)
#define MESON_DMA_BUS_MODE_USP (1u << 23)
#define MESON_DMA_BUS_MODE_AAL (1u << 25)
#define MESON_DMA_OPERATION_ST (1u << 13)
#define MESON_DMA_OPERATION_SR (1u << 1)

#define MESON_DMA_STATUS_TI (1u << 0)
#define MESON_DMA_STATUS_TPS (1u << 1)
#define MESON_DMA_STATUS_TU (1u << 2)
#define MESON_DMA_STATUS_OVF (1u << 4)
#define MESON_DMA_STATUS_UNF (1u << 5)
#define MESON_DMA_STATUS_RI (1u << 6)
#define MESON_DMA_STATUS_RU (1u << 7)
#define MESON_DMA_STATUS_RPS (1u << 8)
#define MESON_DMA_STATUS_RWT (1u << 9)
#define MESON_DMA_STATUS_ETI (1u << 10)
#define MESON_DMA_STATUS_FBE (1u << 13)
#define MESON_DMA_STATUS_AIS (1u << 15)
#define MESON_DMA_STATUS_NIS (1u << 16)
#define MESON_DMA_STATUS_ALL (MESON_DMA_STATUS_TI | MESON_DMA_STATUS_TPS | \
                              MESON_DMA_STATUS_TU | MESON_DMA_STATUS_OVF | \
                              MESON_DMA_STATUS_UNF | MESON_DMA_STATUS_RI | \
                              MESON_DMA_STATUS_RU | MESON_DMA_STATUS_RPS | \
                              MESON_DMA_STATUS_RWT | MESON_DMA_STATUS_ETI | \
                              MESON_DMA_STATUS_FBE | MESON_DMA_STATUS_AIS | \
                              MESON_DMA_STATUS_NIS)
#define MESONG12_DWMAC_INT_MASK (MESON_DMA_STATUS_TI | MESON_DMA_STATUS_RI | \
                                 MESON_DMA_STATUS_RU | MESON_DMA_STATUS_FBE | \
                                 MESON_DMA_STATUS_AIS | MESON_DMA_STATUS_NIS)

#define MESON_DESC_OWN (1u << 31)
#define MESON_RX_DESC_FRAME_LENGTH_MASK (0x3fffu << 16)
#define MESON_RX_DESC_ERROR_SUMMARY (1u << 15)
#define MESON_RX_DESC_LAST (1u << 8)
#define MESON_RX_DESC_FIRST (1u << 9)
#define MESON_RX_DESC_BUFFER_SIZE_MASK 0x7ffu
#define MESON_DESC_END_RING (1u << 25)
#define MESON_TX_DESC_BUFFER_SIZE_MASK 0x7ffu
#define MESON_TX_DESC_FIRST (1u << 29)
#define MESON_TX_DESC_LAST (1u << 30)
#define MESON_TX_DESC_INTERRUPT (1u << 31)
#define MESON_TX_DESC_ERROR_SUMMARY (1u << 15)

#define MESON_MII_BMCR 0
#define MESON_MII_BMSR 1
#define MESON_MII_PHYSID1 2
#define MESON_MII_PHYSID2 3
#define MESON_MII_ADVERTISE 4
#define MESON_MII_LPA 5
#define MESON_MII_CTRL1000 9
#define MESON_MII_STAT1000 10

#define MESON_BMCR_ANRESTART 0x0200
#define MESON_BMCR_ANENABLE 0x1000
#define MESON_BMSR_LSTATUS 0x0004
#define MESON_BMSR_ANEGCOMPLETE 0x0020
#define MESON_ADVERTISE_CSMA 0x0001
#define MESON_ADVERTISE_10HALF 0x0020
#define MESON_ADVERTISE_10FULL 0x0040
#define MESON_ADVERTISE_100HALF 0x0080
#define MESON_ADVERTISE_100FULL 0x0100
#define MESON_ADVERTISE_1000HALF 0x0100
#define MESON_ADVERTISE_ALL (MESON_ADVERTISE_10HALF | MESON_ADVERTISE_10FULL | \
                             MESON_ADVERTISE_100HALF | MESON_ADVERTISE_100FULL)
#define MESON_ADVERTISE_1000FULL 0x0200
#define MESON_LPA_1000HALF 0x0400
#define MESON_LPA_1000FULL 0x0800

#define MESON_HHI_GCLK_MPEG0 0x140
#define MESON_HHI_GCLK_MPEG1 0x144
#define MESON_HHI_MEM_PD_REG0 0x100
#define MESON_MDIO_MUX_PHY_CNTL2 0x88
#define MESON_PRG_ETH0 0x00
#define MESON_PRG_ETH1 0x04
#define MESON_PRG_ETH0_PHY_MODE_MASK 0x7u
#define MESON_PRG_ETH0_PHY_MODE_RGMII 1u
#define MESON_PRG_ETH0_TX_DELAY_MASK (0x3u << 5)
#define MESON_PRG_ETH0_TX_DELAY_SHIFT 5
#define MESON_PRG_ETH0_CLK_PARENT_MPLL2 (1u << 4)
#define MESON_PRG_ETH0_RGMII_TX_CLK_ENABLE (1u << 10)
#define MESON_PRG_ETH0_TX_AND_PHY_REF_CLK (1u << 12)
#define MESON_PRG_ETH0_CLK_DIV_MASK (0x7u << 7)
#define MESON_PRG_ETH0_CLK_DIV_4 (4u << 7)
#define MESON_PRG_ETH1_RX_CLK_DELAY_MASK (0xfu << 16)
#define MESON_HHI_ETH_CLK_ENABLE (1u << 3)
#define MESON_HHI_ETH_PHY_CLK_ENABLE (1u << 4)
#define MESON_HHI_ETH_POWER_DOWN_MASK (0x3u << 2)

#define MESON_GPIOZ_COUNT 16u
#define MESON_GPIOZ_MUX_FUNCTION_WIDTH 4u
#define MESON_GPIOZ_MUX_FUNCTION_MASK 0x0fu
#include "mesong12dwmac_pins.h"
#define MESON_PHY_RESET_DEFAULT_ASSERT_US 10000u
#define MESON_PHY_RESET_DEFAULT_DEASSERT_US 50000u
#define MESON_PHY_RESET_MAX_DELAY_US 1000000u

#define MESON_EFUSE_READ_SMC 0x82000030u
#define MESON_EFUSE_SHMEM_OUT_SMC 0x82000021u
#define MESON_EFUSE_SHMEM_SIZE 4096u
#define MESON_CHIP_ID_SMC 0x82000044u
#define MESON_CHIP_ID_OFFSET 4u
#define MESON_CHIP_ID_SIZE 12u

#define RK3328_CRU_CLKGATE_BASE 0x200u
#define RK3328_CRU_SOFTRST_BASE 0x300u
#define RK3328_CRU_MIN_SIZE 0x400u
#define RK3328_GRF_MAC_CON2 0x0908u
#define RK3328_GRF_MACPHY_CON0 0x0b00u
#define RK3328_GRF_MACPHY_CON1 0x0b04u
#define RK3328_GRF_MACPHY_CON2 0x0b08u
#define RK3328_GRF_MACPHY_CON3 0x0b0cu
#define RK3328_GRF_MIN_SIZE 0x0b10u

#define RK3328_SCLK_MAC2PHY_RXTX 83u
#define RK3328_SCLK_MAC2PHY_SRC 84u
#define RK3328_SCLK_MAC2PHY_REF 85u
#define RK3328_SCLK_MAC2PHY_OUT 86u
#define RK3328_ACLK_MAC2PHY 149u
#define RK3328_PCLK_MAC2PHY 222u
#define RK3328_SRST_GMAC2PHY_A 98u
#define RK3328_SRST_MACPHY 100u

typedef struct _MESON_GPIOZ_LAYOUT
{
    PCSTR Compatible;
    PCSTR PullEnableRegion;
    PCSTR DriveRegion;
    ULONG FirstPin;
    ULONG Direction;
    ULONG Output;
    ULONG Mux;
    ULONG PullEnable;
    ULONG Drive;
} MESON_GPIOZ_LAYOUT, *PMESON_GPIOZ_LAYOUT;

typedef struct _MESONG12_DWMAC_DESCRIPTOR
{
    volatile ULONG Des0;
    volatile ULONG Des1;
    volatile ULONG Des2;
    volatile ULONG Des3;
} MESONG12_DWMAC_DESCRIPTOR, *PMESONG12_DWMAC_DESCRIPTOR;

C_ASSERT(sizeof(MESONG12_DWMAC_DESCRIPTOR) == 16);

typedef struct _MESONG12_DWMAC_RX_BUFFER
{
    PVOID VirtualAddress;
    NDIS_PHYSICAL_ADDRESS PhysicalAddress;
    PMDL Mdl;
    PNET_BUFFER_LIST NetBufferList;
    BOOLEAN Indicated;
} MESONG12_DWMAC_RX_BUFFER, *PMESONG12_DWMAC_RX_BUFFER;

typedef struct _MESONG12_DWMAC_TX_BUFFER
{
    PVOID VirtualAddress;
    NDIS_PHYSICAL_ADDRESS PhysicalAddress;
    ULONG Length;
    PNET_BUFFER_LIST NetBufferList;
    BOOLEAN EndOfNetBufferList;
} MESONG12_DWMAC_TX_BUFFER, *PMESONG12_DWMAC_TX_BUFFER;

typedef struct _MESONG12_DWMAC_ADAPTER
{
    NDIS_HANDLE MiniportHandle;
    PDEVICE_OBJECT PhysicalDeviceObject;
    PUCHAR RegisterBase;
    ULONG RegisterLength;
    PHYSICAL_ADDRESS RegisterPhysical;
    PUCHAR PrgRegisterBase;
    ULONG PrgRegisterLength;
    PHYSICAL_ADDRESS PrgRegisterPhysical;
    PUCHAR HhiRegisterBase;
    ULONG HhiRegisterLength;
    PHYSICAL_ADDRESS HhiRegisterPhysical;
    PUCHAR MdioMuxBase;
    ULONG MdioMuxLength;
    PHYSICAL_ADDRESS MdioMuxPhysical;
    PUCHAR RkGrfBase;
    ULONG RkGrfLength;
    PHYSICAL_ADDRESS RkGrfPhysical;
    PUCHAR RkCruBase;
    ULONG RkCruLength;
    PHYSICAL_ADDRESS RkCruPhysical;
    PUCHAR EfuseOutputBase;
    ULONG EfuseOutputLength;
    PHYSICAL_ADDRESS EfuseOutputPhysical;
    PUCHAR GpioRegisterBase;
    ULONG GpioRegisterLength;
    PHYSICAL_ADDRESS GpioRegisterPhysical;
    PUCHAR GpioMuxBase;
    ULONG GpioMuxLength;
    PHYSICAL_ADDRESS GpioMuxPhysical;
    PUCHAR GpioPullEnableBase;
    ULONG GpioPullEnableLength;
    PUCHAR GpioDriveBase;
    ULONG GpioDriveLength;
    ULONG InterruptSource;
    BOOLEAN InterruptAssigned;
    PKINTERRUPT InterruptObject;
    KDPC InterruptDpc;
    volatile LONG InterruptPending;
    NDIS_HANDLE RxNblPool;
    NDIS_SPIN_LOCK RxLock;
    NDIS_SPIN_LOCK TxLock;
    NDIS_SPIN_LOCK MdioLock;
    PMESONG12_DWMAC_DESCRIPTOR RxRing;
    NDIS_PHYSICAL_ADDRESS RxRingPhysical;
    ULONG RxRingLength;
    MESONG12_DWMAC_RX_BUFFER RxBuffers[MESONG12_DWMAC_RX_RING_SIZE];
    ULONG RxTail;
    PMESONG12_DWMAC_DESCRIPTOR TxRing;
    NDIS_PHYSICAL_ADDRESS TxRingPhysical;
    ULONG TxRingLength;
    MESONG12_DWMAC_TX_BUFFER TxBuffers[MESONG12_DWMAC_TX_RING_SIZE];
    ULONG TxHead;
    ULONG TxTail;
    ULONG TxFree;
    UCHAR PermanentMacAddress[ETH_LENGTH_OF_ADDRESS];
    UCHAR CurrentMacAddress[ETH_LENGTH_OF_ADDRESS];
    UCHAR MulticastList[MESONG12_DWMAC_MAX_MULTICAST][ETH_LENGTH_OF_ADDRESS];
    ULONG MulticastCount;
    ULONG PacketFilter;
    ULONG Lookahead;
    ULONG64 LinkSpeed;
    ULONG64 MaximumLinkSpeed;
    NDIS_MEDIA_CONNECT_STATE MediaConnectState;
    NDIS_MEDIA_DUPLEX_STATE MediaDuplexState;
    NDIS_MINIPORT_TIMER LinkTimer;
    BOOLEAN LinkTimerInitialized;
    BOOLEAN DatapathReady;
    BOOLEAN HardwarePowered;
    BOOLEAN HhiMapped;
    BOOLEAN RkGrfMapped;
    BOOLEAN RkCruMapped;
    BOOLEAN Rockchip;
    BOOLEAN Sc2;
    BOOLEAN PrgMapped;
    BOOLEAN MdioMuxMapped;
    BOOLEAN EfuseMapped;
    BOOLEAN GpioMapped;
    BOOLEAN GpioMuxMapped;
    BOOLEAN GpioPullEnableMapped;
    BOOLEAN GpioDriveMapped;
    const MESON_GPIOZ_LAYOUT *GpioLayout;
    BOOLEAN PhyResetPresent;
    BOOLEAN PhyResetActiveLow;
    BOOLEAN PhyResetOpenDrain;
    UCHAR PhyResetPin;
    ULONG PhyResetAssertUs;
    ULONG PhyResetDeassertUs;
    UCHAR PhyAddress;
    ULONG PhyId;
    ULONG TxDelayNs;
    ULONG RxDelayPs;
    ULONG64 TxPackets;
    ULONG64 RxPackets;
    ULONG64 TxBytes;
    ULONG64 RxBytes;
    ULONG64 TxErrors;
    ULONG64 RxErrors;
    ULONG64 RxNoBuffer;
    ULONG InterruptCount;
} MESONG12_DWMAC_ADAPTER, *PMESONG12_DWMAC_ADAPTER;
