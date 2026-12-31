#
# PROJECT:     LiberNT Mali-G31 WDDM miniport
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Build the Mali-G31 platform provider over the common KMDOD core
# COPYRIGHT:   Copyright 2026 LiberNT contributors
#

include(${LIBERNT_SOURCE_DIR}/sdk/lib/drivers/softgpu/softgpu.cmake)
spec2def(mali_g31.sys ${SOFTGPU_ENGINE_SPEC} ADD_IMPORTLIB)

add_softgpu_engine(mali_g31_softgpu DEFINITIONS
    SOFTGPU_PLATFORM_HARDWARE_3D=1
    SOFTGPU_PLATFORM_RESET_FROM_TIMEOUT=1
    SOFTGPU_PLATFORM_PRIVATE_ESCAPE=1
    SOFTGPU_PLATFORM_DEVICE_CONTEXT=1)

list(APPEND SOURCE
    mali_hw.c
    mali_jobmap.c
    mali_pgt.c
    platform_mali.c)

add_library(mali_g31 MODULE
    ${SOURCE}
    mali_g31.rc
    ${CMAKE_CURRENT_BINARY_DIR}/mali_g31.def)

set_module_type(mali_g31 kernelmodedriver)
target_link_libraries(mali_g31 mali_g31_softgpu displib fdtdrv)
add_importlibs(mali_g31 ntoskrnl hal)
add_pch(mali_g31 ${SOFTGPU_ENGINE_DIR}/softgpu.h "${SOURCE}")
add_cd_file(TARGET mali_g31 DESTINATION libernt/system32/drivers FOR all)
add_driver_inf(mali_g31 mali_g31.inf)
add_registry_inf(mali_g31_reg.inf)

add_subdirectory(umd)
