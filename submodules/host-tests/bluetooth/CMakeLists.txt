# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Bluetooth driver host regression tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME bluetooth.a2dp_shutdown_events SOURCE t_a2dp_shutdown_events.c COMPONENT btha2dp)
host_c_test(NAME bluetooth.vbthhci_d0exit_ready SOURCE t_vbthhci_d0exit_ready.c COMPONENT vbthhci)
host_c_test(NAME bluetooth.brcm_board SOURCE t_brcm_board.c
    INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/wdf/kmdf/1.33
    DEFINES UNIT_TEST VONTAR_X3_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
