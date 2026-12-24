/*
 * PROJECT:     LiberNT Amlogic SM1 video decoder
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Register offsets of the SM1 DOS, stream parser, power, clock and canvas blocks (source: Linux meson drivers)
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#define DOS_MBOX1_CLEAR             0x01d4
#define DOS_MBOX1_MASK              0x01d8
#define DOS_MPSR                    0x0c04
#define DOS_CPSR                    0x0c84
#define DOS_IMEM_DMA_CTRL           0x0d00
#define DOS_IMEM_DMA_ADDRESS        0x0d04
#define DOS_IMEM_DMA_COUNT          0x0d08
#define DOS_VDEC_GCLK_EN            0x260c
#define DOS_PIC_DC_CTRL             0x2638
#define DOS_ANC0_CANVAS             0x2640
#define DOS_PIC_DC_THRESH           0x26e0
#define DOS_SCRATCH(Index)          (0x2700 + (Index) * 4)
#define DOS_POWER_CTL_VLD           0x3020
#define DOS_FIFO_START              0x3100
#define DOS_FIFO_CURRENT            0x3104
#define DOS_FIFO_END                0x3108
#define DOS_FIFO_CONTROL            0x3110
#define DOS_FIFO_WRITE              0x3114
#define DOS_FIFO_LEVEL              0x311c
#define DOS_FIFO_BUFFER_CONTROL     0x3120
#define DOS_FIFO_WRAP_COUNT         0x3144
#define DOS_SW_RESET0               0xfc00
#define DOS_GCLK_EN0                0xfc04
#define DOS_GEN_CTRL0               0xfc08
#define DOS_MEM_PD_VDEC             0xfcc0
#define DOS_MCRCC_STALL_CTRL        0xfd00
#define DOS_LENGTH                  0x10000

#define DMA_CTRL_BUSY               0x8000UL
#define DMA_CTRL_LOAD_MICROCODE     (DMA_CTRL_BUSY | (7UL << 16))
#define PIC_DC_CTRL_RESET           (1UL << 31)
#define PIC_DC_CTRL_NV12            (1UL << 17)
#define FIFO_CONTROL_RUN            ((0x11UL << 16) | (1UL << 10) | (1UL << 2) | (1UL << 1))
#define FIFO_BUFFER_MANUAL          (1UL << 1)
#define SW_RESET0_VLD               (1UL << 4)
#define SW_RESET0_CPU               ((1UL << 12) | (1UL << 11))

#define PARSER_CONTROL              0x00
#define PARSER_FETCH_ADDRESS        0x04
#define PARSER_FETCH_COMMAND        0x08
#define PARSER_CONFIG               0x14
#define PARSER_FIFO_WRITE           0x18
#define PARSER_FIFO_READ            0x1c
#define PARSER_SEARCH_PATTERN       0x24
#define PARSER_SEARCH_MASK          0x28
#define PARSER_INT_ENABLE           0x2c
#define PARSER_INT_STATUS           0x30
#define PARSER_ES_CONTROL           0x5c
#define PARSER_VIDEO_START          0x80
#define PARSER_VIDEO_END            0x84
#define PARSER_VIDEO_WRITE          0x88
#define PARSER_VIDEO_HOLE           0x90
#define PARSER_LENGTH               0x94

#define PARSER_CONTROL_START        (1UL << 0)
#define PARSER_CONTROL_SEARCH       (1UL << 1)
#define PARSER_CONTROL_ES_WRITE     (1UL << 5)
#define PARSER_CONTROL_SIZE_SHIFT   8
#define PARSER_FETCH_ENDIAN         (7UL << 27)
#define PARSER_CONFIG_BASE          ((10UL << 16) | (1UL << 12) | 16UL)
#define PARSER_CONFIG_WIDTH24       (2UL << 10)
#define PARSER_INT_CODE_FOUND       (1UL << 0)
#define PARSER_INT_HOST_ENABLE      (1UL << 8)

#define AO_POWER_SLEEP0             0xe8
#define AO_POWER_ISO0               0xec
#define AO_POWER_VDEC               (1UL << 1)

#define HHI_GCLK_MPEG0              0x140
#define HHI_GCLK_MPEG1              0x144
#define HHI_VDEC_CLOCK              0x1e0
#define HHI_GCLK_DOS                (1UL << 1)
#define HHI_GCLK_PARSER             (1UL << 25)
#define HHI_VDEC_CLOCK_MASK         0xfffUL
#define HHI_VDEC_CLOCK_FCLK_DIV3    (1UL << 9)
#define HHI_VDEC_CLOCK_ENABLE       (1UL << 8)

#define CANVAS_DATA_LOW             0x00
#define CANVAS_DATA_HIGH            0x04
#define CANVAS_ADDRESS              0x08
#define CANVAS_WRITE_ENABLE         (1UL << 9)
#define CANVAS_ENDIAN_SWAP64        (7UL << 26)

#define H264_COMMAND_MASK           0xffUL
#define H264_COMMAND_NEW_SEQUENCE   1
#define H264_COMMAND_FRAMES         2
#define H264_COMMAND_FATAL          6
#define H264_COMMAND_BAD_WIDTH      7
#define H264_COMMAND_BAD_HEIGHT     8
#define H264_SEI_READY              (1UL << 15)
#define H264_FRAME_DAMAGED          (1UL << 9)
#define H264_WORKSPACE_BIAS         0x1000000UL
#define H264_PIC_DC_THRESHOLD       0x404038aaUL
#define H264_MV_BYTES_PER_MB        96
#define H264_EXTRA_BUFFERS          5

enum
{
    Scratch0, Scratch1, Scratch2, Scratch3, Scratch4, Scratch5, Scratch6, Scratch7, Scratch8, Scratch9,
    ScratchA, ScratchB, ScratchC, ScratchD, ScratchE, ScratchF, ScratchG, ScratchH, ScratchI, ScratchJ
};
