# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     CYW43455 Native 802.11 miniport host regression tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_extract(${CMAKE_CURRENT_BINARY_DIR}/cyw43455_reset_oid.h SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/network/dd/cyw43455/oid.c
    FUNCTIONS CywIndicateDisassociation CywOidResetRequest? CywMiniportOidRequest)
add_executable(cyw43455_reset t_reset.c ${CMAKE_CURRENT_BINARY_DIR}/cyw43455_reset_oid.h)
target_compile_options(cyw43455_reset PRIVATE -std=gnu11 -g -Wall -Wno-unused-function)
target_include_directories(cyw43455_reset PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
add_test(NAME cyw43455.reset COMMAND cyw43455_reset)

set(CYW43455_SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/network/dd/cyw43455)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/join_select.h SOURCE ${CYW43455_SOURCE}/fwil.c
    FUNCTIONS CywSelectJoinChanspecLocked)
host_c_test(NAME cyw43455.join_band SOURCE t_join_band.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/join_select.h
    INCLUDES ${CYW43455_SOURCE} ${CMAKE_CURRENT_BINARY_DIR} DEFINES NDIS_MINIPORT_DRIVER NDIS620_MINIPORT)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/sdio_retry.h SOURCE ${CYW43455_SOURCE}/sdio.c FUNCTIONS CywSdioControlTransfer)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/rx_fail.h SOURCE ${CYW43455_SOURCE}/fwil.c FUNCTIONS CywRxFail)
host_c_test(NAME cyw43455.sdio_recovery SOURCE t_sdio_recovery.c
    SOURCES ${CMAKE_CURRENT_BINARY_DIR}/sdio_retry.h ${CMAKE_CURRENT_BINARY_DIR}/rx_fail.h
    INCLUDES ${CYW43455_SOURCE} ${CMAKE_CURRENT_BINARY_DIR} DEFINES NDIS_MINIPORT_DRIVER NDIS620_MINIPORT)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/board_nvram.h SOURCE ${CYW43455_SOURCE}/chip.c FUNCTIONS CywBcm4339NvramPath)
host_c_test(NAME cyw43455.board_nvram SOURCE t_board_nvram.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/board_nvram.h
    INCLUDES ${CYW43455_SOURCE} ${CMAKE_CURRENT_BINARY_DIR}
    DEFINES NDIS_MINIPORT_DRIVER NDIS620_MINIPORT
            VONTAR_X3_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${REACTOS_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")
host_extract(${CMAKE_CURRENT_BINARY_DIR}/sdio_reload.h SOURCE ${CYW43455_SOURCE}/chip.c FUNCTIONS CywNoteScanEndLocked CywSdioChipSilent CywSdioRecover)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/scan_end.h SOURCE ${CYW43455_SOURCE}/oid.c FUNCTIONS CywIndicateScanCompleteInternal)
host_c_test(NAME cyw43455.sdio_reload SOURCE t_sdio_reload.c
    SOURCES ${CMAKE_CURRENT_BINARY_DIR}/sdio_reload.h ${CMAKE_CURRENT_BINARY_DIR}/scan_end.h
    INCLUDES ${CYW43455_SOURCE} ${CMAKE_CURRENT_BINARY_DIR} DEFINES NDIS_MINIPORT_DRIVER NDIS620_MINIPORT)
