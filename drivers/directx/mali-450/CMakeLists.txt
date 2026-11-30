#
# PROJECT:     LiberNT Mali-450 WDDM miniport
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Build the Mali-450 (Utgard) platform provider over the common KMDOD core
# COPYRIGHT:   Copyright 2026 LiberNT contributors
#

include(${REACTOS_SOURCE_DIR}/sdk/lib/drivers/softgpu/softgpu.cmake)
spec2def(mali_450.sys ${SOFTGPU_ENGINE_SPEC} ADD_IMPORTLIB)

# The RK3328 display is driven by rk3328display; this adapter renders only. Set to OFF for a scanout-capable fallback.
option(MALI450_RENDER_ONLY "Start the Mali-450 miniport as a render-only WDDM adapter" ON)
if(MALI450_RENDER_ONLY)
    set(MALI450_ROLE_DEFINITIONS SOFTGPU_PLATFORM_RENDER_ONLY=1)
endif()

add_softgpu_engine(mali_450_softgpu DEFINITIONS
    ${MALI450_ROLE_DEFINITIONS}
    SOFTGPU_PLATFORM_HARDWARE_3D=1
    SOFTGPU_PLATFORM_PRIVATE_ESCAPE=1
    SOFTGPU_PLATFORM_DEVICE_CONTEXT=1)

list(APPEND SOURCE
    mali450_hw.c
    mali450_pgt.c
    platform_mali450.c)

add_library(mali_450 MODULE
    ${SOURCE}
    mali_450.rc
    ${CMAKE_CURRENT_BINARY_DIR}/mali_450.def)

set_module_type(mali_450 kernelmodedriver)
target_link_libraries(mali_450 mali_450_softgpu displib fdtdrv)
add_importlibs(mali_450 ntoskrnl hal)
add_pch(mali_450 ${SOFTGPU_ENGINE_DIR}/softgpu.h "${SOURCE}")
add_cd_file(TARGET mali_450 DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(mali_450 mali_450.inf)
add_registry_inf(mali_450_reg.inf)

add_subdirectory(umd)
