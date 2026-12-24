# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic memory temperature sensor driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME mesonddrthermal.tsensor SOURCE t_tsensor.c INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/drivers/base/mesonddrthermal)
