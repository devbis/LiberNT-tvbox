# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Window surface host regression tests
# COPYRIGHT:   Copyright 2026 Eitan Hadar <eitanhadar4@gmail.com>

enable_language(CXX)

host_c_test(NAME composition.shared_buffer SOURCE t_shared_buffer.c COMPONENT win32k
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/dxsdk ${REACTOS_BINARY_DIR}/sdk/include/dxsdk)
host_c_test(NAME composition.readback_device_lost SOURCE t_readback_device_lost.cpp COMPONENT dwmcore DEFINES _WINSOCKAPI_ _WINSOCK2API_ _Thread_local=__thread)
host_c_test(NAME composition.foreign_surface SOURCE t_foreign_surface.cpp COMPONENT dwmcore DEFINES _WINSOCKAPI_ _WINSOCK2API_ _Thread_local=__thread
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/base/system/dwm/dxsurface.c ${REACTOS_HOST_SOURCE_ROOT}/base/system/dwm/gpucomp.c)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/adapter_choice.h
    SOURCE ${REACTOS_HOST_SOURCE_ROOT}/base/system/dwm/gpud3d.cpp
    BLOCKS "template<class T> void Release" "}"
    FUNCTIONS Result HasNativeDriver IsSoftwareAdapter ScansOutOutput ScansOutWithoutRenderer QueryMainDisplay
              QueryPrimaryOutputAdapter ComposeOnRenderAdapterEnabled CreateScanoutDevice CreateDevice)
host_c_test(NAME composition.adapter_choice SOURCE t_adapter_choice.cpp COMPONENT dwmcore
            SOURCES ${CMAKE_CURRENT_BINARY_DIR}/adapter_choice.h INCLUDES ${CMAKE_CURRENT_BINARY_DIR}
            DEFINES _WINSOCKAPI_ _WINSOCK2API_ _Thread_local=__thread)
