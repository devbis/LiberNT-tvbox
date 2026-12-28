# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Amlogic SM1 display driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_extract(${CMAKE_CURRENT_BINARY_DIR}/phy_switch.h
    SOURCE ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/hdmi_meson.c FUNCTIONS HdmiPhyReset HdmiPhySwitch)
host_c_test(NAME mesonsm1vpu.hdmi_signal SOURCE t_hdmi_signal.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/phy_switch.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR})

host_extract(${CMAKE_CURRENT_BINARY_DIR}/canvas_registers.h
    SOURCE ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/platform_meson.c
    BLOCKS "#define MSM1_CANVAS_DATA_LOW" "#define MSM1_CANVAS_WRITE_ENABLE")
host_extract(${CMAKE_CURRENT_BINARY_DIR}/canvas_read.h
    SOURCE ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/mesonsm1vpu/platform_meson.c FUNCTIONS Msm1ReadCanvas)
host_c_test(NAME mesonsm1vpu.canvas SOURCE t_canvas.c
    SOURCES ${CMAKE_CURRENT_BINARY_DIR}/canvas_registers.h ${CMAKE_CURRENT_BINARY_DIR}/canvas_read.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR})

