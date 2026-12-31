# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic SC2 (S905X4) support library and USB host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_c_test(NAME mesonsc2.usb SOURCE t_sc2_usb.c
    INCLUDES ${LIBERNT_HOST_SOURCE_ROOT}/drivers/usb/arm64dwc3
    DEFINES VONTAR_X4_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
