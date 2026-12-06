/*
 * PROJECT:     LiberNT Mali-450 WDDM miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali-450 (Utgard) register offsets and bits, written from studied public descriptions
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

/* TODO: INFO_NEEDED: every value below is unverified on hardware. */

#define M450_MAX_PP                 4UL

#define M450_GP_BASE                0x0000UL
#define M450_GPMMU_BASE             0x3000UL
#define M450_L2_BASE                0x10000UL

#define M450_PP_BASE(n)             (((n) < 4) ? (0x8000UL + (n) * 0x2000UL) : (0x28000UL + ((n) - 4) * 0x2000UL))
#define M450_PPMMU_BASE(n)          (((n) < 4) ? (0x4000UL + (n) * 0x1000UL) : (0x1C000UL + ((n) - 4) * 0x1000UL))

#define M450_L2_SIZE                0x04UL
#define M450_L2_STATUS              0x08UL
#define M450_L2_COMMAND             0x10UL
#define M450_L2_MAX_READS           0x18UL
#define M450_L2_ENABLE              0x1CUL
#define M450_L2_STATUS_BUSY         0x1UL
#define M450_L2_COMMAND_CLEAR_ALL   0x1UL
#define M450_L2_ENABLE_ACCESS       0x1UL
#define M450_L2_ENABLE_READ_ALLOC   0x2UL
#define M450_L2_MAX_READS_DEFAULT   0x1CUL

#define M450_GP_FRAME_REG_COUNT     6UL
#define M450_GP_CMD                 0x20UL
#define M450_GP_INT_RAWSTAT         0x24UL
#define M450_GP_INT_CLEAR           0x28UL
#define M450_GP_INT_MASK            0x2CUL
#define M450_GP_INT_STAT            0x30UL
#define M450_GP_STATUS              0x68UL
#define M450_GP_VERSION             0x6CUL
#define M450_GP_SCRATCH             0x54UL
#define M450_GP_PERF_CNT0_LIMIT    0x84UL

#define M450_GP_CMD_START_VS        0x001UL
#define M450_GP_CMD_START_PLBU      0x002UL
#define M450_GP_CMD_UPDATE_PLBU     0x010UL
#define M450_GP_CMD_RESET           0x020UL
#define M450_GP_CMD_STOP_BUS        0x200UL
#define M450_GP_CMD_SOFT_RESET      0x400UL

#define M450_GP_INT_VS_END          (1UL << 0)
#define M450_GP_INT_PLBU_END        (1UL << 1)
#define M450_GP_INT_OUT_OF_MEM      (1UL << 2)
#define M450_GP_INT_FORCE_HANG      (1UL << 6)
#define M450_GP_INT_WRITE_BOUND     (1UL << 9)
#define M450_GP_INT_SYNC_ERR        (1UL << 10)
#define M450_GP_INT_AXI_ERR         (1UL << 11)
#define M450_GP_INT_AXI_STOPPED     (1UL << 12)
#define M450_GP_INT_VS_INVALID      (1UL << 13)
#define M450_GP_INT_PLB_INVALID     (1UL << 14)
#define M450_GP_INT_RESET_DONE      (1UL << 19)
#define M450_GP_INT_SEM_UNDERFLOW   (1UL << 20)
#define M450_GP_INT_SEM_OVERFLOW    (1UL << 21)
#define M450_GP_INT_PTR_OOB         (1UL << 22)
#define M450_GP_INT_ERROR_MASK      (M450_GP_INT_OUT_OF_MEM | M450_GP_INT_FORCE_HANG | M450_GP_INT_WRITE_BOUND | \
                                     M450_GP_INT_SYNC_ERR | M450_GP_INT_AXI_ERR | M450_GP_INT_VS_INVALID | \
                                     M450_GP_INT_PLB_INVALID | M450_GP_INT_SEM_UNDERFLOW | \
                                     M450_GP_INT_SEM_OVERFLOW | M450_GP_INT_PTR_OOB)
#define M450_GP_INT_USED_MASK       (M450_GP_INT_VS_END | M450_GP_INT_PLBU_END | M450_GP_INT_ERROR_MASK)
#define M450_GP_STATUS_VS_ACTIVE    0x2UL
#define M450_GP_STATUS_BUS_STOPPED  0x4UL
#define M450_GP_STATUS_PLBU_ACTIVE  0x8UL
#define M450_GP_VERSION_450         0xD07UL

#define M450_PP_FRAME_REG_COUNT     23UL
#define M450_PP_WB_COUNT            3UL
#define M450_PP_WB_REG_COUNT        12UL
#define M450_PP_FRAME_OFFSET        0x0000UL
#define M450_PP_STACK               0x0030UL
#define M450_PP_WB(n)               (0x0100UL * ((n) + 1))
#define M450_PP_VERSION             0x1000UL
#define M450_PP_STATUS              0x1008UL
#define M450_PP_CTRL                0x100CUL
#define M450_PP_INT_RAWSTAT         0x1020UL
#define M450_PP_INT_CLEAR           0x1024UL
#define M450_PP_INT_MASK            0x1028UL
#define M450_PP_INT_STAT            0x102CUL
#define M450_PP_SCRATCH             0x1088UL
#define M450_PP_PERF_CNT0_LIMIT     0x1084UL

#define M450_PP_STATUS_RENDERING    0x01UL
#define M450_PP_STATUS_BUS_STOPPED  0x10UL
#define M450_PP_CTRL_STOP_BUS       0x01UL
#define M450_PP_CTRL_FLUSH_CACHES   0x08UL
#define M450_PP_CTRL_FORCE_RESET    0x20UL
#define M450_PP_CTRL_START          0x40UL
#define M450_PP_CTRL_SOFT_RESET     0x80UL

#define M450_PP_INT_END_OF_FRAME    (1UL << 0)
#define M450_PP_INT_FORCE_HANG      (1UL << 3)
#define M450_PP_INT_BUS_ERROR       (1UL << 4)
#define M450_PP_INT_WRITE_BOUND     (1UL << 8)
#define M450_PP_INT_INVALID_PLIST   (1UL << 9)
#define M450_PP_INT_CALL_STACK_UF   (1UL << 10)
#define M450_PP_INT_CALL_STACK_OF   (1UL << 11)
#define M450_PP_INT_RESET_DONE      (1UL << 12)
#define M450_HARD_RESET_MAGIC       0xC0FFEEUL
#define M450_PP_INT_ERROR_MASK      (M450_PP_INT_FORCE_HANG | M450_PP_INT_BUS_ERROR | M450_PP_INT_WRITE_BOUND | \
                                     M450_PP_INT_INVALID_PLIST | M450_PP_INT_CALL_STACK_UF | \
                                     M450_PP_INT_CALL_STACK_OF)
#define M450_PP_INT_USED_MASK       (M450_PP_INT_END_OF_FRAME | M450_PP_INT_ERROR_MASK)
#define M450_PP_VERSION_450         0xCF07UL

#define M450_MMU_DTE_ADDR           0x00UL
#define M450_MMU_STATUS             0x04UL
#define M450_MMU_COMMAND            0x08UL
#define M450_MMU_PAGE_FAULT_ADDR    0x0CUL
#define M450_MMU_INT_RAWSTAT        0x14UL
#define M450_MMU_INT_CLEAR          0x18UL
#define M450_MMU_INT_MASK           0x1CUL
#define M450_MMU_INT_STATUS         0x20UL
#define M450_MMU_STATUS_PAGING      0x1UL
#define M450_MMU_STATUS_STALLED     0x4UL
#define M450_MMU_CMD_ENABLE_PAGING  0UL
#define M450_MMU_CMD_ENABLE_STALL   2UL
#define M450_MMU_CMD_DISABLE_STALL  3UL
#define M450_MMU_CMD_ZAP_CACHE      4UL
#define M450_MMU_CMD_FAULT_DONE     5UL
#define M450_MMU_CMD_HARD_RESET     6UL
#define M450_MMU_INT_PAGE_FAULT     0x1UL
#define M450_MMU_INT_READ_BUS_ERROR 0x2UL
#define M450_MMU_INT_USED_MASK      (M450_MMU_INT_PAGE_FAULT | M450_MMU_INT_READ_BUS_ERROR)
#define M450_MMU_DTE_PROBE          0xCAFEBABEUL
#define M450_MMU_DTE_PROBE_READ     0xCAFEB000UL

#define M450_PTE_PRESENT            0x1ULL
#define M450_PTE_READ               0x2ULL
#define M450_PTE_WRITE              0x4ULL
#define M450_PTE_ADDRESS_MASK       0xFFFFF000ULL

/* TODO: INFO_NEEDED: RK3328 CRU/clock/reset layout from Linux clk-rk3328 and rk3328 reset ids; unverified. */
#define M450_SOC_CRU_BASE           0xFF440000ULL
#define M450_SOC_CRU_LENGTH         0x1000UL
#define M450_SOC_CLKGATE_PRE        0x218UL
#define M450_SOC_CLKGATE_PRE_BIT    (1UL << 6)
#define M450_SOC_CLKGATE_GPU        0x238UL
#define M450_SOC_CLKGATE_GPU_BITS   0x3UL
#define M450_SOC_SOFTRST            0x318UL
#define M450_SOC_SOFTRST_GPU_A      (1UL << 6)

/* RK3328 VOP registers used to flip the scanout buffer (see rk3328display for the full mode setup). */
#define M450_VOP_BASE               0xFF370000ULL
#define M450_VOP_LENGTH             0x1000UL
#define M450_VOP_CFG_DONE           0x000UL
#define M450_VOP_WIN0_CTRL0         0x100UL
#define M450_VOP_WIN0_VIR           0x10CUL
#define M450_VOP_WIN0_MST           0x110UL
#define M450_VOP_WIN0_ACT           0x118UL
#define M450_VOP_WIN0_EN            0x1UL
#define M450_VOP_WIN0_DSP_ST        0x120UL
/* WIN1 repeats the WIN0 register block 0x100 higher. */
#define M450_VOP_WIN1_CTRL0         0x200UL
#define M450_VOP_WIN1_VIR           0x20CUL
#define M450_VOP_WIN1_MST           0x210UL
#define M450_VOP_WIN1_ACT           0x218UL
#define M450_VOP_WIN1_DSP_INFO      0x21CUL
#define M450_VOP_WIN1_DSP_ST        0x220UL
#define M450_VOP_WIN1_SRC_ALPHA     0x230UL
#define M450_VOP_WIN1_CTRL2         0x23CUL   /* channel: (n + 1) << 4 | n, win0 uses 1 (0x21), win1 needs 3 (0x43) */
