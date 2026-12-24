# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     CYW43xx Wi-Fi driver host regression tests
# COPYRIGHT:   Copyright 2026 LiberNT

set(CYW43455_SOURCE ${REACTOS_HOST_SOURCE_ROOT}/drivers/network/dd/cyw43455)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/join_select.h SOURCE ${CYW43455_SOURCE}/fwil.c
    FUNCTIONS CywSelectJoinChanspecLocked)
host_c_test(NAME cyw43455.join_band SOURCE t_join_band.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/join_select.h
    INCLUDES ${CYW43455_SOURCE} ${CMAKE_CURRENT_BINARY_DIR} DEFINES NDIS_MINIPORT_DRIVER NDIS620_MINIPORT)
