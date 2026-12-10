
include_directories(
    ${REACTOS_SOURCE_DIR}/sdk/include/libernt/drivers)

list(APPEND SOURCE
    sdbus.c
    hardware.c
    fdo.c
    pdo.c
    enum.c
    hotplug.c
    request.c
    dump.c
    interface.c
    power.c
    sdio.c
    emmc.c
    sdhost.c
    dwmmc.c
    meson.c
    k1x.c
    jh7110.c
    rk3328.c
    hardware.h
    sdhost.h
    dwmmc.h
    meson.h
    sdbus.h)

add_library(sdbus MODULE ${SOURCE} sdbus.rc)
if(VONTAR_X3_SUPPORT AND NOT VONTAR_X3_ALLOW_EMMC)
    target_compile_definitions(sdbus PRIVATE VONTAR_PROTECT_EMMC)
endif()
if(H96_MAX_V11_SUPPORT)
    target_compile_definitions(sdbus PRIVATE H96_PROTECT_EMMC H96_ACTIVITY_LED)
endif()
set_module_type(sdbus kernelmodedriver)
target_link_libraries(sdbus fdtdrv wdmguid)
add_importlibs(sdbus ntoskrnl hal)
add_pch(sdbus sdbus.h SOURCE)
add_cd_file(TARGET sdbus DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_registry_inf(sdbus_reg.inf)
add_driver_inf(sdbus sdbus.inf)
