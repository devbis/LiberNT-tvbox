
list(APPEND SOURCE
    debug.c
    roothub.c
    usbehci.c
    usbehci.h)

add_library(usbehci MODULE
    ${SOURCE}
    ../../base/rk3328usbphy/rk3328usbphy_prepare.c
    ../../base/rk3328usbphy/rk3328vbus.c
    guid.c
    usbehci.rc)

set_module_type(usbehci kernelmodedriver)
target_include_directories(usbehci PRIVATE ../../base/rk3328usbphy)
target_link_libraries(usbehci fdtdrv)
add_importlibs(usbehci usbport usbd hal ntoskrnl)
add_pch(usbehci usbehci.h SOURCE)
add_cd_file(TARGET usbehci DESTINATION reactos/system32/drivers NO_CAB FOR all)
