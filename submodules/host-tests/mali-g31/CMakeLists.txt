# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Mali-G31 graphics driver host tests
# COPYRIGHT:   Copyright 2026 LiberNT

host_extract(${CMAKE_CURRENT_BINARY_DIR}/mali_ring.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31/platform_mali.c
    BLOCKS "#define MALI_RING_SIZE" "#define MALI_WORKING_SURFACE_COUNT" "typedef enum _MALI_ENTRY_STATE" "} MALI_NOTIFICATION")
host_extract(${CMAKE_CURRENT_BINARY_DIR}/mali_reset.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31/platform_mali.c
    FUNCTIONS MaliRunReset MaliResetWorker MaliRequestResetLocked MaliAnyRunning MaliFinishEntry MaliProcessCore
              SoftGpuPlatformResetFromTimeout)
host_c_test(NAME mali-g31.timeout_reset SOURCE t_timeout_reset.c COMPONENT softgpu
    SOURCES ${CMAKE_CURRENT_BINARY_DIR}/mali_ring.h ${CMAKE_CURRENT_BINARY_DIR}/mali_reset.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR} ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31)
host_extract(${CMAKE_CURRENT_BINARY_DIR}/mali_perf_dump.h
    SOURCE ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31/platform_mali.c
    BLOCKS "#define MALI_PERF_WAIT_100NS" "#define MALI_PERF_POLL_100NS"
    FUNCTIONS MaliPerfDump MaliAnyRunning MaliFinishEntry MaliProcessCore)
host_c_test(NAME mali-g31.perf_dump SOURCE t_perf_dump.c COMPONENT softgpu
    SOURCES ${CMAKE_CURRENT_BINARY_DIR}/mali_ring.h ${CMAKE_CURRENT_BINARY_DIR}/mali_perf_dump.h
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR} ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31)
host_c_test(NAME mali-g31.soc_power SOURCE t_soc_power.c COMPONENT softgpu
    SOURCES ${LIBERNT_HOST_SOURCE_ROOT}/sdk/lib/drivers/fdtdrv/fdtnode.c
    INCLUDES ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31
    DEFINES VONTAR_X3_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/meson-sm1-hk1box-vontar-x3.dtb"
            VONTAR_X4_DTB="${LIBERNT_HOST_SOURCE_ROOT}/media/boot/amlogic/vontar-x4/vontar-x4.dtb")

add_executable(mali_g31_install t_install.c)
target_compile_options(mali_g31_install PRIVATE -Wall -Wextra -Werror)
add_test(NAME mali-g31.install COMMAND mali_g31_install ${LIBERNT_HOST_SOURCE_ROOT}/drivers/directx/mali-g31/mali_g31.inf)
