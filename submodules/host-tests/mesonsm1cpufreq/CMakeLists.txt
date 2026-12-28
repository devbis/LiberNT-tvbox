# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic CPU frequency driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME mesonsm1cpufreq.board SOURCE t_board.c
    INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/drivers/processor/mesonsm1cpufreq)
