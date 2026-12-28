/*
 * PROJECT:     LiberNT Broadcom Bluetooth UART transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Broadcom H4 transport for Meson UART controllers
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <libernt/drivers/fdtdrv.h>
#include <bthxddi.h>

#define BRCMBT_TAG                  'tBmB'
#define BRCMBT_PDO_ID               L"BRCMBTUART\\AP6335I"
#define BRCMBT_PDO_COMPATIBLE_ID    L"MS_BTHX_BTHMINI"
#define BRCMBT_FIRMWARE_PATH        L"\\SystemRoot\\System32\\drivers\\brcm\\BCM4335C0.hcd"
#define BRCMBT_FIRMWARE_MAX_SIZE    (512 * 1024)
#define BRCMBT_MAX_HCI_PACKET       1025
#define BRCMBT_MAX_ACL_IN           1021
#define BRCMBT_RX_QUEUE_LIMIT       64
#define BRCMBT_INIT_BAUD            115200
#define BRCMBT_OPER_BAUD            2000000
#define BRCMBT_UART_REGION_SIZE     0x18

#define BRCM_UART_WFIFO             0x00
#define BRCM_UART_RFIFO             0x04
#define BRCM_UART_CONTROL           0x08
#define BRCM_UART_STATUS            0x0C
#define BRCM_UART_MISC              0x10
#define BRCM_UART_REG5              0x14

#define BRCM_UART_TX_EN             (1UL << 12)
#define BRCM_UART_RX_EN             (1UL << 13)
#define BRCM_UART_TWO_WIRE_EN       (1UL << 15)
#define BRCM_UART_TX_RST            (1UL << 22)
#define BRCM_UART_RX_RST            (1UL << 23)
#define BRCM_UART_CLEAR_ERR         (1UL << 24)
#define BRCM_UART_RX_INT_EN         (1UL << 27)
#define BRCM_UART_TX_INT_EN         (1UL << 28)
#define BRCM_UART_RX_EMPTY          (1UL << 20)
#define BRCM_UART_TX_FULL           (1UL << 21)
#define BRCM_UART_TX_EMPTY          (1UL << 22)
#define BRCM_UART_XMIT_BUSY         (1UL << 25)
#define BRCM_UART_BAUD_USE          (1UL << 23)
#define BRCM_UART_BAUD_XTAL         (1UL << 24)
#define BRCM_UART_BAUD_XTAL_DIV2    (1UL << 27)
#define BRCM_UART_HHI_GCLK_MPEG0    0x140
#define BRCM_UART_HHI_UART0_GATE    (1UL << 13)
#define BRCM_UART_HCI_COMMAND       0x01
#define BRCM_UART_HCI_ACL           0x02
#define BRCM_UART_HCI_EVENT         0x04
#define BRCM_UART_HCI_COMMAND_COMPLETE 0x0E
#define BRCM_UART_HCI_COMMAND_STATUS   0x0F
#define BRCM_UART_HCI_RESET          0x0C03
#define BRCM_UART_HCI_DOWNLOAD_MINIDRIVER 0xFC2E
#define BRCM_UART_HCI_UPDATE_BAUDRATE 0xFC18

typedef struct _BRCMBT_PACKET
{
    LIST_ENTRY Link;
    BTHX_HCI_PACKET_TYPE Type;
    ULONG Length;
    UCHAR Data[ANYSIZE_ARRAY];
} BRCMBT_PACKET, *PBRCMBT_PACKET;

typedef struct _BRCM_PIN_LAYOUT BRCM_PIN_LAYOUT;

typedef struct _BRCMBT_DEVICE
{
    WDFDEVICE Device;
    PUCHAR UartRegisters;
    ULONG UartRegisterLength;
    PVOID HhiRegisters;
    ULONG HhiRegisterLength;
    PVOID GpioRegisters;
    ULONG GpioRegisterLength;
    PVOID MuxRegisters;
    ULONG MuxRegisterLength;
    const BRCM_PIN_LAYOUT *Pins;
    ULONG ShutdownPin;
    BOOLEAN ShutdownActiveLow;
    BOOLEAN HasShutdown;
    BOOLEAN HasBluetoothNode;
    BOOLEAN Ready;
    volatile BOOLEAN StopThread;
    PKTHREAD Thread;
    WDFTIMER RxTimer;
    KMUTEX WriteLock;
    KSPIN_LOCK RxLock;
    KEVENT RxEvent;
    LIST_ENTRY RxPackets;
    ULONG RxPacketCount;
    ULONG RxHead;
    ULONG RxCount;
    ULONG RxDropped;
    UCHAR RxRing[4096];
    WDFDEVICE Child;
    WDFQUEUE EventQueue;
    WDFQUEUE AclQueue;
} BRCMBT_DEVICE, *PBRCMBT_DEVICE;

typedef struct _BRCMBT_PDO
{
    PBRCMBT_DEVICE Parent;
} BRCMBT_PDO, *PBRCMBT_PDO;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BRCMBT_DEVICE, BrcmBtGetDevice)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BRCMBT_PDO, BrcmBtGetPdo)

NTSTATUS
BrcmBtCreatePdo(
    _In_ PBRCMBT_DEVICE Dev);

NTSTATUS
BrcmBtInitializeController(
    _In_ PBRCMBT_DEVICE Dev);

NTSTATUS
BrcmBtPrepareHardware(
    _In_ WDFDEVICE Device);

VOID
BrcmBtReleaseHardware(
    _In_ PBRCMBT_DEVICE Dev);

NTSTATUS
BrcmBtSetShutdown(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BOOLEAN Powered);

NTSTATUS
BrcmBtMuxUartPins(
    _In_ PBRCMBT_DEVICE Dev);

NTSTATUS
BrcmBtConfigureUart(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ ULONG BaudRate);

NTSTATUS
BrcmBtUartWrite(
    _In_ PBRCMBT_DEVICE Dev,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length);

NTSTATUS
BrcmBtUartReadByte(
    _In_ PBRCMBT_DEVICE Dev,
    _Out_ PUCHAR Byte,
    _In_ ULONG TimeoutMs);

NTSTATUS
BrcmBtReadHciPacket(
    _In_ PBRCMBT_DEVICE Dev,
    _Out_ PBRCMBT_PACKET *Packet,
    _In_ ULONG TimeoutMs);

NTSTATUS
BrcmBtWriteHciPacket(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BTHX_HCI_PACKET_TYPE Type,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length);

VOID
BrcmBtDeliverPackets(
    _In_ PBRCMBT_DEVICE Dev);

NTSTATUS
BrcmBtQueuePacket(
    _In_ PBRCMBT_DEVICE Dev,
    _In_ BTHX_HCI_PACKET_TYPE Type,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length);

VOID
BrcmBtFlushPackets(
    _In_ PBRCMBT_DEVICE Dev);

VOID
NTAPI
BrcmBtRxTimer(
    _In_ WDFTIMER Timer);
