/*
 * PROJECT:     LiberNT Mali-G31 driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Mali Bifrost register layout (GPU control, job manager, MMU)
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#define MALI_GPU_ID                     0x000
#define MALI_GPU_L2_FEATURES            0x004
#define MALI_GPU_CORE_FEATURES          0x008
#define MALI_GPU_TILER_FEATURES         0x00C
#define MALI_GPU_MEM_FEATURES           0x010
#define MALI_GPU_MMU_FEATURES           0x014
#define MALI_GPU_AS_PRESENT             0x018
#define MALI_GPU_JS_PRESENT             0x01C
#define MALI_GPU_INT_RAWSTAT            0x020
#define MALI_GPU_INT_CLEAR              0x024
#define MALI_GPU_INT_MASK               0x028
#define MALI_GPU_INT_STAT               0x02C
#define MALI_GPU_CMD                    0x030
#define MALI_GPU_LATEST_FLUSH_ID        0x038
#define MALI_GPU_PERFCNT_BASE_LO        0x060
#define MALI_GPU_PERFCNT_BASE_HI        0x064
#define MALI_GPU_PERFCNT_CFG            0x068
#define MALI_GPU_PRFCNT_JM_EN           0x06C
#define MALI_GPU_PRFCNT_SHADER_EN       0x070
#define MALI_GPU_PRFCNT_TILER_EN        0x074
#define MALI_GPU_PRFCNT_MMU_L2_EN       0x07C
#define MALI_GPU_FAULT_STATUS           0x03C
#define MALI_GPU_FAULT_ADDRESS_LO       0x040
#define MALI_GPU_FAULT_ADDRESS_HI       0x044
#define MALI_GPU_AFBC_FEATURES          0x04C
#define MALI_GPU_THREAD_MAX_THREADS     0x0A0
#define MALI_GPU_THREAD_MAX_WORKGROUP   0x0A4
#define MALI_GPU_THREAD_MAX_BARRIER     0x0A8
#define MALI_GPU_THREAD_FEATURES        0x0AC
#define MALI_GPU_TEXTURE_FEATURES(n)    (0x0B0 + ((n) * 4))
#define MALI_GPU_SHADER_PRESENT_LO      0x100
#define MALI_GPU_TILER_PRESENT_LO       0x110
#define MALI_GPU_L2_PRESENT_LO          0x120
#define MALI_SHADER_READY_LO            0x140
#define MALI_TILER_READY_LO             0x150
#define MALI_L2_READY_LO                0x160
#define MALI_SHADER_PWRON_LO            0x180
#define MALI_TILER_PWRON_LO             0x190
#define MALI_L2_PWRON_LO                0x1A0
#define MALI_SHADER_PWROFF_LO           0x1C0
#define MALI_TILER_PWROFF_LO            0x1D0
#define MALI_L2_PWROFF_LO               0x1E0
#define MALI_SHADER_PWRTRANS_LO         0x200
#define MALI_TILER_PWRTRANS_LO          0x210
#define MALI_L2_PWRTRANS_LO             0x220

#define MALI_GPU_IRQ_FAULT              (1UL << 0)
#define MALI_GPU_IRQ_MULTIPLE_FAULT     (1UL << 7)
#define MALI_GPU_IRQ_RESET_COMPLETED    (1UL << 8)
#define MALI_GPU_IRQ_POWER_CHANGED      (1UL << 9)
#define MALI_GPU_IRQ_POWER_CHANGED_ALL  (1UL << 10)
#define MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE (1UL << 16)
#define MALI_GPU_IRQ_CLEAN_CACHES_DONE  (1UL << 17)
#define MALI_GPU_IRQ_ALL \
    (MALI_GPU_IRQ_FAULT | MALI_GPU_IRQ_MULTIPLE_FAULT | MALI_GPU_IRQ_RESET_COMPLETED | \
     MALI_GPU_IRQ_POWER_CHANGED | MALI_GPU_IRQ_POWER_CHANGED_ALL | MALI_GPU_IRQ_PERFCNT_SAMPLE_DONE | \
     MALI_GPU_IRQ_CLEAN_CACHES_DONE)

#define MALI_GPU_CMD_SOFT_RESET         0x01
#define MALI_GPU_CMD_PERFCNT_SAMPLE     0x04
#define MALI_GPU_CMD_CLEAN_CACHES       0x07
#define MALI_GPU_CMD_CLEAN_INV_CACHES   0x08

#define MALI_PERFCNT_CFG_MODE_OFF       0UL
#define MALI_PERFCNT_CFG_MODE_MANUAL    1UL
#define MALI_PERFCNT_CFG_AS(as)         ((ULONG)(as) << 4)
#define MALI_PERFCNT_CFG_SETSEL(set)    ((ULONG)(set) << 8)
#define MALI_PERFCNT_ENABLE_ALL         0xFFFFFFFFUL

#define MALI_JOB_INT_RAWSTAT            0x1000
#define MALI_JOB_INT_CLEAR              0x1004
#define MALI_JOB_INT_MASK               0x1008
#define MALI_JOB_INT_STAT               0x100C
#define MALI_JOB_INT_DONE(j)            (1UL << (j))
#define MALI_JOB_INT_ERR(j)             (1UL << ((j) + 16))
#define MALI_JOB_INT_SLOT_MASK(j)       (0x10001UL << (j))

#define MALI_JS_BASE                    0x1800
#define MALI_JS_STRIDE                  0x80
#define MALI_JS_REG(n, off)             (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + (off))
#define MALI_JS_HEAD_LO                 0x00
#define MALI_JS_TAIL_LO                 0x08
#define MALI_JS_COMMAND                 0x20
#define MALI_JS_STATUS                  0x24
#define MALI_JS_HEAD_NEXT_LO            0x40
#define MALI_JS_HEAD_NEXT_HI            0x44
#define MALI_JS_AFFINITY_NEXT_LO        0x50
#define MALI_JS_AFFINITY_NEXT_HI        0x54
#define MALI_JS_CONFIG_NEXT             0x58
#define MALI_JS_COMMAND_NEXT            0x60
#define MALI_JS_FLUSH_ID_NEXT           0x70
#define MALI_JS_COMMAND_START           0x01
#define MALI_JS_COMMAND_SOFT_STOP       0x02
#define MALI_JS_COMMAND_HARD_STOP       0x03
#define MALI_JS_CONFIG_START_MMU        (1UL << 10)
#define MALI_JS_CONFIG_END_FLUSH_CLEAN_INV (3UL << 12)
#define MALI_JS_CONFIG_START_FLUSH_CLEAN_INV (3UL << 8)
#define MALI_JS_CONFIG_AS(as)           ((as) & 0xF)
#define MALI_JS_CONFIG_THREAD_PRI(n)    ((ULONG)(n) << 16)
#define MALI_JS_COUNT_MAX               3

#define MALI_MMU_INT_RAWSTAT            0x2000
#define MALI_MMU_INT_CLEAR              0x2004
#define MALI_MMU_INT_MASK               0x2008
#define MALI_MMU_INT_STAT               0x200C
#define MALI_MMU_BASE                   0x2400
#define MALI_MMU_AS(as)                 (MALI_MMU_BASE + ((as) << 6))
#define MALI_AS_TRANSTAB_LO(as)         (MALI_MMU_AS(as) + 0x00)
#define MALI_AS_TRANSTAB_HI(as)         (MALI_MMU_AS(as) + 0x04)
#define MALI_AS_MEMATTR_LO(as)          (MALI_MMU_AS(as) + 0x08)
#define MALI_AS_MEMATTR_HI(as)          (MALI_MMU_AS(as) + 0x0C)
#define MALI_AS_LOCKADDR_LO(as)         (MALI_MMU_AS(as) + 0x10)
#define MALI_AS_LOCKADDR_HI(as)         (MALI_MMU_AS(as) + 0x14)
#define MALI_AS_COMMAND(as)             (MALI_MMU_AS(as) + 0x18)
#define MALI_AS_FAULTSTATUS(as)         (MALI_MMU_AS(as) + 0x1C)
#define MALI_AS_FAULTADDRESS_LO(as)     (MALI_MMU_AS(as) + 0x20)
#define MALI_AS_FAULTADDRESS_HI(as)     (MALI_MMU_AS(as) + 0x24)
#define MALI_AS_STATUS(as)              (MALI_MMU_AS(as) + 0x28)
#define MALI_AS_TRANSCFG_LO(as)         (MALI_MMU_AS(as) + 0x30)
#define MALI_AS_TRANSCFG_HI(as)         (MALI_MMU_AS(as) + 0x34)
#define MALI_AS_COUNT_MAX               16

#define MALI_AS_COMMAND_NOP             0x00
#define MALI_AS_COMMAND_UPDATE          0x01
#define MALI_AS_COMMAND_LOCK            0x02
#define MALI_AS_COMMAND_UNLOCK          0x03
#define MALI_AS_COMMAND_FLUSH_PT        0x04
#define MALI_AS_COMMAND_FLUSH_MEM       0x05
#define MALI_AS_STATUS_ACTIVE           0x01

#define MALI_AS_TRANSCFG_ADRMODE_UNMAPPED   (1UL << 0)
#define MALI_AS_TRANSCFG_ADRMODE_AARCH64_4K (6UL << 0)
#define MALI_AS_TRANSCFG_INA_BITS(x)        ((ULONG)(x) << 6)
#define MALI_AS_TRANSCFG_OUTA_BITS(x)       ((ULONG)(x) << 14)
#define MALI_AS_TRANSCFG_PTW_MEMATTR_NC     (1UL << 24)
#define MALI_AS_TRANSCFG_PTW_MEMATTR_WB     (2UL << 24)
#define MALI_AS_TRANSCFG_PTW_SH_OS          (2UL << 28)
#define MALI_AS_TRANSCFG_PTW_SH_IS          (3UL << 28)
#define MALI_AS_TRANSCFG_PTW_RA             (1UL << 30)
#define MALI_AS_MEMATTR_NONCACHEABLE    0x4CULL
#define MALI_AS_MEMATTR_WRITEBACK_IMPL  0x88ULL
#define MALI_ATTR_INDEX_NONCACHEABLE    0
#define MALI_ATTR_INDEX_WRITEBACK       1
#define MALI_AS_LOCK_REGION_MIN_WIDTH   15
#define MALI_AS_LOCK_REGION_ALL         63ULL
#define MALI_AS_TRANSTAB_ADDR_MASK      0xFFFFFFFFFFFFFFF0ULL

#define MALI_JS_HEAD_HI                 0x04
#define MALI_JS_TAIL_HI                 0x0C

#define MALI_PTE_TYPE_TABLE             3ULL
#define MALI_PTE_TYPE_PAGE              3ULL
#define MALI_PTE_AP_UNPRIV              (1ULL << 6)
#define MALI_PTE_AP_RDONLY              (1ULL << 7)
#define MALI_PTE_ATTRIDX(n)             ((ULONGLONG)(n) << 2)
#define MALI_PTE_SH_OS                  (2ULL << 8)
#define MALI_PTE_SH_IS                  (3ULL << 8)
#define MALI_PTE_AF                     (1ULL << 10)
#define MALI_PTE_NG                     (1ULL << 11)
#define MALI_PTE_XN                     (3ULL << 53)
#define MALI_PTE_ADDRESS_MASK           0x0000FFFFFFFFF000ULL

#define MALI_MMU_INT_PAGE_FAULT(as)     (1UL << (as))
#define MALI_MMU_INT_BUS_FAULT(as)      (1UL << ((as) + 16))

#define MALI_SOC_HHI_BASE               0xFF63C000ULL
#define MALI_SOC_HHI_LENGTH             0x400
#define MALI_SOC_HHI_MALI_CLK_CNTL      0x1B0
#define MALI_SOC_CLK_MUX_SELECT         (1UL << 31)
#define MALI_SOC_CLK_SEL_MASK           0x7
#define MALI_SOC_CLK_DIV_MASK           0x7F
#define MALI_SOC_CLK0_SEL_SHIFT         9
#define MALI_SOC_CLK0_DIV_SHIFT         0
#define MALI_SOC_CLK0_GATE              (1UL << 8)
#define MALI_SOC_CLK1_SEL_SHIFT         25
#define MALI_SOC_CLK1_DIV_SHIFT         16
#define MALI_SOC_CLK1_GATE              (1UL << 24)
#define MALI_SOC_CLK_PARENT_FCLK_DIV2P5 3
#define MALI_SOC_CLK_PARENT_FCLK_DIV3   4
#define MALI_SOC_CLK_PARENT_FCLK_DIV4   5
#define MALI_SOC_CLK_PARENT_FCLK_DIV5   6
#define MALI_SOC_CLK_PARENT_FCLK_DIV7   7
#define MALI_SOC_HHI_FIX_PLL_CNTL1      0x2A4
#define MALI_SOC_FCLK_DIV2P5_GATE       (1UL << 25)
#define MALI_SOC_FCLK_DIV3_GATE         (1UL << 20)
#define MALI_SOC_FCLK_DIV4_GATE         (1UL << 21)
#define MALI_SOC_FCLK_DIV5_GATE         (1UL << 22)
#define MALI_SOC_FCLK_DIV7_GATE         (1UL << 23)

#define MALI_SOC_AO_BASE                0xFF800000ULL
#define MALI_SOC_AO_LENGTH              0x400
#define MALI_SOC_AO_PWR_SLEEP0          0x0E8
#define MALI_SOC_AO_PWR_ISO0            0x0EC
#define MALI_SOC_AO_GPU_BIT             (1UL << 18)
#define MALI_SOC_HHI_MEM_PD_REG0        0x100
#define MALI_SOC_GPU_MEM_PD_MASK        (0xFUL << 26)
#define MALI_SOC_RESET_BASE             0xFFD01000ULL
#define MALI_SOC_RESET_LENGTH           0x100
#define MALI_SOC_RESET_LEVEL0           0x80
#define MALI_SOC_RESET_LEVEL2           0x88
#define MALI_SOC_RESET0_BIT             (1UL << 20)
#define MALI_SOC_RESET2_BIT             (1UL << 14)

/* Amlogic SC2: one window covers the clock, reset and PLL blocks */
#define MALI_SC2_BASE                   0xFE000000ULL
#define MALI_SC2_LENGTH                 0x8300
#define MALI_SC2_CLOCK_GATES0           0x0044
#define MALI_SC2_GPU_CLOCK_GATE         (1UL << 6)
#define MALI_SC2_MALI_CLK_CTRL          0x015C
#define MALI_SC2_RESET1_LEVEL           0x2044
#define MALI_SC2_RESET1_MASK            0x2084
#define MALI_SC2_RESET1_GPU_APB         (1UL << 1)
#define MALI_SC2_RESET1_GPU             (1UL << 2)
#define MALI_SC2_FIXPLL_CTRL1           0x8044

#define MALI_GPU_PWR_KEY                0x050
#define MALI_GPU_PWR_KEY_UNLOCK         0x2968A819
#define MALI_GPU_PWR_OVERRIDE1          0x058
#define MALI_GPU_PWR_OVERRIDE1_AMLOGIC  (0xFFFUL | (0x20UL << 16))
