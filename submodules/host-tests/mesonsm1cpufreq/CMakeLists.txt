# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic CPU frequency driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME mesonsm1cpufreq.board SOURCE t_board.c
    INCLUDES ${LIBERNT_HOST_SOURCE_ROOT}/drivers/processor/mesonsm1cpufreq
    DEFINES UNIT_TEST VONTAR_X3_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
