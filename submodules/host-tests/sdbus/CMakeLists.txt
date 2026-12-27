# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     SD bus driver host regression tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME sdbus.meson_card_interrupt SOURCE t_meson_card_interrupt.c COMPONENT sdbus)
host_c_test(NAME sdbus.meson_led SOURCE t_meson_led.c COMPONENT sdbus)
host_c_test(NAME sdbus.meson_platform SOURCE t_meson_platform.c COMPONENT sdbus
    DEFINES VONTAR_X3_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
