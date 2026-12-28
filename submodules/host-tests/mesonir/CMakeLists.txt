# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic infrared receiver driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME mesonir.nec_decoder SOURCE t_nec_decoder.c INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/drivers/input/mesonir)
host_c_test(NAME mesonir.board SOURCE t_board.c INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/drivers/input/mesonir
    DEFINES UNIT_TEST VONTAR_X3_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
host_c_test(NAME mesonrng.read SOURCE t_rng.c INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/drivers/crypto/mesonrng)
