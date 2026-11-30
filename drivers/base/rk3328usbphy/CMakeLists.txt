# PROJECT: LiberNT RK3328/RK3318 USB 2.0 host PHY filter
# LICENSE: GPL-3.0-or-later

add_library(rk3328usbphy MODULE rk3328usbphy.c rk3328usbphy_prepare.c rk3328vbus.c rk3328usbphy.rc)
set_module_type(rk3328usbphy kernelmodedriver)
target_link_libraries(rk3328usbphy fdtdrv)
add_importlibs(rk3328usbphy ntoskrnl hal)
add_cd_file(TARGET rk3328usbphy DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(rk3328usbphy rk3328usbphy.inf)
