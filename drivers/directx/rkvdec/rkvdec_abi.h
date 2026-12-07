/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel/user ABI of the \\.\RkVdec device: DMA buffers and one-frame decode submission.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 * The block has no IOMMU in use here, so every address programmed into it is a physical address. The driver therefore
 * owns buffer allocation (physically contiguous, below 4 GiB) and refuses a decode whose address registers do not point
 * into buffers allocated through the same handle.
 */

#ifndef RKVDEC_ABI_H
#define RKVDEC_ABI_H

#ifdef RKVDEC_KERNEL
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif

#define RKVDEC_DEVICE_NAME      L"\\Device\\RkVdec"
#define RKVDEC_DOS_NAME         L"\\DosDevices\\RkVdec"
#define RKVDEC_USER_PATH        "\\\\.\\RkVdec"

/* Register image written to the block starting at offset 0 (rkvdec_regs in Linux): common + h26x. */
#define RKVDEC_REG_DWORDS       (0x1B4 / 4)

/* Byte offsets inside the register image. */
#define RKVDEC_R_ID             0x000
#define RKVDEC_R_INTERRUPT      0x004
#define RKVDEC_R_SYSCTRL        0x008
#define RKVDEC_R_STRM_RLC_BASE  0x010
#define RKVDEC_R_STREAM_LEN     0x014
#define RKVDEC_R_CABACTBL_BASE  0x018
#define RKVDEC_R_DECOUT_BASE    0x01C
#define RKVDEC_R_YUV_VIRSTRIDE  0x024
#define RKVDEC_R_REF0_14_BASE   0x028   /* 15 x { flags[3:0], base_addr[31:4] } */
#define RKVDEC_R_REF0_14_POC    0x064
#define RKVDEC_R_CUR_POC        0x0A0
#define RKVDEC_R_RLCWRITE_BASE  0x0A4
#define RKVDEC_R_PPS_BASE       0x0A8
#define RKVDEC_R_RPS_BASE       0x0AC
#define RKVDEC_R_REF15_BASE     0x0C0
#define RKVDEC_R_ERRORINFO_BASE 0x12C
#define RKVDEC_R_COLMV_CUR_BASE 0x138
#define RKVDEC_R_COLMV_REF_BASE 0x13C   /* 16 regs */
#define RKVDEC_R_SCANLIST_ADDR  0x17C
#define RKVDEC_R_SD_DECOUT_BASE 0x180
#define RKVDEC_R_QOS_CTRL       0x18C

#define RKVDEC_MODE_HEVC        0
#define RKVDEC_MODE_H264        1
#define RKVDEC_MODE_VP9         2

#define RKVDEC_INT_DEC_E            (1UL << 0)
#define RKVDEC_INT_CLKGATE_E        (1UL << 1)
#define RKVDEC_INT_IRQ_DIS          (1UL << 4)
#define RKVDEC_INT_TIMEOUT_E        (1UL << 5)
#define RKVDEC_INT_BUF_EMPTY_E      (1UL << 6)
#define RKVDEC_INT_RDY_STA          (1UL << 12)
#define RKVDEC_INT_ERR_STA          (1UL << 14)
#define RKVDEC_INT_TIMEOUT_STA      (1UL << 15)
#define RKVDEC_INT_BUF_EMPTY_STA    (1UL << 16)

#define FILE_DEVICE_RKVDEC      0x8328
#define IOCTL_RKVDEC_GET_INFO   CTL_CODE(FILE_DEVICE_RKVDEC, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RKVDEC_ALLOC      CTL_CODE(FILE_DEVICE_RKVDEC, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RKVDEC_FREE       CTL_CODE(FILE_DEVICE_RKVDEC, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RKVDEC_SYNC       CTL_CODE(FILE_DEVICE_RKVDEC, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RKVDEC_DECODE     CTL_CODE(FILE_DEVICE_RKVDEC, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RKVDEC_RESET      CTL_CODE(FILE_DEVICE_RKVDEC, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _RKVDEC_INFO
{
    ULONG HwId;                 /* register 0 */
    ULONG Interrupt;            /* register 1 */
    ULONG DecodeCount;
    ULONG ErrorCount;
    ULONG Reserved[4];
} RKVDEC_INFO;

#define RKVDEC_ALLOC_CACHED     0x1     /* cacheable user mapping; use IOCTL_RKVDEC_SYNC around device access */

typedef struct _RKVDEC_ALLOC_IN
{
    ULONG Size;
    ULONG Flags;
} RKVDEC_ALLOC_IN;

typedef struct _RKVDEC_ALLOC_OUT
{
    ULONG Id;
    ULONG Size;                 /* page rounded */
    ULONGLONG PhysicalAddress;
    ULONGLONG UserAddress;
} RKVDEC_ALLOC_OUT;

typedef struct _RKVDEC_FREE_IN
{
    ULONG Id;
} RKVDEC_FREE_IN;

#define RKVDEC_SYNC_TO_DEVICE   1   /* clean: CPU wrote, device will read */
#define RKVDEC_SYNC_FROM_DEVICE 2   /* invalidate: device wrote, CPU will read */

typedef struct _RKVDEC_SYNC_IN
{
    ULONG Id;
    ULONG Offset;
    ULONG Length;               /* 0 = to the end */
    ULONG Direction;
} RKVDEC_SYNC_IN;

typedef struct _RKVDEC_DECODE_IN
{
    ULONG TimeoutMs;            /* 0 = 2000 */
    ULONG NumRegs;              /* dwords of Regs written from offset 0 (at most RKVDEC_REG_DWORDS) */
    ULONG Regs[RKVDEC_REG_DWORDS];
} RKVDEC_DECODE_IN;

typedef struct _RKVDEC_DECODE_OUT
{
    ULONG IntStatus;            /* register 1 as read at completion */
    ULONG ElapsedUs;
    ULONG TimedOut;
    ULONG Reserved;
} RKVDEC_DECODE_OUT;

#endif
