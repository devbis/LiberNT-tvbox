# PROJECT: LiberNT RK3328/RK3318 firmware display miniport
# LICENSE: GPL-3.0-or-later

include(${REACTOS_SOURCE_DIR}/sdk/lib/drivers/softgpu/softgpu.cmake)
spec2def(rk3328display.sys ${SOFTGPU_ENGINE_SPEC} ADD_IMPORTLIB)
add_softgpu_engine(rk3328display_softgpu)

add_library(rk3328display MODULE
    platform_rk3328.c
    rk3328_native.c
    rk3328display.rc
    ${CMAKE_CURRENT_BINARY_DIR}/rk3328display.def)
set_module_type(rk3328display kernelmodedriver)
target_link_libraries(rk3328display rk3328display_softgpu displib fdtdrv)
add_importlibs(rk3328display ntoskrnl hal)
add_pch(rk3328display ${SOFTGPU_ENGINE_DIR}/softgpu.h platform_rk3328.c)
add_cd_file(TARGET rk3328display DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(rk3328display rk3328display.inf)
add_registry_inf(rk3328display_reg.inf)
