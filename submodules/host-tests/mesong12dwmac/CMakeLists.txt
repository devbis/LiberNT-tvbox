# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic DWMAC Ethernet driver tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_extract(${CMAKE_CURRENT_BINARY_DIR}/dwmac_board.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/network/dd/mesong12dwmac/mesong12dwmac.c
    BLOCKS "static const MESON_GPIOZ_LAYOUT MesonGpiozLayouts" "};"
    FUNCTIONS MesonGmacIsValidMacAddress MesonGmacMapPhysical MesonGmacReadEfuseMac MesonGmacMakeMacFromChipId MesonGmacMapPhyReset
              MesonGmacReadFdtMac MesonGmacReadConfiguration MesonGmacDelayMicroseconds MesonGmacResetPhy
              MesonGmacMuxEthernetPins MesonGmacPowerOn MesonGmacInitializeHardware)
host_c_test(NAME mesong12dwmac.board SOURCE t_board.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/dwmac_board.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR}
    DEFINES UNIT_TEST VONTAR_X3_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
