# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Rockchip RK3328 and RK3318 board and driver tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_extract(${CMAKE_CURRENT_BINARY_DIR}/dwc3_windows.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/usb/arm64dwc3/arm64dwc3.c
    FUNCTIONS Arm64Dwc3OpenWindows)
host_c_test(NAME rk3328.dwc3_windows SOURCE t_dwc3_windows.c SOURCES ${CMAKE_CURRENT_BINARY_DIR}/dwc3_windows.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR})
