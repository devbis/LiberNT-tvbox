# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic display driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_extract(${CMAKE_CURRENT_BINARY_DIR}/phy_switch.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/hdmi_meson.c FUNCTIONS HdmiPhyReset HdmiPhySwitch)
host_c_test(NAME mesonsm1vpu.hdmi_signal SOURCE t_hdmi_signal.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/phy_switch.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR})

host_extract(${CMAKE_CURRENT_BINARY_DIR}/canvas_registers.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/platform_meson.c
    BLOCKS "#define MSM1_CANVAS_DATA_LOW" "#define MSM1_CANVAS_WRITE_ENABLE")
host_extract(${CMAKE_CURRENT_BINARY_DIR}/canvas_read.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/platform_meson.c FUNCTIONS Msm1ReadCanvas)
host_c_test(NAME mesonsm1vpu.canvas SOURCE t_canvas.c
    SOURCES ${CMAKE_CURRENT_BINARY_DIR}/canvas_registers.h ${CMAKE_CURRENT_BINARY_DIR}/canvas_read.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR})

host_c_test(NAME mesonsm1vpu.board SOURCE t_board.c
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/stub ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu
    DEFINES UNIT_TEST VONTAR_X3_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")

host_extract(${CMAKE_CURRENT_BINARY_DIR}/hotplug_thread.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/platform_meson.c FUNCTIONS Msm1HpdThread)
host_c_test(NAME mesonsm1vpu.hotplug SOURCE t_hotplug.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/hotplug_thread.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR})
