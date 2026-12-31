include(${LIBERNT_SOURCE_DIR}/sdk/lib/drivers/softgpu/softgpu.cmake)
spec2def(mesonsm1vpu.sys ${SOFTGPU_ENGINE_SPEC} ADD_IMPORTLIB)

add_softgpu_engine(mesonsm1vpu_softgpu)

add_library(mesonsm1vpu MODULE
    platform_meson.c
    hdmi_meson.c
    mesonsm1vpu.rc
    ${CMAKE_CURRENT_BINARY_DIR}/mesonsm1vpu.def)

set_module_type(mesonsm1vpu kernelmodedriver)
target_link_libraries(mesonsm1vpu mesonsm1vpu_softgpu displib fdtdrv mesonsc2)
add_importlibs(mesonsm1vpu ntoskrnl hal)
add_pch(mesonsm1vpu ${SOFTGPU_ENGINE_DIR}/softgpu.h platform_meson.c)
add_cd_file(TARGET mesonsm1vpu DESTINATION libernt/system32/drivers FOR all)
add_driver_inf(mesonsm1vpu mesonsm1vpu.inf)
add_registry_inf(mesonsm1vpu_reg.inf)
